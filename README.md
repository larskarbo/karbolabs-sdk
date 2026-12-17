# karbolabs-sdk

![Socket Guardian CAD render](assets/socket-guardian.png)

Open developer & AI-agent SDK for [Karbo Labs](https://karbolabs.com) hardware (starting with **Socket Guardian**).

Includes:
- **[karbolabs_cli.py](karbolabs_cli.py)** — clean single-file Python BLE CLI & async library (`bleak` only, works on macOS, Windows, and Linux)
- **[firmware/socket-guardian/socket-organizer/](firmware/socket-guardian/socket-organizer/)**: open-source Socket Guardian ESP32-C3 firmware (Arduino CLI + BLE OTA ready)
- **[PROTOCOL.md](PROTOCOL.md)** — open Karbo Labs BLE Protocol v1 spec (GATT + JSON-RPC + Wi-Fi/Webhooks + OTA)
- **[AGENTS.md](AGENTS.md)** & **[SKILL.md](SKILL.md)** — drop-in instructions for AI agents (Claude Code, Codex, Cursor, Antigravity)

> **Using an AI agent?** Point it at this repo and say *"use `karbolabs-cli` to find my Socket Guardians, connect them to Wi-Fi, configure sounds/lights, and hook up our webhook."* It will read `AGENTS.md` / `SKILL.md` and walk right through it.

## Quick start

Requires Python 3.10+ (only dependency: `bleak`).

```sh
# Zero-install with uv (discovers all nearby racks + plays a synchronized light & arpeggio greeting!)
uvx --from git+https://github.com/larskarbo/karbolabs-sdk karbolabs-cli greet

# Or install the `karbolabs-cli` command globally
uv tool install git+https://github.com/larskarbo/karbolabs-sdk

# Or with pip
pip install git+https://github.com/larskarbo/karbolabs-sdk
```

## Common usage

```sh
# Discover all nearby racks and sweep a synchronized light + rising arpeggio wave across them (1 -> 2 -> 3)
karbolabs-cli greet

# Silent discovery (--probe reads serial, custom name, fw, and socket status)
karbolabs-cli scan --probe

# Physically blink + chime a rack, then give it a name
karbolabs-cli play identify -d SG-0ABF3E
karbolabs-cli settings set -d SG-0ABF3E --set-name "Bay 1"

# Connect one or --all racks to 2.4 GHz Wi-Fi
karbolabs-cli wifi scan
karbolabs-cli wifi set --all --ssid "ShopWiFi" --password "SECRET"
karbolabs-cli wifi status --all

# Point racks directly at your HTTP/HTTPS webhook (no laptop needed afterward) and test live
karbolabs-cli webhook set --all \
  --url "https://tools.example.com/events" \
  --auth "Bearer YOUR_TOKEN" \
  --heartbeat 300
karbolabs-cli webhook test --all

# Configure lights, sounds, and missing-socket pulse (partial updates — safe alongside the mobile app)
karbolabs-cli settings set --all --brightness 200 --idle rainbow --celebration lightsaber
karbolabs-cli settings set -d "Bay 1" --pulse-style heartbeat --pulse-color "#FF2200" --pulse-delay 5000

# Trigger lights & sounds on demand
karbolabs-cli play celebrate mission-passed -d "Bay 1"
karbolabs-cli play pulse --sockets 10,12 --ms 3000 -d "Bay 1"

# Inspect socket status or stream live events over BLE
karbolabs-cli status --all --strength
karbolabs-cli watch --all

# Flash firmware over BLE
karbolabs-cli ota firmware.bin -d "Bay 1"

# Escape hatch: call any JSON-RPC method from PROTOCOL.md
karbolabs-cli call hello
karbolabs-cli call settings.set '{"volume": 80}'
```

## Machine-readable output & targeting multiple racks

Pass `--json` on any command (before or after the subcommand) for JSON output, or NDJSON streaming on `watch`:

```sh
karbolabs-cli scan --probe --json
karbolabs-cli wifi status --all --json
karbolabs-cli webhook status --all --json
karbolabs-cli status --all --json
```

Target devices with:
- `-d "Bay 1"` (custom name), `-d SG-0ABF3E` (serial), or `-d 19DE34B6` (BLE address prefix)
- `--all` to run across every nearby Karbo Labs unit concurrently
- Omit both to pick the nearest (strongest RSSI) device

### On-device webhook payload format

Every socket removal or return POSTs JSON directly from the rack over Wi-Fi:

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

## Using as a Python library

`karbolabs_cli.py` is also an importable async reference client:

```python
import asyncio
from karbolabs_cli import KarboLink, scan_devices, decode_sockets

async def main():
    devices = await scan_devices()
    async with KarboLink(devices[0]) as link:
        hello = await link.call("hello")
        state = await link.call("state.get")
        print(hello["name"], decode_sockets(state["present"], hello["sockets"])["missing"])

asyncio.run(main())
```

## Commands

| Command | What it does |
|---|---|
| `greet` (`hi`) | Discover all nearby racks and sweep a synchronized aurora light + rising arpeggio wave across them |
| `scan [--probe]` | Silently discover nearby Karbo Labs BLE devices (`--probe` reads serial, custom name, fw, and sockets) |
| `info` | Show identity, firmware version, capabilities, and socket summary (`--all` supported) |
| `status [--strength]` | Show present/missing sockets and optional 0–255 sensor strengths (`--all` supported) |
| `wifi scan \| status \| set \| clear` | Scan 2.4 GHz Wi-Fi and configure on-device Wi-Fi credentials (`--all` supported) |
| `webhook status \| set \| clear \| test` | Configure & test direct on-device HTTP/HTTPS webhooks (`--all` supported) |
| `settings get \| set \| reset` | Read, partially update, or factory-reset device settings (`--all` supported) |
| `play identify \| celebrate \| startup \| sound \| pulse` | Trigger LEDs, chimes, celebrations, or pulse previews (`--all` supported) |
| `watch [--all] [--live] [--webhook URL]` | Live BLE socket stream (and optional BLE→HTTP bridge) |
| `calibrate empty \| full \| pair \| wizard` | Run quick, 2-point, or 14-step guided sensor calibration |
| `ota <firmware.bin>` | Flash firmware over BLE |
| `reboot` | Restart the device (`--all` supported) |
| `call <method> [json]` | Raw JSON-RPC escape hatch for any protocol method |
| `test` | Run non-destructive protocol self-test against a real unit |

## Custom firmware (build & flash over BLE)

The full Socket Guardian ESP32-C3 firmware lives in `firmware/socket-guardian/socket-organizer/`. `sketch.yaml` pins the exact ESP32 core (`3.3.7`) and libraries, so you can customize sounds, LED animations, or behavior and flash straight over Bluetooth with zero cables:

```sh
# 1. Install arduino-cli (macOS: brew install arduino-cli) and compile
arduino-cli compile --output-dir build firmware/socket-guardian/socket-organizer

# 2. Flash your custom build over BLE (~80 seconds, no USB cable needed)
karbolabs-cli ota build/socket-organizer.ino.bin -d "Bay 1"
```

- **Custom sounds:** `place_pcm.h` is 24 kHz mono signed 16-bit LE PCM, `tack_pcm.h` is 48 kHz mono signed 16-bit LE PCM, and `custom_celebrations_pcm.h` holds 16 kHz mono 4-bit IMA-ADPCM clips (high-pass around 400 Hz for the tiny 1511 micro speaker).
- **Recovery:** If a custom build breaks BLE or boot-loops, plug in USB-C and flash over serial (`arduino-cli upload -p <port> firmware/socket-guardian/socket-organizer`) or flash a stock release `.bin` from [Releases](https://github.com/larskarbo/karbolabs-sdk/releases).

## License

MIT
