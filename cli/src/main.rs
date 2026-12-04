mod ble;
mod protocol;
mod webhook;

use std::io::{self, Write};
use std::path::PathBuf;
use std::process::ExitCode;
use std::time::{Duration, Instant};

use chrono::{SecondsFormat, Utc};
use clap::{Args, Parser, Subcommand};
use serde_json::{Map, Value, json};

use crate::ble::{KarboLink, scan_devices};
use crate::protocol::{
    DecodedSockets, celebration_name, decode_sockets, default_labels, diff_masks,
    encode_socket_mask, format_color, idle_name, parse_bool, parse_celebration, parse_color,
    parse_idle, parse_place_sound, parse_pulse_curve, parse_pulse_style, parse_remove_sound,
    parse_startup, place_sound_name, pulse_curve_name, pulse_style_name, remove_sound_name,
    startup_name,
};
use crate::webhook::{parse_headers, post_json};

#[derive(Parser, Debug)]
#[command(
    name = "karbolabs-cli",
    version,
    about = "Control Karbo Labs hardware over BLE — for humans, scripts, and AI agents."
)]
struct Cli {
    /// Target device by name, product, or BLE address prefix (defaults to nearest)
    #[arg(short = 'd', long = "device", alias = "name", global = true)]
    device: Option<String>,

    /// Output machine-readable JSON (NDJSON for watch)
    #[arg(long = "json", global = true)]
    json: bool,

    /// BLE scan timeout in seconds
    #[arg(long = "scan-timeout", default_value_t = 4.0, global = true)]
    scan_timeout: f64,

    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand, Debug)]
enum Command {
    /// Discover nearby Karbo Labs BLE devices
    Scan,

    /// Show device identity, firmware, and socket summary
    Info,

    /// Show which sockets are present or missing
    Status {
        /// Include raw 0-255 sensor strength per slot
        #[arg(long)]
        strength: bool,
    },

    /// Stream live socket events (optionally forward to an HTTP webhook)
    Watch {
        /// Also stream ~10Hz raw sensor strengths
        #[arg(long)]
        live: bool,

        /// Stop after N seconds (0 = run until Ctrl+C)
        #[arg(long, default_value_t = 0.0)]
        duration: f64,

        /// HTTP POST each socket event as JSON to this URL
        #[arg(long)]
        webhook: Option<String>,

        /// Extra webhook header ('Authorization: Bearer ...'), repeatable
        #[arg(long = "header")]
        headers: Vec<String>,
    },

    /// Get, set, or reset device settings
    Settings {
        #[command(subcommand)]
        action: SettingsAction,
    },

    /// Trigger lights, sounds, and celebrations
    Play {
        #[command(subcommand)]
        action: PlayAction,
    },

    /// Run quick or guided sensor calibration
    Calibrate {
        #[command(subcommand)]
        action: CalibrateAction,
    },

    /// Flash a firmware .bin image over BLE
    Ota {
        /// Path to firmware.bin
        file: PathBuf,
    },

    /// Reboot the device
    Reboot,

    /// Call any raw JSON-RPC method from PROTOCOL.md
    Call {
        /// RPC method name (e.g. hello, state.get, settings.set)
        method: String,
        /// Optional JSON object of parameters
        params: Option<String>,
    },

    /// Run non-destructive protocol self-test against a real device
    Test,
}

#[derive(Subcommand, Debug)]
enum SettingsAction {
    /// Read all current settings
    Get,
    /// Update one or more settings (partial patch; never clobbers other fields)
    Set(SettingsSetArgs),
    /// Reset settings to factory defaults (keeps calibration)
    Reset,
}

#[derive(Args, Debug, Default)]
struct SettingsSetArgs {
    /// Device display name (1-24 bytes)
    #[arg(long = "set-name")]
    set_name: Option<String>,
    /// Master LEDs on/off
    #[arg(long)]
    lights: Option<String>,
    /// LED brightness 0-255
    #[arg(long)]
    brightness: Option<i64>,
    /// Idle light mode: off, rainbow, backlight, mystery
    #[arg(long)]
    idle: Option<String>,
    /// Idle backlight RGB color (e.g. #FF8800)
    #[arg(long)]
    idle_color: Option<String>,
    /// Idle brightness 0-255
    #[arg(long)]
    idle_brightness: Option<i64>,
    /// Master sound on/off
    #[arg(long)]
    sound: Option<String>,
    /// Legacy volume 0-255
    #[arg(long)]
    volume: Option<i64>,
    /// Place sound: none, chime
    #[arg(long)]
    place_sound: Option<String>,
    /// Remove sound: none, tack
    #[arg(long)]
    remove_sound: Option<String>,
    /// Place sound volume 0-255
    #[arg(long)]
    place_volume: Option<i64>,
    /// Remove sound volume 0-255
    #[arg(long)]
    remove_volume: Option<i64>,
    /// Celebration: random, wave, twinkle, fireworks, fanfare, glissando, none, mission-passed, power-cell, lightsaber
    #[arg(long)]
    celebration: Option<String>,
    /// Celebration volume 0-255
    #[arg(long)]
    celebration_volume: Option<i64>,
    /// Power-on greeting: none, sunrise, strum, harp
    #[arg(long)]
    startup: Option<String>,
    /// Startup volume 0-255
    #[arg(long)]
    startup_volume: Option<i64>,
    /// Missing pulse style: breathe, blink, heartbeat, solid, off
    #[arg(long)]
    pulse_style: Option<String>,
    /// Breathe curve: sine, breath, triangle
    #[arg(long)]
    pulse_curve: Option<String>,
    /// Pulse period in ms (200-20000)
    #[arg(long)]
    pulse_period: Option<i64>,
    /// Pulse peak brightness 0-255
    #[arg(long)]
    pulse_peak: Option<i64>,
    /// Pulse floor brightness 0-peak
    #[arg(long)]
    pulse_floor: Option<i64>,
    /// Perceptual gamma easing on/off
    #[arg(long)]
    pulse_gamma: Option<String>,
    /// Pulse RGB color (e.g. #FF2200)
    #[arg(long)]
    pulse_color: Option<String>,
    /// Pulse extra white channel 0-255
    #[arg(long)]
    pulse_white: Option<i64>,
    /// Blink duty percent 1-99
    #[arg(long)]
    pulse_duty: Option<i64>,
    /// Delay before nag in ms (0-60000)
    #[arg(long)]
    pulse_delay: Option<i64>,
    /// Fade-in duration in ms (0-20000)
    #[arg(long)]
    pulse_fade: Option<i64>,
    /// Per-slot ripple lag in ms (0-5000)
    #[arg(long)]
    pulse_spread: Option<i64>,
    /// Approach glow on/off
    #[arg(long)]
    pulse_approach_glow: Option<String>,
    /// Raw JSON settings patch merged with flags
    #[arg(long)]
    raw: Option<String>,
}

#[derive(Subcommand, Debug)]
enum PlayAction {
    /// Flash LEDs and play the 3-note identify chime
    Identify,
    /// Play a celebration animation + sound
    Celebrate {
        /// random, wave, twinkle, fireworks, fanfare, glissando, mission-passed, power-cell, lightsaber, stop
        #[arg(default_value = "random")]
        kind: String,
    },
    /// Play a power-on greeting
    Startup {
        /// sunrise, strum, harp (omit for selected)
        kind: Option<String>,
    },
    /// Preview a place or remove sound
    Sound {
        /// place, remove, or tack
        slot: String,
        /// Optional sound variant index (0-1)
        #[arg(long)]
        kind: Option<i64>,
    },
    /// Preview the missing-socket LED pulse
    Pulse {
        /// Socket sizes (e.g. '10,12'), 'all', or bitmask (e.g. 0xFFF)
        #[arg(long, default_value = "all")]
        sockets: String,
        /// Preview duration in ms (0 stops, max 60000)
        #[arg(long, default_value_t = 3000)]
        ms: u32,
        /// Replay delay and fade-in from zero
        #[arg(long)]
        restart: bool,
    },
}

#[derive(Subcommand, Debug)]
enum CalibrateAction {
    /// Quick calibrate with all sockets removed
    Empty,
    /// Quick calibrate with all 12 sockets seated
    Full,
    /// Second step of 2-point calibration ('empty' or 'full')
    Pair {
        /// 'empty' or 'full'
        state: String,
    },
    /// Interactive 14-step guided calibration
    Wizard,
}

fn out_json(v: &Value) {
    println!("{}", serde_json::to_string_pretty(v).unwrap_or_default());
}

fn iso_now() -> String {
    Utc::now().to_rfc3339_opts(SecondsFormat::Secs, true)
}

fn socket_labels_from_hello(hello: &Value) -> Vec<String> {
    hello
        .get("sockets")
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|x| x.as_str().map(|s| s.to_string()))
                .collect::<Vec<_>>()
        })
        .filter(|v| !v.is_empty())
        .unwrap_or_else(default_labels)
}

fn format_rack(decoded: &DecodedSockets, strength: Option<&[u64]>) -> String {
    decoded
        .slots
        .iter()
        .map(|s| {
            let mark = if s.present { "●" } else { "○" };
            if let Some(st) = strength.and_then(|arr| arr.get(s.index)) {
                format!("[{} {} {:3}]", s.label, mark, st)
            } else {
                format!("[{} {}]", s.label, mark)
            }
        })
        .collect::<Vec<_>>()
        .join(" ")
}

fn format_settings_human(s: &Value) -> String {
    let mut lines = Vec::new();
    let get_str = |k| s.get(k).and_then(|v| v.as_str()).unwrap_or("-");
    let get_i = |k| s.get(k).and_then(|v| v.as_i64());
    let get_u = |k| s.get(k).and_then(|v| v.as_u64());
    let get_b = |k| s.get(k).and_then(|v| v.as_bool());

    let idle_str = get_i("idle").map(idle_name).unwrap_or_else(|| "-".into());
    let idle_col = get_u("idleColor")
        .map(format_color)
        .unwrap_or_else(|| "-".into());
    let celeb_str = get_i("celebration")
        .map(celebration_name)
        .unwrap_or_else(|| "-".into());
    let startup_str = get_i("startup")
        .map(startup_name)
        .unwrap_or_else(|| "-".into());
    let place_str = get_i("placeSound")
        .map(place_sound_name)
        .unwrap_or_else(|| "-".into());
    let remove_str = get_i("removeSound")
        .map(remove_sound_name)
        .unwrap_or_else(|| "-".into());

    let fmt_opt_i = |v: Option<i64>| v.map(|n| n.to_string()).unwrap_or_else(|| "-".into());

    lines.push(format!("name:               {}", get_str("name")));
    lines.push(format!(
        "lights:             {} (brightness {}/255)",
        if get_b("lights").unwrap_or(false) { "on" } else { "off" },
        fmt_opt_i(get_i("brightness"))
    ));
    lines.push(format!(
        "idle:               {} (color {}, brightness {}/255)",
        idle_str,
        idle_col,
        fmt_opt_i(get_i("idleBrightness"))
    ));
    lines.push(format!(
        "sound:              {}",
        if get_b("sound").unwrap_or(false) { "on" } else { "off" }
    ));
    lines.push(format!(
        "  place:            {} (vol {}/255)",
        place_str,
        fmt_opt_i(get_i("placeVolume").or_else(|| get_i("volume")))
    ));
    lines.push(format!(
        "  remove:           {} (vol {}/255)",
        remove_str,
        fmt_opt_i(get_i("removeVolume").or_else(|| get_i("volume")))
    ));
    lines.push(format!(
        "  celebration:      {} (vol {}/255)",
        celeb_str,
        fmt_opt_i(get_i("celebrationVolume"))
    ));
    lines.push(format!(
        "  startup:          {} (vol {}/255)",
        startup_str,
        fmt_opt_i(get_i("startupVolume"))
    ));

    if let Some(p) = s.get("pulse").and_then(|v| v.as_object()) {
        let pi = |k| p.get(k).and_then(|v| v.as_i64());
        let pu = |k| p.get(k).and_then(|v| v.as_u64());
        let p_style = pi("style")
            .map(pulse_style_name)
            .unwrap_or_else(|| "-".into());
        let p_curve = pi("curve")
            .map(pulse_curve_name)
            .unwrap_or_else(|| "-".into());
        let p_col = pu("color").map(format_color).unwrap_or_else(|| "-".into());
        lines.push(format!(
            "pulse:              {} ({}), color {}, white {}, period {}ms, peak {}, floor {}",
            p_style,
            p_curve,
            p_col,
            fmt_opt_i(pi("white")),
            fmt_opt_i(pi("periodMs")),
            fmt_opt_i(pi("peak")),
            fmt_opt_i(pi("floor"))
        ));
        lines.push(format!(
            "  timing:           delay {}ms, fadeIn {}ms, spread {}ms, duty {}%, gamma {}, approachGlow {}",
            fmt_opt_i(pi("delayMs")),
            fmt_opt_i(pi("fadeInMs")),
            fmt_opt_i(pi("spreadMs")),
            fmt_opt_i(pi("dutyPercent")),
            fmt_opt_i(pi("gamma")),
            fmt_opt_i(pi("approachGlow"))
        ));
    }

    lines.join("\n")
}

fn build_settings_patch(args: &SettingsSetArgs) -> Result<Value, String> {
    let mut patch = Map::new();
    if let Some(raw) = &args.raw {
        let parsed: Value =
            serde_json::from_str(raw).map_err(|e| format!("invalid --raw JSON: {e}"))?;
        let obj = parsed
            .as_object()
            .ok_or_else(|| "--raw must be a JSON object".to_string())?;
        for (k, v) in obj {
            patch.insert(k.clone(), v.clone());
        }
    }

    if let Some(v) = &args.set_name {
        patch.insert("name".into(), json!(v));
    }
    if let Some(v) = &args.lights {
        patch.insert("lights".into(), json!(parse_bool(v)?));
    }
    if let Some(v) = args.brightness {
        patch.insert("brightness".into(), json!(v));
    }
    if let Some(v) = &args.idle {
        patch.insert("idle".into(), json!(parse_idle(v)?));
    }
    if let Some(v) = &args.idle_color {
        patch.insert("idleColor".into(), json!(parse_color(v)?));
    }
    if let Some(v) = args.idle_brightness {
        patch.insert("idleBrightness".into(), json!(v));
    }
    if let Some(v) = &args.sound {
        patch.insert("sound".into(), json!(parse_bool(v)?));
    }
    if let Some(v) = args.volume {
        patch.insert("volume".into(), json!(v));
    }
    if let Some(v) = &args.place_sound {
        patch.insert("placeSound".into(), json!(parse_place_sound(v)?));
    }
    if let Some(v) = &args.remove_sound {
        patch.insert("removeSound".into(), json!(parse_remove_sound(v)?));
    }
    if let Some(v) = args.place_volume {
        patch.insert("placeVolume".into(), json!(v));
    }
    if let Some(v) = args.remove_volume {
        patch.insert("removeVolume".into(), json!(v));
    }
    if let Some(v) = &args.celebration {
        let c = parse_celebration(v)?;
        if c < 0 {
            return Err("celebration setting cannot be 'stop'; use 'none' to disable".into());
        }
        patch.insert("celebration".into(), json!(c));
    }
    if let Some(v) = args.celebration_volume {
        patch.insert("celebrationVolume".into(), json!(v));
    }
    if let Some(v) = &args.startup {
        patch.insert("startup".into(), json!(parse_startup(v)?));
    }
    if let Some(v) = args.startup_volume {
        patch.insert("startupVolume".into(), json!(v));
    }

    let mut pulse = patch
        .get("pulse")
        .and_then(|v| v.as_object())
        .cloned()
        .unwrap_or_default();

    if let Some(v) = &args.pulse_style {
        pulse.insert("style".into(), json!(parse_pulse_style(v)?));
    }
    if let Some(v) = &args.pulse_curve {
        pulse.insert("curve".into(), json!(parse_pulse_curve(v)?));
    }
    if let Some(v) = args.pulse_period {
        pulse.insert("periodMs".into(), json!(v));
    }
    if let Some(v) = args.pulse_peak {
        pulse.insert("peak".into(), json!(v));
    }
    if let Some(v) = args.pulse_floor {
        pulse.insert("floor".into(), json!(v));
    }
    if let Some(v) = &args.pulse_gamma {
        pulse.insert("gamma".into(), json!(if parse_bool(v)? { 1 } else { 0 }));
    }
    if let Some(v) = &args.pulse_color {
        pulse.insert("color".into(), json!(parse_color(v)?));
    }
    if let Some(v) = args.pulse_white {
        pulse.insert("white".into(), json!(v));
    }
    if let Some(v) = args.pulse_duty {
        pulse.insert("dutyPercent".into(), json!(v));
    }
    if let Some(v) = args.pulse_delay {
        pulse.insert("delayMs".into(), json!(v));
    }
    if let Some(v) = args.pulse_fade {
        pulse.insert("fadeInMs".into(), json!(v));
    }
    if let Some(v) = args.pulse_spread {
        pulse.insert("spreadMs".into(), json!(v));
    }
    if let Some(v) = &args.pulse_approach_glow {
        pulse.insert(
            "approachGlow".into(),
            json!(if parse_bool(v)? { 1 } else { 0 }),
        );
    }

    if !pulse.is_empty() {
        patch.insert("pulse".into(), Value::Object(pulse));
    }

    if patch.is_empty() {
        return Err(
            "no settings specified; pass flags like --brightness 180 or --raw '{...}'".into(),
        );
    }
    Ok(Value::Object(patch))
}

async fn run(cli: Cli) -> Result<bool, String> {
    let dev = cli.device.as_deref();
    let scan_timeout = cli.scan_timeout;
    let as_json = cli.json;

    match cli.command {
        Command::Scan => {
            let devices = scan_devices(scan_timeout).await?;
            if as_json {
                out_json(&json!(devices));
            } else if devices.is_empty() {
                println!("No Karbo Labs devices found nearby.");
            } else {
                for d in devices {
                    let short_id = d.address.chars().take(8).collect::<String>();
                    println!("{:4} dBm  {}  {:<22}  {}", d.rssi, short_id, d.name, d.product);
                }
            }
            Ok(true)
        }

        Command::Info => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let hello = link.call("hello", None, 15.0).await?;
            let state = link.call("state.get", None, 15.0).await?;
            let labels = socket_labels_from_hello(&hello);
            let mask = state.get("present").and_then(|v| v.as_u64()).unwrap_or(0) as u32;
            let decoded = decode_sockets(mask, &labels);

            if as_json {
                out_json(&json!({
                    "device": link.device,
                    "hello": hello,
                    "state": state,
                    "sockets": decoded,
                }));
            } else {
                let name = hello
                    .get("name")
                    .and_then(|v| v.as_str())
                    .unwrap_or(&link.device.name);
                let model = hello
                    .get("model")
                    .and_then(|v| v.as_str())
                    .unwrap_or(&link.device.product);
                let caps = hello
                    .get("caps")
                    .and_then(|v| v.as_array())
                    .map(|a| {
                        a.iter()
                            .filter_map(|x| x.as_str())
                            .collect::<Vec<_>>()
                            .join(", ")
                    })
                    .unwrap_or_default();
                println!("{name}  ({model})");
                println!(
                    "  serial:       {}",
                    hello.get("serial").and_then(|v| v.as_str()).unwrap_or("-")
                );
                println!(
                    "  firmware:     {} (build {}, proto v{})",
                    hello.get("fw").and_then(|v| v.as_str()).unwrap_or("-"),
                    hello
                        .get("fwBuild")
                        .and_then(|v| v.as_i64())
                        .map(|n| n.to_string())
                        .unwrap_or_else(|| "-".into()),
                    hello
                        .get("proto")
                        .and_then(|v| v.as_i64())
                        .map(|n| n.to_string())
                        .unwrap_or_else(|| "-".into())
                );
                println!("  address:      {} ({} dBm)", link.device.address, link.device.rssi);
                println!("  caps:         {caps}");
                println!(
                    "  calibration:  {}",
                    state.get("calibration").and_then(|v| v.as_str()).unwrap_or("-")
                );
                println!("  sockets:      {}/{} home", decoded.present_count, decoded.total);
                println!("  rack:         {}", format_rack(&decoded, None));
                if !decoded.missing.is_empty() {
                    let m = decoded
                        .missing
                        .iter()
                        .map(|s| format!("{s}mm"))
                        .collect::<Vec<_>>()
                        .join(", ");
                    println!("  missing:      {m}");
                }
            }
            link.close().await;
            Ok(true)
        }

        Command::Status { strength } => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let hello = link.call("hello", None, 15.0).await?;
            let state = link.call("state.get", None, 15.0).await?;
            let labels = socket_labels_from_hello(&hello);
            let mask = state.get("present").and_then(|v| v.as_u64()).unwrap_or(0) as u32;
            let decoded = decode_sockets(mask, &labels);

            if as_json {
                let mut obj = serde_json::to_value(&decoded).unwrap_or(json!({}));
                if let Some(m) = obj.as_object_mut() {
                    m.insert("serial".into(), hello.get("serial").cloned().unwrap_or(Value::Null));
                    m.insert("name".into(), hello.get("name").cloned().unwrap_or(Value::Null));
                    m.insert(
                        "calibration".into(),
                        state.get("calibration").cloned().unwrap_or(Value::Null),
                    );
                    m.insert(
                        "strength".into(),
                        state.get("strength").cloned().unwrap_or(Value::Null),
                    );
                }
                out_json(&obj);
            } else {
                let st_vec: Option<Vec<u64>> = if strength {
                    state
                        .get("strength")
                        .and_then(|v| v.as_array())
                        .map(|arr| arr.iter().filter_map(|x| x.as_u64()).collect())
                } else {
                    None
                };
                let name = hello
                    .get("name")
                    .and_then(|v| v.as_str())
                    .unwrap_or(&link.device.name);
                let serial = hello.get("serial").and_then(|v| v.as_str()).unwrap_or("-");
                println!("{name} ({serial}) — {}/{} home", decoded.present_count, decoded.total);
                println!("{}", format_rack(&decoded, st_vec.as_deref()));
                if decoded.missing.is_empty() {
                    println!("All sockets home.");
                } else {
                    let m = decoded
                        .missing
                        .iter()
                        .map(|s| format!("{s}mm"))
                        .collect::<Vec<_>>()
                        .join(", ");
                    println!("Missing: {m}");
                }
            }
            link.close().await;
            Ok(true)
        }

        Command::Watch {
            live,
            duration,
            webhook,
            headers,
        } => {
            let parsed_headers = if webhook.is_some() {
                parse_headers(&headers)?
            } else {
                Vec::new()
            };

            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let hello = link.call("hello", None, 15.0).await?;
            let state = link.call("state.get", None, 15.0).await?;
            let labels = socket_labels_from_hello(&hello);
            let mut prev_mask = state.get("present").and_then(|v| v.as_u64()).unwrap_or(0) as u32;
            let serial = hello
                .get("serial")
                .and_then(|v| v.as_str())
                .unwrap_or(&link.device.address)
                .to_string();
            let dev_name = hello
                .get("name")
                .and_then(|v| v.as_str())
                .unwrap_or(&link.device.name)
                .to_string();

            if live {
                link.call("live", Some(json!({ "on": true })), 15.0).await?;
            }

            if !as_json {
                let mode = if live { " + 10Hz sensor stream" } else { "" };
                let wh = webhook
                    .as_deref()
                    .map(|u| format!(" -> webhook {u}"))
                    .unwrap_or_default();
                println!("Watching {dev_name} ({serial}){mode}{wh} (Ctrl+C to stop)");
                let decoded = decode_sockets(prev_mask, &labels);
                println!("  initial: {}", format_rack(&decoded, None));
            }

            let deadline = if duration > 0.0 {
                Some(Instant::now() + Duration::from_secs_f64(duration))
            } else {
                None
            };

            loop {
                let next_ev = if let Some(dl) = deadline {
                    let rem = dl.saturating_duration_since(Instant::now());
                    if rem.is_zero() {
                        break;
                    }
                    tokio::select! {
                        _ = tokio::signal::ctrl_c() => break,
                        res = tokio::time::timeout(rem, link.events.recv()) => match res {
                            Ok(Some(v)) => v,
                            _ => break,
                        }
                    }
                } else {
                    tokio::select! {
                        _ = tokio::signal::ctrl_c() => break,
                        res = link.events.recv() => match res {
                            Some(v) => v,
                            None => break,
                        }
                    }
                };

                let ts = iso_now();
                let ev_type = next_ev.get("ev").and_then(|v| v.as_str()).unwrap_or("");
                if ev_type == "sockets" {
                    let mask = next_ev
                        .get("present")
                        .and_then(|v| v.as_u64())
                        .unwrap_or(0) as u32;
                    let changes = diff_masks(prev_mask, mask, &labels);
                    prev_mask = mask;
                    let decoded = decode_sockets(mask, &labels);
                    let record = json!({
                        "timestamp": ts,
                        "event": "sockets",
                        "serial": serial,
                        "name": dev_name,
                        "changes": changes,
                        "present_count": decoded.present_count,
                        "total": decoded.total,
                        "present": decoded.present,
                        "missing": decoded.missing,
                        "mask": mask,
                    });

                    if as_json {
                        println!("{}", serde_json::to_string(&record).unwrap_or_default());
                    } else {
                        let summary = if changes.is_empty() {
                            format!("mask={mask:012b}")
                        } else {
                            changes
                                .iter()
                                .map(|c| format!("{}mm {}", c.socket, c.action))
                                .collect::<Vec<_>>()
                                .join(", ")
                        };
                        let missing_str = if decoded.missing.is_empty() {
                            " (all home)".to_string()
                        } else {
                            format!(" (missing: {})", decoded.missing.join(", "))
                        };
                        println!("[{ts}] {summary}{missing_str}");
                    }

                    if let Some(url) = &webhook
                        && let Err(err) =
                            post_json(url.clone(), record, parsed_headers.clone()).await
                    {
                        eprintln!("  webhook error: {err}");
                    }
                } else if ev_type == "live" {
                    let s = next_ev.get("s").cloned().unwrap_or(json!([]));
                    if as_json {
                        let rec = json!({
                            "timestamp": ts,
                            "event": "live",
                            "serial": serial,
                            "strength": s,
                        });
                        println!("{}", serde_json::to_string(&rec).unwrap_or_default());
                    } else {
                        let vals = s
                            .as_array()
                            .map(|a| {
                                a.iter()
                                    .map(|x| format!("{:3}", x.as_u64().unwrap_or(0)))
                                    .collect::<Vec<_>>()
                                    .join(" ")
                            })
                            .unwrap_or_default();
                        println!("[{ts}] live: {vals}");
                    }
                } else if as_json {
                    let mut obj = next_ev.as_object().cloned().unwrap_or_default();
                    obj.insert("timestamp".into(), json!(ts));
                    obj.insert("serial".into(), json!(serial));
                    println!(
                        "{}",
                        serde_json::to_string(&Value::Object(obj)).unwrap_or_default()
                    );
                } else {
                    println!("[{ts}] {next_ev}");
                }
            }

            if live {
                let _ = link.call("live", Some(json!({ "on": false })), 3.0).await;
            }
            link.close().await;
            Ok(true)
        }

        Command::Settings { action } => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let result = match action {
                SettingsAction::Get => link.call("settings.get", None, 15.0).await?,
                SettingsAction::Set(set_args) => {
                    let patch = build_settings_patch(&set_args)?;
                    link.call("settings.set", Some(patch), 15.0).await?
                }
                SettingsAction::Reset => link.call("reset", None, 15.0).await?,
            };
            if as_json {
                out_json(&result);
            } else {
                println!("{}", format_settings_human(&result));
            }
            link.close().await;
            Ok(true)
        }

        Command::Play { action } => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let (res, msg) = match action {
                PlayAction::Identify => (
                    link.call("identify", None, 15.0).await?,
                    "Played identify chime and flash.".to_string(),
                ),
                PlayAction::Celebrate { kind } => {
                    let k = parse_celebration(&kind)?;
                    (
                        link.call("celebrate", Some(json!({ "kind": k })), 15.0)
                            .await?,
                        format!("Triggered celebration: {}", celebration_name(k)),
                    )
                }
                PlayAction::Startup { kind } => {
                    let params = match kind {
                        Some(k) => Some(json!({ "kind": parse_startup(&k)? })),
                        None => None,
                    };
                    (
                        link.call("startup.play", params, 15.0).await?,
                        "Played startup greeting.".to_string(),
                    )
                }
                PlayAction::Sound { slot, kind } => {
                    if !matches!(slot.as_str(), "place" | "remove" | "tack") {
                        return Err(format!(
                            "invalid sound slot {slot:?}; expected place, remove, or tack"
                        ));
                    }
                    let mut p = json!({ "slot": slot });
                    if let Some(k) = kind {
                        p["kind"] = json!(k);
                    }
                    (
                        link.call("sound.play", Some(p), 15.0).await?,
                        format!("Played sound slot: {slot}"),
                    )
                }
                PlayAction::Pulse {
                    sockets,
                    ms,
                    restart,
                } => {
                    let hello = link.call("hello", None, 15.0).await?;
                    let labels = socket_labels_from_hello(&hello);
                    let mask = encode_socket_mask(&sockets, &labels)?;
                    let res = link
                        .call(
                            "pulse.preview",
                            Some(json!({ "ms": ms, "mask": mask, "restart": restart })),
                            15.0,
                        )
                        .await?;
                    (
                        res,
                        format!("Previewing pulse for {ms} ms (mask 0x{mask:03X})."),
                    )
                }
            };
            if as_json {
                out_json(&json!({ "ok": true, "result": res }));
            } else {
                println!("{msg}");
            }
            link.close().await;
            Ok(true)
        }

        Command::Calibrate { action } => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            match action {
                CalibrateAction::Empty => {
                    let res = link.call("cal.empty", None, 15.0).await?;
                    if as_json {
                        out_json(&res);
                    } else {
                        println!(
                            "Calibration: {}",
                            res.get("calibration").and_then(|v| v.as_str()).unwrap_or("-")
                        );
                    }
                }
                CalibrateAction::Full => {
                    let res = link.call("cal.full", None, 15.0).await?;
                    if as_json {
                        out_json(&res);
                    } else {
                        println!(
                            "Calibration: {}",
                            res.get("calibration").and_then(|v| v.as_str()).unwrap_or("-")
                        );
                    }
                }
                CalibrateAction::Pair { state } => {
                    if !matches!(state.as_str(), "empty" | "full") {
                        return Err(format!(
                            "invalid pair state {state:?}; expected 'empty' or 'full'"
                        ));
                    }
                    let res = link
                        .call("cal.pair", Some(json!({ "state": state })), 15.0)
                        .await?;
                    if as_json {
                        out_json(&res);
                    } else {
                        println!(
                            "Calibration: {}",
                            res.get("calibration").and_then(|v| v.as_str()).unwrap_or("-")
                        );
                    }
                }
                CalibrateAction::Wizard => {
                    let mut res = link
                        .call("cal.wizard", Some(json!({ "action": "start" })), 15.0)
                        .await?;
                    loop {
                        let phase = res.get("phase").and_then(|v| v.as_str()).unwrap_or("");
                        let step = res.get("step").and_then(|v| v.as_i64()).unwrap_or(0);
                        let total = res.get("total").and_then(|v| v.as_i64()).unwrap_or(14);
                        let sock = res.get("socket").and_then(|v| v.as_str()).unwrap_or("?");
                        if phase == "done" {
                            if as_json {
                                out_json(&res);
                            } else {
                                println!("Calibration complete!");
                            }
                            break;
                        }
                        let prompt = match phase {
                            "empty" => format!(
                                "[{step}/{total}] Remove ALL sockets, then press Enter (or 'q' to cancel): "
                            ),
                            "full" => format!(
                                "[{step}/{total}] Insert ALL sockets, then press Enter (or 'q' to cancel): "
                            ),
                            _ => format!(
                                "[{step}/{total}] Remove ONLY the {sock}mm socket, then press Enter (or 'q' to cancel): "
                            ),
                        };
                        print!("{prompt}");
                        let _ = io::stdout().flush();
                        let mut line = String::new();
                        io::stdin()
                            .read_line(&mut line)
                            .map_err(|e| format!("stdin read error: {e}"))?;
                        let ans = line.trim().to_ascii_lowercase();
                        if matches!(ans.as_str(), "q" | "quit" | "cancel") {
                            let _ = link
                                .call("cal.wizard", Some(json!({ "action": "cancel" })), 15.0)
                                .await;
                            println!("Calibration cancelled.");
                            break;
                        }
                        res = link
                            .call("cal.wizard", Some(json!({ "action": "next" })), 15.0)
                            .await?;
                    }
                }
            }
            link.close().await;
            Ok(true)
        }

        Command::Ota { file } => {
            let image = std::fs::read(&file)
                .map_err(|e| format!("failed to read {}: {e}", file.display()))?;
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let info = link.call("hello", None, 15.0).await?;
            let fname = file
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("firmware.bin");
            if !as_json {
                println!(
                    "{} ({}): fw {} build {} -> {} ({} bytes)",
                    info.get("name")
                        .and_then(|v| v.as_str())
                        .unwrap_or(&link.device.name),
                    info.get("serial").and_then(|v| v.as_str()).unwrap_or("-"),
                    info.get("fw").and_then(|v| v.as_str()).unwrap_or("-"),
                    info.get("fwBuild")
                        .and_then(|v| v.as_i64())
                        .map(|n| n.to_string())
                        .unwrap_or_else(|| "-".into()),
                    fname,
                    image.len()
                );
            }

            let summary = link
                .ota_flash(&image, |acked, total, rate| {
                    if !as_json {
                        let pct = (acked * 100) / total.max(1);
                        print!("\r  {pct:3}%  {acked}/{total} bytes  ({rate:5.1} KiB/s)");
                        let _ = io::stdout().flush();
                    }
                })
                .await?;

            if as_json {
                let mut obj = summary.as_object().cloned().unwrap_or_default();
                obj.insert("ok".into(), json!(true));
                obj.insert("serial".into(), info.get("serial").cloned().unwrap_or(Value::Null));
                out_json(&Value::Object(obj));
            } else {
                println!();
                println!(
                    "Done in {}s ({} KiB/s); device restarting.",
                    summary.get("seconds").and_then(|v| v.as_f64()).unwrap_or(0.0),
                    summary
                        .get("kib_per_sec")
                        .and_then(|v| v.as_f64())
                        .unwrap_or(0.0)
                );
            }
            link.close().await;
            Ok(true)
        }

        Command::Reboot => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let res = link.call("reboot", None, 15.0).await?;
            if as_json {
                out_json(&json!({ "ok": true, "result": res }));
            } else {
                println!("Rebooting device.");
            }
            link.close().await;
            Ok(true)
        }

        Command::Call { method, params } => {
            let parsed = match params {
                Some(raw) => Some(
                    serde_json::from_str::<Value>(&raw)
                        .map_err(|e| format!("invalid JSON params: {e}"))?,
                ),
                None => None,
            };
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let res = link.call(&method, parsed, 15.0).await?;
            out_json(&res);
            link.close().await;
            Ok(true)
        }

        Command::Test => {
            let mut link = KarboLink::connect(dev, scan_timeout).await?;
            let mut all_ok = true;
            let mut checks: Vec<Value> = Vec::new();

            async fn run_check(
                label: &str,
                res: Result<Value, String>,
                expect_err: bool,
                as_json: bool,
                all_ok: &mut bool,
                checks: &mut Vec<Value>,
            ) -> Option<Value> {
                match res {
                    Ok(v) => {
                        let passed = !expect_err;
                        if !passed {
                            *all_ok = false;
                        }
                        checks.push(json!({ "label": label, "ok": passed }));
                        if !as_json {
                            if passed {
                                println!("ok   {label}");
                            } else {
                                println!("FAIL {label}: expected error, got {v}");
                            }
                        }
                        Some(v)
                    }
                    Err(e) => {
                        let passed = expect_err;
                        if !passed {
                            *all_ok = false;
                        }
                        checks.push(json!({ "label": label, "ok": passed, "error": e }));
                        if !as_json {
                            if passed {
                                println!("ok   {label} (rejected: {e})");
                            } else {
                                println!("FAIL {label}: {e}");
                            }
                        }
                        None
                    }
                }
            }

            let t0 = Instant::now();
            let hello = run_check(
                "hello",
                link.call("hello", None, 15.0).await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;
            if let Some(h) = &hello
                && !as_json
            {
                println!(
                    "     {} {} fw {} ({} ms)",
                    h.get("model").and_then(|v| v.as_str()).unwrap_or("-"),
                    h.get("serial").and_then(|v| v.as_str()).unwrap_or("-"),
                    h.get("fw").and_then(|v| v.as_str()).unwrap_or("-"),
                    t0.elapsed().as_millis()
                );
            }

            let before = run_check(
                "settings.get",
                link.call("settings.get", None, 15.0).await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;

            if let Some(b) = &before {
                if let Some(vol) = b.get("volume") {
                    run_check(
                        "settings.set volume",
                        link.call("settings.set", Some(json!({ "volume": vol })), 15.0)
                            .await,
                        false,
                        as_json,
                        &mut all_ok,
                        &mut checks,
                    )
                    .await;
                }
                if let Some(peak) = b.get("pulse").and_then(|p| p.get("peak")) {
                    run_check(
                        "settings.set pulse.peak",
                        link.call(
                            "settings.set",
                            Some(json!({ "pulse": { "peak": peak } })),
                            15.0,
                        )
                        .await,
                        false,
                        as_json,
                        &mut all_ok,
                        &mut checks,
                    )
                    .await;
                }
            }

            run_check(
                "reject volume 300",
                link.call("settings.set", Some(json!({ "volume": 300 })), 15.0)
                    .await,
                true,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;
            run_check(
                "reject floor > peak",
                link.call(
                    "settings.set",
                    Some(json!({ "pulse": { "floor": 255, "peak": 10 } })),
                    15.0,
                )
                .await,
                true,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;
            run_check(
                "reject unknown method",
                link.call("nope", None, 15.0).await,
                true,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;

            let state = run_check(
                "state.get",
                link.call("state.get", None, 15.0).await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;
            if let Some(s) = &state
                && !as_json
            {
                let p = s.get("present").and_then(|v| v.as_u64()).unwrap_or(0);
                let c = s.get("calibration").and_then(|v| v.as_str()).unwrap_or("-");
                println!("     present={p:012b} calibration={c}");
            }

            run_check(
                "live on",
                link.call("live", Some(json!({ "on": true })), 15.0).await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;

            let mut live_count = 0usize;
            let end = Instant::now() + Duration::from_millis(1500);
            while Instant::now() < end {
                let rem = end.saturating_duration_since(Instant::now());
                match tokio::time::timeout(rem, link.events.recv()).await {
                    Ok(Some(ev)) if ev.get("ev").and_then(|v| v.as_str()) == Some("live") => {
                        live_count += 1;
                    }
                    Ok(Some(_)) => {}
                    _ => break,
                }
            }
            let live_ok = live_count >= 10;
            all_ok &= live_ok;
            checks.push(json!({ "label": "live events", "ok": live_ok, "count": live_count }));
            if !as_json {
                println!(
                    "{} live events: {live_count} in 1.5s",
                    if live_ok { "ok  " } else { "FAIL" }
                );
            }

            run_check(
                "live off",
                link.call("live", Some(json!({ "on": false })), 15.0).await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;

            if let Some(b) = &before {
                let big = json!({ "name": b.get("name"), "pulse": b.get("pulse") });
                run_check(
                    "multi-chunk set",
                    link.call("settings.set", Some(big), 15.0).await,
                    false,
                    as_json,
                    &mut all_ok,
                    &mut checks,
                )
                .await;
                let after = run_check(
                    "settings unchanged",
                    link.call("settings.get", None, 15.0).await,
                    false,
                    as_json,
                    &mut all_ok,
                    &mut checks,
                )
                .await;
                if after.as_ref() != Some(b) {
                    all_ok = false;
                    checks.push(json!({ "label": "settings diff", "ok": false }));
                    if !as_json {
                        println!("FAIL settings changed during round-trip");
                    }
                }
            }

            run_check(
                "pulse.preview",
                link.call(
                    "pulse.preview",
                    Some(json!({ "ms": 1500, "mask": 0b1010_1010_1010u32 })),
                    15.0,
                )
                .await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;
            run_check(
                "identify",
                link.call("identify", None, 15.0).await,
                false,
                as_json,
                &mut all_ok,
                &mut checks,
            )
            .await;

            link.close().await;

            if as_json {
                out_json(&json!({ "ok": all_ok, "checks": checks }));
            } else {
                println!("{}", if all_ok { "ALL OK" } else { "FAILURES" });
            }
            Ok(all_ok)
        }
    }
}

#[tokio::main]
async fn main() -> ExitCode {
    let cli = Cli::parse();
    let as_json = cli.json;
    match run(cli).await {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(err) => {
            if as_json {
                out_json(&json!({ "ok": false, "error": err }));
            } else {
                eprintln!("error: {err}");
            }
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_settings_patch_partial() {
        let cli = Cli::parse_from([
            "karbolabs-cli",
            "settings",
            "set",
            "--brightness",
            "180",
            "--idle",
            "backlight",
            "--idle-color",
            "#FF8800",
            "--pulse-style",
            "heartbeat",
            "--pulse-color",
            "#FF0000",
            "--json",
        ]);
        assert!(cli.json);
        let Command::Settings {
            action: SettingsAction::Set(args),
        } = cli.command
        else {
            panic!("expected settings set");
        };
        let patch = build_settings_patch(&args).unwrap();
        assert_eq!(
            patch,
            json!({
                "brightness": 180,
                "idle": 2,
                "idleColor": 0xFF8800,
                "pulse": {
                    "style": 2,
                    "color": 0xFF0000
                }
            })
        );
    }

    #[test]
    fn test_global_flags_before_or_after() {
        let a = Cli::parse_from(["karbolabs-cli", "--json", "-d", "19DE", "status"]);
        let b = Cli::parse_from(["karbolabs-cli", "status", "--json", "-d", "19DE"]);
        assert_eq!(a.json, b.json);
        assert_eq!(a.device, b.device);
        assert!(a.json);
        assert_eq!(a.device.as_deref(), Some("19DE"));
    }
}
