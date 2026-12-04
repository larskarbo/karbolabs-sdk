"""BLE discovery, JSON-RPC link, and OTA flashing for Karbo Labs devices."""

from __future__ import annotations

import asyncio
import hashlib
import json
import time
from dataclasses import dataclass
from typing import Any, Callable

from bleak import BleakClient, BleakScanner

from .protocol import DATA_UUID, PRODUCTS, RX_UUID, TX_UUID


@dataclass
class DiscoveredDevice:
    address: str
    name: str
    rssi: int
    product: str
    slug: str
    product_id: int
    ble_device: Any

    def to_dict(self) -> dict[str, Any]:
        return {
            "address": self.address,
            "name": self.name,
            "rssi": self.rssi,
            "product": self.product,
            "slug": self.slug,
            "product_id": self.product_id,
        }


def _match_product(adv: Any) -> dict[str, Any] | None:
    for uuid in adv.service_uuids or []:
        info = PRODUCTS.get(uuid.lower())
        if info:
            return info
    return None


async def scan_devices(timeout: float = 4.0) -> list[DiscoveredDevice]:
    """Scan for nearby Karbo Labs BLE devices, sorted by strongest RSSI."""
    found = await BleakScanner.discover(
        timeout=timeout,
        service_uuids=list(PRODUCTS.keys()),
        return_adv=True,
    )
    results: list[DiscoveredDevice] = []
    for dev, adv in found.values():
        info = _match_product(adv)
        if not info:
            continue
        results.append(
            DiscoveredDevice(
                address=dev.address,
                name=dev.name or str(info["name"]),
                rssi=adv.rssi if adv.rssi is not None else -127,
                product=str(info["name"]),
                slug=str(info["slug"]),
                product_id=int(info["id"]),
                ble_device=dev,
            )
        )
    results.sort(key=lambda d: d.rssi, reverse=True)
    return results


class KarboError(RuntimeError):
    """Error returned by a Karbo Labs device or connection layer."""


class KarboLink:
    """Async JSON-over-BLE RPC + event client implementing PROTOCOL.md v1."""

    def __init__(self, client: BleakClient, device: DiscoveredDevice):
        self.client = client
        self.device = device
        self._buffer = b""
        self._next_id = 1
        self._pending: dict[int, asyncio.Future[dict[str, Any]]] = {}
        self.events: asyncio.Queue[dict[str, Any]] = asyncio.Queue()

    def _on_notify(self, _sender: Any, data: bytearray) -> None:
        self._buffer += bytes(data)
        while b"\n" in self._buffer:
            line, self._buffer = self._buffer.split(b"\n", 1)
            if not line.strip():
                continue
            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                continue
            rid = msg.get("id")
            if rid is not None and rid in self._pending:
                fut = self._pending.pop(rid)
                if not fut.done():
                    fut.set_result(msg)
            else:
                self.events.put_nowait(msg)

    async def start(self) -> None:
        await self.client.start_notify(TX_UUID, self._on_notify)

    async def close(self) -> None:
        if self.client.is_connected:
            await self.client.disconnect()

    async def __aenter__(self) -> KarboLink:
        await self.start()
        return self

    async def __aexit__(self, *_exc: Any) -> None:
        await self.close()

    async def call(
        self,
        method: str,
        params: dict[str, Any] | None = None,
        timeout: float = 15.0,
    ) -> Any:
        rid = self._next_id
        self._next_id += 1
        payload: dict[str, Any] = {"id": rid, "m": method}
        if params is not None:
            payload["p"] = params
        raw = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")

        loop = asyncio.get_running_loop()
        future: asyncio.Future[dict[str, Any]] = loop.create_future()
        self._pending[rid] = future

        chunk_size = max(20, (self.client.mtu_size or 23) - 3)
        try:
            for offset in range(0, len(raw), chunk_size):
                await self.client.write_gatt_char(
                    RX_UUID,
                    raw[offset : offset + chunk_size],
                    response=True,
                )
            reply = await asyncio.wait_for(future, timeout=timeout)
        except asyncio.TimeoutError as exc:
            self._pending.pop(rid, None)
            raise KarboError(f"{method}: timed out after {timeout:.1f}s") from exc
        except Exception:
            self._pending.pop(rid, None)
            raise

        if "e" in reply:
            raise KarboError(f"{method}: {reply['e']}")
        return reply.get("r")

    async def ota_flash(
        self,
        image: bytes,
        on_progress: Callable[[int, int, float], None] | None = None,
    ) -> dict[str, Any]:
        """Flash a firmware .bin image over the DATA characteristic."""
        md5 = hashlib.md5(image).hexdigest()
        begin = await self.call("ota.begin", {"size": len(image), "md5": md5})
        chunk = int(begin["chunk"])
        acked = 0
        offset = 0
        window = 12288
        started = time.monotonic()

        while acked < len(image):
            while offset < len(image) and (offset - acked) < window:
                part = image[offset : offset + chunk]
                await self.client.write_gatt_char(
                    DATA_UUID,
                    offset.to_bytes(4, "little") + part,
                    response=False,
                )
                offset += len(part)
            ev = await asyncio.wait_for(self.events.get(), timeout=10.0)
            if ev.get("ev") != "ota":
                continue
            if "error" in ev:
                raise KarboError(f"ota: {ev['error']}")
            acked = int(ev["received"])
            if ev.get("gap"):
                offset = acked
            elapsed = max(0.001, time.monotonic() - started)
            rate_kib = acked / elapsed / 1024.0
            if on_progress:
                on_progress(acked, len(image), rate_kib)

        await self.call("ota.end", timeout=30.0)
        elapsed = time.monotonic() - started
        return {
            "bytes": len(image),
            "md5": md5,
            "seconds": round(elapsed, 2),
            "kib_per_sec": round(len(image) / max(0.001, elapsed) / 1024.0, 1),
        }


async def connect_device(
    query: str | None = None,
    scan_timeout: float = 4.0,
) -> KarboLink:
    """Discover and connect to a matching Karbo Labs device."""
    devices = await scan_devices(timeout=scan_timeout)
    if query:
        q = query.strip().lower()
        devices = [
            d
            for d in devices
            if q in d.name.lower()
            or q in d.product.lower()
            or q in d.slug.lower()
            or d.address.lower().startswith(q)
        ]
    if not devices:
        hint = f" matching {query!r}" if query else ""
        raise KarboError(f"No Karbo Labs device found{hint}. Is it powered on and within Bluetooth range?")

    target = devices[0]
    client = BleakClient(target.ble_device)
    await client.connect()
    link = KarboLink(client, target)
    await link.start()
    return link
