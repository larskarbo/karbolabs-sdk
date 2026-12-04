---
name: karbolabs-cli
description: Control Karbo Labs hardware (Socket Guardian, Bit Guardian) over BLE — check missing sockets, stream events, forward webhooks, tune LEDs/sounds/pulse, calibrate, and flash firmware via karbolabs-cli.
---

# karbolabs-cli

Use `karbolabs-cli` to inspect, configure, monitor, and flash nearby Karbo Labs BLE devices. Always pass `--json` when parsing output programmatically.

## Install / run

```sh
uv tool install git+https://github.com/larskarbo/karbolabs-cli
# or without installing:
uvx --from git+https://github.com/larskarbo/karbolabs-cli karbolabs-cli <command>
```

## Common tasks

- **Discover devices:** `karbolabs-cli scan --json`
- **Check device & sockets:** `karbolabs-cli info --json` or `karbolabs-cli status --json`
- **Change settings (partial patch, safe with app):**
  ```sh
  karbolabs-cli settings set --brightness 200 --celebration lightsaber --json
  karbolabs-cli settings set --pulse-style breathe --pulse-color "#FF3300" --json
  ```
- **Trigger lights/sounds:**
  ```sh
  karbolabs-cli play identify
  karbolabs-cli play celebrate mission-passed
  karbolabs-cli play pulse --sockets 10 --ms 4000
  ```
- **Stream socket changes / bridge to HTTP webhook:**
  ```sh
  karbolabs-cli watch --json --duration 30
  karbolabs-cli watch --webhook https://example.com/hook --header "Authorization: Bearer TOKEN"
  ```
- **Raw protocol RPC (any method in PROTOCOL.md):**
  ```sh
  karbolabs-cli call state.get
  karbolabs-cli call settings.set '{"idle": 2, "idleColor": 16744448}'
  ```
- **OTA firmware update:** `karbolabs-cli ota firmware.bin`

## Targeting multiple devices

Pass `-d <name-or-address-prefix>` (e.g. `-d 19DE34B6` or `-d Workshop`) before or after the subcommand. Without `-d`, the nearest (strongest RSSI) device is selected.
