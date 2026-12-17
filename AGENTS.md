# Karbo Labs SDK — Agent Guide

This repository (`larskarbo/karbolabs-sdk`) is the open developer & AI-agent SDK for [Karbo Labs](https://karbolabs.com) hardware — starting with **Socket Guardian** (smart 12-slot metric socket rack: 4, 4.5, 5, 5.5, 6, 7, 8, 9, 10, 11, 12, 13 mm).

`karbolabs-cli` is designed primarily to **discover, identify, and configure** racks over BLE (naming, Wi-Fi, webhooks, lights, sounds, calibration, OTA). Once Wi-Fi and a webhook are configured on a rack, the rack POSTs live socket events directly to your server over Wi-Fi — no laptop or phone required.

Everything here is intentionally tiny and readable so you can either run `karbolabs-cli` directly or read [karbolabs_cli.py](karbolabs_cli.py) + [PROTOCOL.md](PROTOCOL.md) and build your own integration in minutes.

## Quick install / run

Single dependency (`bleak`), Python 3.10+, works on **macOS, Windows, and Linux**:

```sh
# Zero-install (recommended if `uv` is available) — discovers all racks AND plays a synchronized greeting wave!
uvx --from git+https://github.com/larskarbo/karbolabs-sdk karbolabs-cli greet --json

# Or install the `karbolabs-cli` command globally
uv tool install git+https://github.com/larskarbo/karbolabs-sdk
# (without uv: pip install git+https://github.com/larskarbo/karbolabs-sdk)
```

Always pass `--json` when parsing output programmatically (global flags `-d`, `--all`, `--json`, `--scan-timeout` work before or after any subcommand).

## Good to know up front

- **Always start with `karbolabs-cli greet --json`:** Instead of a silent scan, start every session with `greet` (alias: `hi`). In one command it discovers every nearby rack, reads each unit's real `serial`, custom `name`, firmware, capabilities, and socket status — **and** sweeps a synchronized aurora light & rising pentatonic arpeggio wave across all connected racks (`1 → 2 → 3`) ending in a unified chord bloom. The user gets instant visual + audio confirmation that you found all their hardware (and sees the wave order `1/3`, `2/3`, `3/3` matching your JSON output!).
- **BLE for setup, Wi-Fi for production:** Up to 3 BLE apps/CLIs can connect at once (safe alongside the iOS/Android Karbo Labs app). Once you configure Wi-Fi + webhook on the rack, it connects to 2.4 GHz Wi-Fi on its own and POSTs directly to your HTTPS/HTTP endpoint with zero cloud middleman.
- **2.4 GHz Wi-Fi only:** Socket Guardian uses an ESP32-C3 (2.4 GHz Wi-Fi only — 5 GHz-only SSIDs won't appear in `wifi scan`).
- **BLE names:** Every rack advertises the generic BLE name `"Socket Guardian"` (never the user's custom name). `greet --json` and `scan --probe --json` connect briefly to read real serials and custom names.
- **Capabilities check:** `greet --json` and `info --json` report `caps` (look for `"wifi"`, `"webhook"`, `"greet"` on fw 1.5.12+). If an older rack doesn't have `"wifi"` yet, you can still stream events over BLE via `karbolabs-cli watch --all --webhook ...` or update firmware with `karbolabs-cli ota`.
- **Safe partial updates:** `settings set` and `webhook set` only patch the fields you pass and never clobber unrelated settings. Passwords and webhook auth tokens are write-only (never echoed back over BLE).

## Playbook: onboarding multiple racks (e.g. 2–3 units in a shop)

1. **Discover and greet every nearby rack in one command (always do this first!):**
   ```sh
   karbolabs-cli greet --json
   ```
   Sweeps a synchronized light + arpeggio wave across all nearby racks (`1 → 2 → 3`) and returns each unit's `order`, `address`, `serial` (e.g. `SG-0ABF3E`), `name`, `fw`, `caps`, `present_count`, `total`, and `missing`. *(If you ever need a silent discovery without lights/sound, use `karbolabs-cli scan --probe --json`.)*

2. **Physically identify which rack is which:**
   ```sh
   karbolabs-cli play identify -d SG-0ABF3E
   ```
   Flashes the LEDs and plays a soft 3-note chime on that rack so the user can tell you which physical unit is Bay 1 / Bench / etc.

3. **Name each rack individually:**
   ```sh
   karbolabs-cli settings set -d SG-0ABF3E --set-name "Bay 1" --json
   karbolabs-cli settings set -d SG-0C12FA --set-name "Bay 2" --json
   ```
   Once named, you can target any rack by custom name (`-d "Bay 1"`), serial (`-d SG-0ABF3E`), or BLE address prefix (`-d 19DE34B6`).

4. **Connect all racks to shop Wi-Fi (2.4 GHz):**
   ```sh
   # Optional: see which 2.4 GHz SSIDs the rack can hear
   karbolabs-cli wifi scan --json

   # Connect all nearby racks at once (waits for IP and reports RSSI)
   karbolabs-cli wifi set --all --ssid "ShopWiFi" --password "SECRET" --json

   # Check Wi-Fi status & MAC addresses anytime
   karbolabs-cli wifi status --all --json
   ```

5. **Configure the on-device HTTP/HTTPS webhook and verify end-to-end:**
   ```sh
   # Point all racks directly at your server (supports HTTPS with built-in Mozilla root CAs)
   karbolabs-cli webhook set --all \
     --url "https://tools.example.com/api/socket-guardian" \
     --auth "Bearer YOUR_TOKEN" \
     --heartbeat 300 \
     --json

   # Have each rack itself POST a live "test" event over Wi-Fi right now
   karbolabs-cli webhook test --all --json
   ```
   *(Tip: pass `--header-name "X-API-Key"` if your server uses a custom auth header instead of `Authorization`, or `--insecure on` for self-signed dev HTTPS endpoints.)*

6. **Configure LEDs, sounds, celebrations, and missing-socket pulse** (one rack with `-d`, or all at once with `--all`):
   ```sh
   karbolabs-cli settings set --all \
     --brightness 200 \
     --idle backlight --idle-color "#FFAA00" --idle-brightness 60 \
     --celebration lightsaber --celebration-volume 180 \
     --pulse-style heartbeat --pulse-color "#FF2200" --pulse-delay 5000 \
     --json
   ```
   Preview any effect live for the user:
   ```sh
   karbolabs-cli play celebrate lightsaber -d "Bay 1"
   karbolabs-cli play sound place -d "Bay 1"
   karbolabs-cli play pulse --sockets 10,12 --ms 4000 -d "Bay 1"
   ```

## Exact webhook JSON payload (sent directly by each rack over Wi-Fi)

Every POST has `Content-Type: application/json` and optional auth header:

```json
{
  "event": "sockets",
  "serial": "SG-0ABF3E",
  "name": "Bay 1",
  "product": "socket-guardian",
  "fw": "1.5.12",
  "uptime": 142,
  "changes": [
    { "index": 8, "socket": "10", "action": "removed", "present": false }
  ],
  "present_count": 11,
  "total": 12,
  "present": ["4", "4.5", "5", "5.5", "6", "7", "8", "9", "11", "12", "13"],
  "missing": ["10"],
  "mask": 3839
}
```

Event types:
- `"online"`: sent once when Wi-Fi connects (current ground-truth rack snapshot)
- `"sockets"`: sent whenever any socket is removed or returned (150 ms debounce coalesces simultaneous grabs; automatic retries on transient failure + resync on reconnect)
- `"heartbeat"`: periodic check-in if `--heartbeat <sec>` is set (`30–86400`)
- `"test"`: triggered by `karbolabs-cli webhook test`

## Available settings & enum values

| Setting | Flag | Values |
|---|---|---|
| Name | `--set-name` | 1–24 bytes |
| Brightness / LEDs | `--brightness`, `--lights` | `0–255`, `on`/`off` |
| Idle mode | `--idle` | `off`, `rainbow`, `backlight`, `mystery` |
| Idle color / level | `--idle-color`, `--idle-brightness` | `#RRGGBB` (`#FFFFFF` = warm white), `0–255` |
| Celebrations | `--celebration` | `random`, `wave`, `twinkle`, `fireworks`, `fanfare`, `glissando` (`piano`), `none`, `mission-passed`, `power-cell`, `lightsaber` |
| Startup greeting | `--startup` | `none`, `sunrise`, `strum`, `harp` |
| Place / remove sound | `--place-sound`, `--remove-sound` | `none`/`chime`, `none`/`tack` |
| Per-category volumes | `--place-volume`, `--remove-volume`, `--celebration-volume`, `--startup-volume` | `0–255` (`0` = muted) |
| Missing-socket pulse | `--pulse-style`, `--pulse-curve` | `breathe`/`blink`/`heartbeat`/`solid`/`off`; `sine`/`breath`/`triangle` |
| Pulse color & timing | `--pulse-color`, `--pulse-white`, `--pulse-period`, `--pulse-peak`, `--pulse-floor`, `--pulse-delay`, `--pulse-fade`, `--pulse-spread`, `--pulse-approach-glow` | See [PROTOCOL.md](PROTOCOL.md) for exact bounds |

## Embedding in Python or other languages

- **Python:** `karbolabs_cli.py` is a clean single-file reference client — import `KarboLink` and `scan_devices` directly, or copy `KarboLink` into your own service.
- **Any other language:** [PROTOCOL.md](PROTOCOL.md) specifies the complete GATT + newline-delimited JSON-RPC + Wi-Fi/Webhook + OTA protocol.
- **Raw RPC escape hatch:** `karbolabs-cli call <method> '[json]'` calls any current or future protocol method directly.

## Custom firmware (open source in this repo)

The complete Socket Guardian ESP32-C3 firmware source is in `firmware/socket-guardian/socket-organizer/` with `sketch.yaml` pinning `esp32:esp32 (3.3.7)` and all required libraries (`Adafruit NeoPixel`, `NimBLE-Arduino`, `ArduinoJson`).

Build and flash over BLE (no USB cable needed):
```sh
arduino-cli compile --output-dir build firmware/socket-guardian/socket-organizer
karbolabs-cli ota build/socket-organizer.ino.bin -d "Bay 1"
```

Key files when customizing:
- `socket-organizer.ino`: main loop, LDC1614 sensing/calibration, LED animations (`drawCompletionWave`, `drawTwinkle`, `drawFireworks`, `drawFanfare`, `drawMissionPassed`, `drawPowerCell`, `drawLightsaber`), and I2S audio playback (`playProgmemAdpcm16k`, `playDefaultPlace`, `playTack`).
- `custom_celebrations_pcm.h`: celebration audio clips encoded as **16 kHz mono 4-bit IMA-ADPCM** (high-pass around 400 Hz and keep peaks clean so the 1511 micro speaker does not distort).
- `place_pcm.h` / `tack_pcm.h`: raw signed 16-bit LE PCM (`24 kHz` mono for place, `48 kHz` mono for tack).
- `startup_themes.h`: synthesized power-on chimes and multi-rack `greet` arpeggio.
- `karbo_ble.h` / `karbo_net.h`: BLE GATT JSON-RPC, BLE OTA, Wi-Fi STA, and HTTPS webhooks. Keep BLE + OTA intact so you can keep updating wirelessly, and watch ESP32-C3 heap (keep large assets `PROGMEM` in flash so 4096-bit RSA TLS handshakes stay comfortable).

Recovery if a custom build breaks BLE: plug in USB-C and run `arduino-cli upload -p <serial-port> firmware/socket-guardian/socket-organizer` (hold BOOT while plugging in if needed), or flash a stock `.bin` from GitHub Releases.

## Troubleshooting

- **macOS:** The terminal / IDE running `karbolabs-cli` needs Bluetooth permission (*System Settings → Privacy & Security → Bluetooth*).
- **Wi-Fi won't join:** Make sure the SSID is **2.4 GHz** (not 5 GHz-only) — verify with `karbolabs-cli wifi scan`. Check `lastError` in `karbolabs-cli wifi status --json`.
- **Webhook fails:** Run `karbolabs-cli webhook test --json` to see the exact HTTP status or TLS/network error, and `karbolabs-cli webhook status --json` for cumulative `sentCount` / `failCount` / `lastError`.
- **Calibration:** If a slot misreads after moving to a new surface, run `karbolabs-cli calibrate empty` (all sockets out) or `karbolabs-cli calibrate full` (all sockets in), or 2-point with `calibrate pair full`/`empty`.
