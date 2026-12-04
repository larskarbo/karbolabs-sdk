# Karbo Labs SDK — Agent Guide

This repository (`larskarbo/karbolabs-sdk`) is the open developer & AI-agent SDK for [Karbo Labs](https://karbolabs.com) hardware — starting with **Socket Guardian** (smart 12-slot metric socket rack: 4, 4.5, 5, 5.5, 6, 7, 8, 9, 10, 11, 12, 13 mm).

Everything here is intentionally tiny and readable so you can either run `karbolabs-cli` directly or read [karbolabs_cli.py](karbolabs_cli.py) + [PROTOCOL.md](PROTOCOL.md) and build your own integration in minutes.

## Quick install / run

Single dependency (`bleak`), Python 3.10+, works on **macOS, Windows, and Linux**:

```sh
# Zero-install (recommended if `uv` is available)
uvx --from git+https://github.com/larskarbo/karbolabs-sdk karbolabs-cli scan --probe --json

# Or install the `karbolabs-cli` command globally
uv tool install git+https://github.com/larskarbo/karbolabs-sdk
# (without uv: pip install git+https://github.com/larskarbo/karbolabs-sdk)
```

Always pass `--json` when parsing output programmatically (works before or after any subcommand).

## Good to know up front

- **Transport:** Socket Guardian currently speaks **BLE** (up to 3 simultaneous connections, so this CLI works side-by-side with the iOS/Android app without disconnecting it).
- **Wi-Fi / cloud webhooks:** Stock firmware (`fw 1.5.x`) does **not** have on-device Wi-Fi configuration yet (direct on-device Wi-Fi webhooks are planned for a future firmware update). To push real-time socket events to an HTTP server *today* (e.g. from a shop PC, Mac, or Raspberry Pi), run `karbolabs-cli watch --all --webhook https://...` — it auto-reconnects if a rack loses power.
- **BLE names:** Every rack advertises the generic BLE name `"Socket Guardian"` (never the user's custom name). Always start with `scan --probe --json` to read each unit's real `serial`, custom `name`, firmware version, and socket status.
- **Safe partial updates:** `settings set` only patches the fields you pass and never overwrites unrelated settings.

## Playbook: setting up multiple racks (e.g. 2–3 units)

1. **Discover and inspect every nearby rack in one command:**
   ```sh
   karbolabs-cli scan --probe --json
   ```
   Returns each unit's `address`, `serial` (e.g. `SG-0ABF3E`), `custom_name`, `fw`, `present_count`, `total`, and `missing`.

2. **Physically identify which rack is which:**
   ```sh
   karbolabs-cli play identify -d SG-0ABF3E
   ```
   Flashes the LEDs and plays a soft 3-note chime on that specific rack so the user can tell you which unit is which.

3. **Name each rack individually:**
   ```sh
   karbolabs-cli settings set -d SG-0ABF3E --set-name "Bay 1" --json
   karbolabs-cli settings set -d SG-0C12FA --set-name "Bay 2" --json
   ```
   Once named, you can target any rack by custom name (`-d "Bay 1"`), serial (`-d SG-0ABF3E`), or BLE address prefix (`-d 19DE34B6`).

4. **Configure LEDs, sounds, celebrations, and missing-socket pulse** (on one rack with `-d`, or all nearby racks at once with `--all`):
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

5. **Stream live socket events or bridge all racks to an HTTP webhook:**
   ```sh
   # NDJSON stream to stdout (all nearby racks)
   karbolabs-cli watch --all --json

   # Auto-reconnecting HTTP POST bridge for all nearby racks
   karbolabs-cli watch --all \
     --webhook https://your-server.example.com/events \
     --header "Authorization: Bearer YOUR_TOKEN"
   ```

## Exact webhook payload (`watch --webhook`)

Every socket removal or return POSTs JSON:

```json
{
  "timestamp": "2026-12-04T17:45:02Z",
  "event": "sockets",
  "serial": "SG-0ABF3E",
  "name": "Bay 1",
  "address": "19DE34B6-...",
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

- **Python:** `karbolabs_cli.py` is a clean single-file reference client — import `KarboLink` and `scan_devices` directly, or copy the ~80-line `KarboLink` class into your own service.
- **Any other language:** [PROTOCOL.md](PROTOCOL.md) specifies the complete GATT + newline-delimited JSON-RPC + OTA protocol.
- **Raw RPC escape hatch:** `karbolabs-cli call <method> '[json]'` calls any current or future protocol method directly.

## Troubleshooting

- **macOS:** The terminal / IDE running `karbolabs-cli` needs Bluetooth permission (*System Settings → Privacy & Security → Bluetooth*).
- **No devices found:** Check USB-C power on the rack, try `--scan-timeout 8`, and confirm fewer than 3 apps are already connected to that rack.
- **Calibration:** If a slot misreads after moving to a new surface, run `karbolabs-cli calibrate empty` (with all sockets out) or `karbolabs-cli calibrate full` (all sockets in), or 2-point with `calibrate pair full`/`empty`.
