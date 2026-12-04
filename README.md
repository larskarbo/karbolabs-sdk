# karbolabs-sdk

Open developer & AI-agent SDK for [Karbo Labs](https://karbolabs.com) hardware (like **Socket Guardian**).

Includes:
- **`karbolabs-cli`** (`cli/`) — single-binary Rust CLI speaking BLE directly on **macOS**, **Windows**, and **Linux** (zero Python / Node runtime needed)
- **[PROTOCOL.md](PROTOCOL.md)** — open Karbo Labs BLE Protocol v1 spec (GATT + JSON-RPC + OTA)
- **[SKILL.md](SKILL.md)** — ready-to-use agent skill for Claude Code, Codex, and Antigravity

## Install `karbolabs-cli`

```sh
cargo install --git https://github.com/larskarbo/karbolabs-sdk karbolabs-cli
```

Or build from source:

```sh
git clone https://github.com/larskarbo/karbolabs-sdk
cd karbolabs-sdk/cli
cargo build --release
# binary: target/release/karbolabs-cli
```

## Quick start

```sh
# Find nearby Karbo Labs devices
karbolabs-cli scan

# Device identity, firmware, and live socket status
karbolabs-cli info
karbolabs-cli status
karbolabs-cli status --strength

# Stream live socket removal/return events
karbolabs-cli watch

# Forward socket events directly to your server (HTTP POST JSON)
karbolabs-cli watch \
  --webhook https://tools.example.com/events \
  --header "Authorization: Bearer YOUR_TOKEN"

# Configure lights, sounds, and missing-socket pulse (partial updates — safe alongside the mobile app)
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

Pass `--json` on any command (before or after the subcommand) for JSON output, or NDJSON streaming on `watch`:

```sh
karbolabs-cli status --json
karbolabs-cli settings get --json
karbolabs-cli watch --json
```

Target a specific unit when multiple devices are in range with `-d` / `--device` (matches device name, product, or BLE address/ID prefix):

```sh
karbolabs-cli status -d 19DE34B6
karbolabs-cli play identify --device "Workshop"
```

### Webhook payload format (`watch --webhook`)

Every socket removal or return POSTs JSON:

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

## License

MIT
