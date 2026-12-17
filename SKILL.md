---
name: karbolabs-cli
description: Discover and configure Karbo Labs hardware (Socket Guardian, Bit Guardian) over BLE — identify multiple racks, set up on-device Wi-Fi and direct HTTP/HTTPS webhooks, configure LEDs/sounds/celebrations/pulse, calibrate, watch events, and flash firmware via karbolabs-cli.
---

# karbolabs-cli

Use `karbolabs-cli` to discover, identify, and configure nearby Karbo Labs BLE hardware (Wi-Fi, webhooks, names, LEDs, sounds, calibration, OTA). Always pass `--json` when parsing output programmatically (global flags `-d`, `--all`, `--json`, `--scan-timeout` work before or after any subcommand).

## Install / run (Python 3.10+, only dependency: `bleak`)

```sh
# Zero-install with uv — always start here to discover AND greet all nearby racks!
uvx --from git+https://github.com/larskarbo/karbolabs-sdk karbolabs-cli greet --json

# Or install globally
uv tool install git+https://github.com/larskarbo/karbolabs-sdk
# (or: pip install git+https://github.com/larskarbo/karbolabs-sdk)
```

## Multi-rack onboarding workflow (greet -> name -> Wi-Fi -> webhook -> sounds)

**Always start a session with `karbolabs-cli greet --json`** — it discovers every nearby rack, reads each unit's real serial/name/firmware/sockets, and sweeps a synchronized aurora light + rising arpeggio wave across all connected racks (`1 → 2 → 3`) so the user immediately sees and hears that you're connected.

```sh
# 1. Discover + greet all nearby racks in one command (synchronized multi-rack light & arpeggio wave!)
karbolabs-cli greet --json

# 2. Blink & chime one specific rack so the user knows which physical unit is which
karbolabs-cli play identify -d SG-0ABF3E

# 3. Name each rack (afterward you can target by name, serial, or address prefix)
karbolabs-cli settings set -d SG-0ABF3E --set-name "Bay 1" --json

# 4. Scan 2.4 GHz Wi-Fi and connect all racks to shop Wi-Fi (waits for IP)
karbolabs-cli wifi scan --json
karbolabs-cli wifi set --all --ssid "ShopWiFi" --password "SECRET" --json

# 5. Point all racks directly at your HTTP/HTTPS webhook and test end-to-end over Wi-Fi
karbolabs-cli webhook set --all --url "https://tools.example.com/events" --auth "Bearer TOKEN" --heartbeat 300 --json
karbolabs-cli webhook test --all --json

# 6. Configure LEDs, sounds, celebrations, and missing-socket pulse
karbolabs-cli settings set --all --brightness 200 --celebration lightsaber --pulse-style heartbeat --pulse-color "#FF2200" --json
```

## Common commands

- **Inspect devices:** `karbolabs-cli info --all --json`, `karbolabs-cli status --all --strength --json`
- **Wi-Fi (on-device, 2.4 GHz, fw 1.5.12+):**
  - `karbolabs-cli wifi scan --json`
  - `karbolabs-cli wifi status --all --json`
  - `karbolabs-cli wifi set --all --ssid "ShopWiFi" --password "SECRET" --json`
  - `karbolabs-cli wifi clear -d "Bay 1" --json`
- **Webhooks (on-device direct HTTP/HTTPS POST, fw 1.5.12+):**
  - `karbolabs-cli webhook status --all --json`
  - `karbolabs-cli webhook set --all --url "https://..." --auth "Bearer ..." --header-name "Authorization" --heartbeat 300 --json`
  - `karbolabs-cli webhook test --all --json`
  - `karbolabs-cli webhook clear -d "Bay 1" --json`
- **Settings (partial patch, safe alongside mobile app):**
  - `karbolabs-cli settings get -d "Bay 1" --json`
  - `karbolabs-cli settings set -d "Bay 1" --idle backlight --idle-color "#FFAA00" --place-volume 180 --remove-volume 160 --celebration mission-passed --json`
  - `karbolabs-cli settings reset -d "Bay 1"` (keeps calibration, Wi-Fi, and webhook)
- **Preview lights & sounds:**
  - `karbolabs-cli play identify -d "Bay 1"`
  - `karbolabs-cli play celebrate lightsaber -d "Bay 1"` (`random`, `wave`, `twinkle`, `fireworks`, `fanfare`, `glissando`, `mission-passed`, `power-cell`, `lightsaber`, `stop`)
  - `karbolabs-cli play startup harp -d "Bay 1"` (`sunrise`, `strum`, `harp`)
  - `karbolabs-cli play sound place -d "Bay 1"` (`place`, `remove`, `tack`)
  - `karbolabs-cli play pulse --sockets 10,12 --ms 4000 -d "Bay 1"`
- **Live BLE stream (optional fallback without Wi-Fi):** `karbolabs-cli watch --all --json` (also supports `--webhook URL`)
- **Calibrate:** `karbolabs-cli calibrate empty | full | pair full|empty | wizard`
- **OTA firmware update over BLE:** `karbolabs-cli ota firmware.bin -d "Bay 1"`
- **Custom firmware:** Full ESP32-C3 source lives in `firmware/socket-guardian/socket-organizer/` (compile with `arduino-cli compile --output-dir build firmware/socket-guardian/socket-organizer`, then flash over BLE with `karbolabs-cli ota build/socket-organizer.ino.bin`).
- **Raw JSON-RPC escape hatch (any method in PROTOCOL.md):** `karbolabs-cli call <method> '[json]'`

## Targeting devices

- Omit `-d` to target the nearest (strongest RSSI) device.
- Pass `-d <name-or-serial-or-address>` (e.g. `-d "Bay 1"`, `-d SG-0ABF3E`, or `-d 19DE34B6`) to target one rack.
- Pass `--all` on `info`, `status`, `wifi`, `webhook`, `settings`, `play`, `watch`, or `reboot` to act across all nearby racks concurrently.
