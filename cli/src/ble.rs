use std::collections::HashMap;
use std::sync::Arc;
use std::time::{Duration, Instant};

use btleplug::api::{
    BDAddr, Central, Characteristic, Manager as _, Peripheral as _, ScanFilter, WriteType,
};
use btleplug::platform::{Manager, Peripheral};
use futures::StreamExt;
use md5::{Digest, Md5};
use serde::Serialize;
use serde_json::{Value, json};
use tokio::sync::{Mutex, mpsc, oneshot};

use crate::protocol::{
    BIT_GUARDIAN_ADV_UUID, DATA_UUID, RX_UUID, SERVICE_UUID, SOCKET_GUARDIAN_ADV_UUID, TX_UUID,
    match_product,
};

#[derive(Debug, Clone, Serialize)]
pub struct DiscoveredDevice {
    pub address: String,
    pub name: String,
    pub rssi: i16,
    pub product: String,
    pub slug: String,
    pub product_id: u8,
    #[serde(skip)]
    pub peripheral: Option<Peripheral>,
}

fn device_id_string(p: &Peripheral, addr: BDAddr) -> String {
    if addr != BDAddr::default() {
        addr.to_string()
    } else {
        p.id().to_string().to_ascii_uppercase()
    }
}

pub async fn scan_devices(timeout_secs: f64) -> Result<Vec<DiscoveredDevice>, String> {
    let manager = Manager::new()
        .await
        .map_err(|e| format!("failed to initialize Bluetooth: {e}"))?;
    let adapters = manager
        .adapters()
        .await
        .map_err(|e| format!("failed to list Bluetooth adapters: {e}"))?;
    let adapter = adapters
        .into_iter()
        .next()
        .ok_or_else(|| "no Bluetooth adapter found".to_string())?;

    let filter = ScanFilter {
        services: vec![SOCKET_GUARDIAN_ADV_UUID, BIT_GUARDIAN_ADV_UUID],
    };
    adapter
        .start_scan(filter)
        .await
        .map_err(|e| format!("failed to start BLE scan: {e}"))?;

    let dur = Duration::from_secs_f64(timeout_secs.max(0.5));
    tokio::time::sleep(dur).await;
    let _ = adapter.stop_scan().await;

    let peripherals = adapter
        .peripherals()
        .await
        .map_err(|e| format!("failed to list scanned peripherals: {e}"))?;

    let mut found = Vec::new();
    for p in peripherals {
        let Ok(Some(props)) = p.properties().await else {
            continue;
        };
        let Some(prod) = match_product(&props.services) else {
            continue;
        };
        let address = device_id_string(&p, props.address);
        let name = props
            .local_name
            .unwrap_or_else(|| prod.name.to_string());
        let rssi = props.rssi.unwrap_or(-127);
        found.push(DiscoveredDevice {
            address,
            name,
            rssi,
            product: prod.name.to_string(),
            slug: prod.slug.to_string(),
            product_id: prod.id,
            peripheral: Some(p),
        });
    }

    found.sort_by(|a, b| b.rssi.cmp(&a.rssi));
    Ok(found)
}

pub struct KarboLink {
    pub device: DiscoveredDevice,
    peripheral: Peripheral,
    rx_char: Characteristic,
    data_char: Characteristic,
    next_id: u64,
    pending: Arc<Mutex<HashMap<u64, oneshot::Sender<Value>>>>,
    pub events: mpsc::UnboundedReceiver<Value>,
    reader_task: tokio::task::JoinHandle<()>,
}

impl KarboLink {
    pub async fn connect(query: Option<&str>, scan_timeout: f64) -> Result<Self, String> {
        let mut devices = scan_devices(scan_timeout).await?;
        if let Some(q) = query {
            let ql = q.trim().to_ascii_lowercase();
            devices.retain(|d| {
                d.name.to_ascii_lowercase().contains(&ql)
                    || d.product.to_ascii_lowercase().contains(&ql)
                    || d.slug.to_ascii_lowercase().contains(&ql)
                    || d.address.to_ascii_lowercase().starts_with(&ql)
            });
        }

        let mut target = devices.into_iter().next().ok_or_else(|| {
            let hint = query.map(|q| format!(" matching {q:?}")).unwrap_or_default();
            format!(
                "No Karbo Labs device found{hint}. Is it powered on and within Bluetooth range?"
            )
        })?;

        let peripheral = target
            .peripheral
            .take()
            .ok_or_else(|| "internal error: missing peripheral handle".to_string())?;

        peripheral
            .connect()
            .await
            .map_err(|e| format!("BLE connect failed: {e}"))?;
        peripheral
            .discover_services()
            .await
            .map_err(|e| format!("BLE service discovery failed: {e}"))?;

        let chars = peripheral.characteristics();
        let find_char = |uuid| {
            chars
                .iter()
                .find(|c| c.uuid == uuid && c.service_uuid == SERVICE_UUID)
                .or_else(|| chars.iter().find(|c| c.uuid == uuid))
                .cloned()
                .ok_or_else(|| format!("missing GATT characteristic {uuid}"))
        };

        let rx_char = find_char(RX_UUID)?;
        let tx_char = find_char(TX_UUID)?;
        let data_char = find_char(DATA_UUID)?;

        peripheral
            .subscribe(&tx_char)
            .await
            .map_err(|e| format!("BLE subscribe to TX failed: {e}"))?;

        let mut notif_stream = peripheral
            .notifications()
            .await
            .map_err(|e| format!("BLE notifications stream failed: {e}"))?;

        let pending: Arc<Mutex<HashMap<u64, oneshot::Sender<Value>>>> =
            Arc::new(Mutex::new(HashMap::new()));
        let (ev_tx, ev_rx) = mpsc::unbounded_channel::<Value>();
        let pending_bg = Arc::clone(&pending);

        let reader_task = tokio::spawn(async move {
            let mut buf: Vec<u8> = Vec::new();
            while let Some(n) = notif_stream.next().await {
                if n.uuid != TX_UUID {
                    continue;
                }
                buf.extend_from_slice(&n.value);
                while let Some(pos) = buf.iter().position(|&b| b == b'\n') {
                    let line: Vec<u8> = buf.drain(..=pos).collect();
                    let trimmed = &line[..line.len() - 1];
                    if trimmed.is_empty() {
                        continue;
                    }
                    let Ok(msg) = serde_json::from_slice::<Value>(trimmed) else {
                        continue;
                    };
                    if let Some(id) = msg.get("id").and_then(|v| v.as_u64()) {
                        let sender = {
                            let mut map = pending_bg.lock().await;
                            map.remove(&id)
                        };
                        if let Some(tx) = sender {
                            let _ = tx.send(msg);
                            continue;
                        }
                    }
                    let _ = ev_tx.send(msg);
                }
            }
        });

        Ok(Self {
            device: target,
            peripheral,
            rx_char,
            data_char,
            next_id: 1,
            pending,
            events: ev_rx,
            reader_task,
        })
    }

    pub async fn call(
        &mut self,
        method: &str,
        params: Option<Value>,
        timeout_secs: f64,
    ) -> Result<Value, String> {
        let rid = self.next_id;
        self.next_id += 1;

        let mut payload = json!({ "id": rid, "m": method });
        if let Some(p) = params {
            payload["p"] = p;
        }
        let mut raw = serde_json::to_vec(&payload).map_err(|e| format!("encode error: {e}"))?;
        raw.push(b'\n');

        let (tx, rx) = oneshot::channel();
        {
            let mut map = self.pending.lock().await;
            map.insert(rid, tx);
        }

        // Write in chunks safely under the 247-byte MTU the device negotiates
        // (fall back to 20-byte chunks if a host stack rejects a larger write).
        let mut chunk_size = 180usize;
        let mut offset = 0usize;
        while offset < raw.len() {
            let end = (offset + chunk_size).min(raw.len());
            match self
                .peripheral
                .write(&self.rx_char, &raw[offset..end], WriteType::WithResponse)
                .await
            {
                Ok(()) => offset = end,
                Err(_) if chunk_size > 20 && offset == 0 => {
                    chunk_size = 20;
                }
                Err(e) => {
                    let mut map = self.pending.lock().await;
                    map.remove(&rid);
                    return Err(format!("{method}: BLE write failed: {e}"));
                }
            }
        }

        let reply = match tokio::time::timeout(Duration::from_secs_f64(timeout_secs), rx).await {
            Ok(Ok(v)) => v,
            Ok(Err(_)) => return Err(format!("{method}: connection closed while waiting for reply")),
            Err(_) => {
                let mut map = self.pending.lock().await;
                map.remove(&rid);
                return Err(format!("{method}: timed out after {timeout_secs:.1}s"));
            }
        };

        if let Some(err) = reply.get("e").and_then(|v| v.as_str()) {
            return Err(format!("{method}: {err}"));
        }
        Ok(reply.get("r").cloned().unwrap_or(Value::Null))
    }

    pub async fn ota_flash<F>(&mut self, image: &[u8], mut on_progress: F) -> Result<Value, String>
    where
        F: FnMut(usize, usize, f64),
    {
        let mut hasher = Md5::new();
        hasher.update(image);
        let md5_hex = format!("{:x}", hasher.finalize());

        let begin = self
            .call(
                "ota.begin",
                Some(json!({ "size": image.len(), "md5": md5_hex })),
                15.0,
            )
            .await?;
        let chunk = begin
            .get("chunk")
            .and_then(|v| v.as_u64())
            .ok_or_else(|| "ota.begin did not return chunk size".to_string())?
            as usize;

        let mut acked: usize = 0;
        let mut offset: usize = 0;
        let window: usize = 12_288;
        let started = Instant::now();

        while acked < image.len() {
            while offset < image.len() && (offset - acked) < window {
                let end = (offset + chunk).min(image.len());
                let mut pkt = Vec::with_capacity(4 + (end - offset));
                pkt.extend_from_slice(&(offset as u32).to_le_bytes());
                pkt.extend_from_slice(&image[offset..end]);
                self.peripheral
                    .write(&self.data_char, &pkt, WriteType::WithoutResponse)
                    .await
                    .map_err(|e| format!("ota: DATA write failed: {e}"))?;
                offset = end;
            }

            let ev = tokio::time::timeout(Duration::from_secs(10), self.events.recv())
                .await
                .map_err(|_| "ota: timed out waiting for device ack".to_string())?
                .ok_or_else(|| "ota: disconnected during transfer".to_string())?;

            if ev.get("ev").and_then(|v| v.as_str()) != Some("ota") {
                continue;
            }
            if let Some(err) = ev.get("error").and_then(|v| v.as_str()) {
                return Err(format!("ota: {err}"));
            }
            acked = ev.get("received").and_then(|v| v.as_u64()).unwrap_or(0) as usize;
            if ev.get("gap").and_then(|v| v.as_bool()).unwrap_or(false) {
                offset = acked;
            }
            let elapsed = started.elapsed().as_secs_f64().max(0.001);
            let rate_kib = (acked as f64) / elapsed / 1024.0;
            on_progress(acked, image.len(), rate_kib);
        }

        self.call("ota.end", None, 30.0).await?;
        let elapsed = started.elapsed().as_secs_f64();
        let rate_kib = (image.len() as f64) / elapsed.max(0.001) / 1024.0;

        Ok(json!({
            "bytes": image.len(),
            "md5": md5_hex,
            "seconds": (elapsed * 100.0).round() / 100.0,
            "kib_per_sec": (rate_kib * 10.0).round() / 10.0,
        }))
    }

    pub async fn close(self) {
        self.reader_task.abort();
        let _ = self.peripheral.disconnect().await;
    }
}
