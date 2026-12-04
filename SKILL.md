---
name: karbolabs-cli
description: Control Karbo Labs hardware (Socket Guardian, Bit Guardian) over BLE — discover multiple racks, identify units, check missing sockets, stream events, forward HTTP webhooks, configure LEDs/sounds/celebrations/pulse, calibrate, and flash firmware via karbolabs-cli.
---

# karbolabs-cli

Use `karbolabs-cli` to discover, identify, configure, monitor, and flash nearby Karbo Labs BLE hardware. Always pass `--json` when parsing output programmatically (global flags `-d`, `--all`, `--json`, `--scan-timeout` work before or after any subcommand).

## Install / run (Python 3.10+, only dependency: `bleak`)

```sh
# Zero-install with uv
uvx --from git+https://github.com/larskarbo/karbolabs-sdk karbolabs-cli scan --probe --json

# Or install globally
uv tool install git+https://github.com/larskarbo/karbolabs-sdk
# (or: pip install git+https://github.com/larskarbo/karbolabs-sdk)
```

## Important notes before you start

- **BLE-only today:** Stock Socket Guardian firmware (`fw 1.5.x`) speaks BLE only (up to 3 simultaneous connections, safe alongside the mobile app). On-device Wi-Fi configuration is **not** in stock firmware yet; to push events to an HTTP server today, use `karbolabs-cli watch --all --webhook <URL>` from a host with Bluetooth.
- **Always probe when scanning multiple units:** Every rack advertises the generic BLE name `"Socket Guardian"`. Run `karbolabs-cli scan --probe --json` to get each unit's real `serial`, custom `name`, firmware version, and missing sockets.

## Multi-device setup workflow

```sh
# 1. Find all nearby units with serials, names, firmware, and socket status
karbolabs-cli scan --probe --json

# 2. Blink & chime one unit so the user knows which physical rack it is
karbolabs-cli play identify -d SG-0ABF3E

# 3. Name each rack (then you can target it by name, serial, or address prefix)
karbolabs-cli settings set -d SG-0ABF3E --set-name "Bay 1" --json

# 4. Configure LEDs, sounds, and pulse across one unit (-d) or every nearby unit (--all)
karbolabs-cli settings set --all --brightness 200 --celebration lightsaber --pulse-style heartbeat --pulse-color "#FF2200" --json

# 5. Stream all racks or forward every socket remove/return event to an HTTP webhook (auto-reconnects)
karbolabs-cli watch --all --webhook https://example.com/events --header "Authorization: Bearer TOKEN"
```

## Common commands

- **Inspect devices:** `karbolabs-cli info --all --json` or `karbolabs-cli status --all --strength --json`
- **Read / patch / reset settings:**
  - `karbolabs-cli settings get -d "Bay 1" --json`
  - `karbolabs-cli settings set -d "Bay 1" --idle backlight --idle-color "#FFAA00" --place-volume 180 --remove-volume 160 --celebration mission-passed --json`
  - `karbolabs-cli settings reset -d "Bay 1"` (keeps calibration)
- **Preview lights & sounds:**
  - `karbolabs-cli play identify -d "Bay 1"`
  - `karbolabs-cli play celebrate lightsaber -d "Bay 1"` (`random`, `wave`, `twinkle`, `fireworks`, `fanfare`, `glissando`, `mission-passed`, `power-cell`, `lightsaber`, `stop`)
  - `karbolabs-cli play startup harp -d "Bay 1"` (`sunrise`, `strum`, `harp`)
  - `karbolabs-cli play sound place -d "Bay 1"` (`place`, `remove`, `tack`)
  - `karbolabs-cli play pulse --sockets 10,12 --ms 4000 -d "Bay 1"`
- **Calibrate:** `karbolabs-cli calibrate empty`, `calibrate full`, `calibrate pair full|empty`, `calibrate wizard`
- **Flash firmware over BLE:** `karbolabs-cli ota firmware.bin -d "Bay 1"`
- **Raw JSON-RPC escape hatch (any method in PROTOCOL.md):**
  ```sh
  karbolabs-cli call state.get -d "Bay 1"
  karbolabs-cli call settings.set '{"idle": 2, "idleColor": 16744448}' -d "Bay 1"
  ```

## Targeting devices

- Omit `-d` to target the nearest (strongest RSSI) device.
- Pass `-d <name-or-serial-or-address>` (e.g. `-d "Bay 1"`, `-d SG-0ABF3E`, or `-d 19DE34B6`) to target one rack.
- Pass `--all` on `info`, `status`, `watch`, `settings`, `play`, or `reboot` to act across all nearby racks concurrently.
