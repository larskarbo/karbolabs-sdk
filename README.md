# karbolabs-cli

Open CLI and Python library for controlling [Karbo Labs](https://karbolabs.com) hardware (like **Socket Guardian**) over Bluetooth Low Energy — built for humans, scripts, shop integrations, and AI agents.

Works on **macOS**, **Windows**, and **Linux** via [bleak](https://github.com/hbldh/bleak), speaking the open [Karbo Labs BLE Protocol v1](PROTOCOL.md).

## Install

```sh
# Recommended (uv)
uv tool install git+https://github.com/larskarbo/karbolabs-cli

# Or run directly without installing
uvx --from git+https://github.com/larskarbo/karbolabs-cli karbolabs-cli scan

# Or pipx / pip
pipx install git+https://github.com/larskarbo/karbolabs-cli
```

## Quick start

```sh
# Find nearby Karbo Labs devices
karbolabs-cli scan

# Full device info + live socket status
karbolabs-cli info
karbolabs-cli status
karbolabs-cli status --strength

# Stream live socket removal/return events
karbolabs-cli watch

# Forward socket events directly to your server (HTTP POST JSON)
karbolabs-cli watch \
  --webhook https://tools.example.com/events \
  --header "Authorization: Bearer YOUR_TOKEN"

# Configure lights, sounds, and missing-socket pulse (partial updates — never clobbers other settings)
karbolabs-cli settings get
karbolabs-cli settings set --brightness 180 --idle rainbow --celebration lightsaber
karbolabs-cli settings set --pulse-style heartbeat --pulse-color "#FF2200" --pulse-delay 5000

# Trigger lights & sounds on demand
karbolabs-cli play identify
karbolabs-cli play celebrate mission-passed
karbolabs-cli play pulse --sockets 10,12 --ms 3000

# Flash firmware over BLE
karbolabs-cli ota firmware.bin

# Escape hatch: call any JSON-RPC method from PROTOCOL.md
karbolabs-cli call hello
karbolabs-cli call settings.set '{"volume": 80}'
```

## Machine-readable output (scripts & AI agents)

Pass `--json` on any command (before or after the subcommand) for clean JSON output, or NDJSON streaming on `watch`:

```sh
karbolabs-cli status --json
karbolabs-cli settings get --json
karbolabs-cli watch --json
```

Target a specific unit when multiple devices are in range with `-d` / `--device` (matches device name, product name, or BLE address prefix):

```sh
karbolabs-cli status -d 19DE34B6
karbolabs-cli play identify --device "Workshop"
```

### Webhook payload format (`watch --webhook`)

Every socket removal or return POSTs a JSON event:

```json
{
  "timestamp": "2026-12-04T17:45:02Z",
  "event": "sockets",
  "serial": "SG-0ABF3E",
  "name": "Socket Guardian",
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

## Commands

| Command | What it does |
|---|---|
| `scan` | Discover nearby Karbo Labs BLE devices |
| `info` | Show identity, firmware version, capabilities, and socket summary |
| `status [--strength]` | Show present/missing sockets (and optional 0–255 sensor strengths) |
| `watch [--live] [--webhook URL]` | Stream live socket events (and optionally forward via HTTP POST) |
| `settings get \| set \| reset` | Read, partially update, or factory-reset device settings |
| `play identify \| celebrate \| startup \| sound \| pulse` | Trigger LEDs, chimes, celebrations, or pulse previews |
| `calibrate empty \| full \| pair \| wizard` | Run quick, 2-point, or 14-step guided sensor calibration |
| `ota <firmware.bin>` | Flash firmware over BLE |
| `reboot` | Restart the device |
| `call <method> [json]` | Raw JSON-RPC escape hatch for any protocol method |
| `test` | Run non-destructive protocol self-test against a real unit |

## For AI agents

See [SKILL.md](SKILL.md) for a concise agent skill file, and [PROTOCOL.md](PROTOCOL.md) for the complete BLE GATT + JSON-RPC specification.

## License

MIT
