# Karbo Labs BLE protocol, version 1

Every Karbo Labs product speaks this protocol. The iOS app, the Android app,
the firmware and `tools/kl.py` all follow this file, so change it here first.

## Advertising

| Field | Value |
|---|---|
| Primary advertisement | flags, the product's 128-bit advertised UUID |
| Scan response | complete local name, e.g. `Socket Guardian` |

Advertised UUID per product (`products.json` has the same list):

| Product | Advertised UUID |
|---|---|
| Socket Guardian (1) | `4b4c0001-6b61-7262-6f6c-616273000000` |
| Bit Guardian (2) | `4b4c0101-6b61-7262-6f6c-616273000000` |

- The advertised UUID only says which product this is. Every product's GATT
  service is `4b4c0001-…`; for the Socket Guardian the two happen to be equal.
- The scan-response name is always the model name, never the user's name:
  the iPhone pairing sheet matches on advertised UUID + name, and a
  service-UUID-only match never listed the rack (iOS 26, 2026-11-19).
- No manufacturer data, so no Bluetooth SIG company ID is needed. Which unit
  it is (serial) and whether it has been set up come from `hello` after
  connecting.

## GATT

One service, `4b4c0001-6b61-7262-6f6c-616273000000`:

| Characteristic | UUID | Properties | Use |
|---|---|---|---|
| RX | `4b4c0002-…` | write, write without response | app → device messages |
| TX | `4b4c0003-…` | notify | device → app messages |
| DATA | `4b4c0004-…` | write without response | bulk bytes (firmware updates) |

`…` is the same tail as the service: `-6b61-7262-6f6c-616273000000`.

The device asks for a 247-byte ATT MTU. Apps must not assume it and should
read the negotiated value.

## Messages (RX/TX)

Messages are UTF-8 JSON objects, each terminated by `\n`. A message larger
than one write or notification is split into consecutive chunks of at most
MTU − 3 bytes. The receiver appends chunks and splits on `\n`, which never
appears inside a JSON message.

Request, from the app:

```json
{"id": 7, "m": "settings.set", "p": {"volume": 80}}
```

Response, from the device, with the same `id`. It has either `r` (result) or `e` (error text):

```json
{"id": 7, "r": {...}}
{"id": 7, "e": "volume must be 0-255"}
```

Event, from the device, sent unprompted:

```json
{"ev": "sockets", "present": 4095}
```

The device handles requests one at a time in order. A request may take a few
seconds (calibration captures); apps should time out after 15 s.

### Several phones (fw 1.4.0+)

Up to 3 apps can be connected at once; the device keeps advertising until
all three slots are taken, and turns a fourth away. Each connection has its
own request stream: replies go only to the phone that asked, `live` is per
phone, and `ota` events go to the phone running the update. Only one update
runs at a time; `ota.begin` from another phone gets
`"another phone is updating it"`. `sockets` events go to every phone. After
`settings.set` or `reset`, every *other* phone gets the full settings:

```json
{"ev": "settings", "settings": {"name": "Workshop", "lights": true, ...}}
```

Apps replace their settings with it unless they have edits of their own
waiting or in flight. Firmware before 1.4.0 accepts one app at a time and
stops advertising while it is connected.

## Common methods

| Method | Params | Result |
|---|---|---|
| `hello` | – | `{proto, product, productId, model, hw, fw, fwBuild, serial, name, caps[]}` plus product fields |
| `identify` | optional `{wave, index?, count?, delayMs?}` | `{}`. With no params: flashes for ~2 s and plays a soft three-note chime. With `wave: true` (fw 1.5.12+, `caps` includes `greet`): sweeps a synchronized aurora comet + ascending pentatonic arpeggio across `count` racks (480 ms per rack, starting after `delayMs`), finishing with a unified multi-rack Gmaj9 chord bloom |
| `settings.get` | – | the full settings object |
| `settings.set` | any subset of the settings object | the full settings object after the change |
| `reboot` | – | `{}`; the device restarts about 300 ms later |
| `reset` | – | settings back to factory defaults (calibration is kept); full settings object |
| `ota.begin` | `{size, md5}` | `{chunk}`: the largest DATA payload to send |
| `ota.end` | – | `{}`, then reboot into the new firmware. Error if the size or MD5 doesn't match |
| `ota.abort` | – | `{}` |

`settings.set` applies changes at once (lights and sound respond live while a
slider moves) and writes them to flash 1.5 s after the last change, so apps
send every slider tick without wearing out the flash.

`caps` lists optional features: `identify`, `greet`, `ota`, `sound`, `leds`, `wifi`, `webhook`.

### Wi-Fi & HTTP webhooks (fw 1.5.12+, `caps` includes `wifi`, `webhook`)

Configured over BLE, stored in NVS (kept across `reset` and firmware updates). When no Wi-Fi SSID is configured, the Wi-Fi radio stays completely off so idle power and RAM are unchanged.

| Method | Params | Result |
|---|---|---|
| `wifi.scan` | – | `{networks: [{ssid, rssi, channel, secure}]}`. Scans 2.4 GHz networks (deduplicated by SSID, strongest first, max 16); takes ~2–3 s |
| `wifi.get` | – | `{configured, ssid, hasPassword, connected, state, ip, rssi, mac, lastError}` |
| `wifi.set` | `{ssid, password?}` | Saves credentials and connects in the background; returns `wifi.get`. `ssid`: 1–32 bytes; `password`: 0–64 bytes (empty = open). Password is never echoed back |
| `wifi.clear` | – | Clears saved credentials, disconnects, powers off Wi-Fi; returns `wifi.get` |
| `webhook.get` | – | `{enabled, url, hasAuth, headerName, insecure, heartbeatSec, lastStatus, lastOkMs, lastError, sentCount, failCount}` |
| `webhook.set` | partial `{url?, enabled?, auth?, headerName?, insecure?, heartbeatSec?}` | Updates webhook config and returns `webhook.get`. Setting a non-empty `url` enables the webhook unless `enabled: false` is passed. `auth` is write-only (`""` clears it); `headerName` defaults to `"Authorization"`; `heartbeatSec` is `0` (off) or `30–86400` |
| `webhook.test` | – | Sends one `"test"` POST immediately over Wi-Fi and returns `{ok, status, error, latencyMs}` |

- `wifi.get.state` is `"off"`, `"connecting"`, `"connected"`, or `"failed"`.
- Event: `{"ev":"wifi","state":"connected","ssid":"...","ip":"192.168.1.42","rssi":-52,"lastError":""}` is broadcast on BLE whenever Wi-Fi state changes.
- When Wi-Fi connects and a webhook is enabled (`url` non-empty and `enabled: true`), the device POSTs JSON (`Content-Type: application/json`) asynchronously from a background task:
  - `"event": "online"` once after Wi-Fi connects (current rack snapshot)
  - `"event": "sockets"` whenever any socket is removed or returned (150 ms debounce coalesces simultaneous grabs; retries up to 3× on transient failure and resyncs on reconnect)
  - `"event": "heartbeat"` every `heartbeatSec` seconds (if enabled)
  - `"event": "test"` when triggered by `webhook.test`

Webhook POST body:

```json
{
  "event": "sockets",
  "serial": "SG-0ABF3E",
  "name": "Bay 1",
  "product": "socket-guardian",
  "fw": "1.5.12",
  "uptime": 142,
  "changes": [
    {"index": 8, "socket": "10", "action": "removed", "present": false}
  ],
  "present_count": 11,
  "total": 12,
  "present": ["4", "4.5", "5", "5.5", "6", "7", "8", "9", "11", "12", "13"],
  "missing": ["10"],
  "mask": 3839
}
```

### Firmware update

1. `ota.begin {size, md5}` (md5 is lowercase hex of the whole image). The
   result's `chunk` is the largest payload per DATA packet.
2. Write the image to DATA as `[offset u32 LE][bytes]` packets, in order, with
   write-without-response.
3. The device copies packets into a 16 KiB buffer and writes flash from its
   main loop. It sends `{"ev":"ota","received":N}` (N = bytes in flash) every
   4 KiB and at the end. Keep at most 12 KiB beyond the last `received`.
4. A packet whose offset skips ahead of what the device has, or that doesn't
   fit the buffer, is dropped and the device sends
   `{"ev":"ota","received":N,"gap":true}` once. Resend from N; packets the
   device already has are ignored.
5. When `received == size`, call `ota.end`. The device checks the MD5 and
   restarts into the new image.

Disconnecting before `ota.end` aborts the update; the old firmware keeps
running. Measured from a Mac (bleak, MTU 247): 1.55 MB in 77 s, about 20 KiB/s.

## Socket Guardian (product 1)

`hello` adds `sockets`: the socket labels in physical left-to-right order,
`["4","4.5","5","5.5","6","7","8","9","10","11","12","13"]`.

### Settings object

| Field | Type | Range / meaning |
|---|---|---|
| `name` | string | 1–24 bytes, not only spaces, shown in the app |
| `lights` | bool | LEDs on (missing pulse, celebrations); kept for backwards compatibility (brightness 0 dims to off) |
| `brightness` | int | 0–255, scales every LED effect (0 = off) |
| `idle` | int | fw 1.5.3+: when all 12 sockets are home: 0 off (default), 1 rainbow (slow moving), 2 backlight, 3 mystery (fw 1.5.6+: dark, with a 12 s rainbow fading in and out every 5 min); snaps out immediately when any socket is removed |
| `idleColor` | int | fw 1.5.3+: 0–0xFFFFFF RGB for `idle=2` backlight (`0xFFFFFF` drives the warm-white die) |
| `idleBrightness` | int | fw 1.5.5+: 0–255 idle light level as a share of full LED output (default 56), then scaled by `brightness`; 0 = dark |
| `sound` | bool | master sound flag; kept for backwards compatibility (per-category volumes 0 mute each category) |
| `volume` | int | 0–255 (255 = 1 W speaker limit); legacy mirror of `placeVolume` |
| `placeSound` | int | fw 1.5.0+: 0 none, 1 chime (default) |
| `removeSound` | int | fw 1.5.0+: 0 none, 1 tack (default) |
| `placeVolume` | int | fw 1.5.0+: 0–255, volume for place sounds (0 = silent); before fw 1.5.4 it also covers remove sounds |
| `removeVolume` | int | fw 1.5.4+: 0–255, volume for remove sounds (0 = silent). Legacy `volume` sets it too |
| `celebrationVolume` | int | fw 1.5.0+: 0–255, volume for celebrations (0 = silent) |
| `startupVolume` | int | fw 1.5.0+: 0–255, volume for power-on greetings (0 = silent) |
| `celebration` | int | 0 random (cycles all playable), 1 wave, 2 twinkle (trip before fw 1.5.6), 3 fireworks, 4 fanfare, 5 glissando (Piano), 6 none (fw 1.5.0+), 7 mission passed, 8 power cell, 9 lightsaber (fw 1.5.11+) |
| `startup` | int | power-on greeting: 0 none, 1 sunrise, 2 strum (default), 3 harp. Absent before fw 1.2.0 (1.2.x also had 2 droplets … 5 birdsong) |
| `pulse` | object | how a missing socket's LED nags, below |

`pulse` fields (all integers; same names and limits as `missing_pulse.h`):

| Field | Range | Meaning |
|---|---|---|
| `style` | 0–4 | 0 breathe, 1 blink, 2 heartbeat, 3 solid, 4 off |
| `curve` | 0–2 | breathe shape: 0 sine, 1 breath, 2 triangle |
| `periodMs` | 200–20000 | one full cycle |
| `peak` | 0–255 | brightness at the top |
| `floor` | 0–peak | brightness at the bottom |
| `gamma` | 0–1 | 1 = perceptual easing |
| `color` | 0–0xFFFFFF | RGB |
| `white` | 0–255 | extra white channel |
| `dutyPercent` | 1–99 | blink only |
| `delayMs` | 0–60000 | dark this long after a socket is lifted |
| `fadeInMs` | 0–20000 | then fade in over this long |
| `spreadMs` | 0–5000 | per-position phase lag (ripple) |
| `approachGlow` | 0–1 | warm glow while a socket is being returned |

`settings.set` with a `pulse` object replaces only the pulse fields it contains.

### Methods

| Method | Params | Result |
|---|---|---|
| `state.get` | – | `{present, strength[12], calibration}` |
| `live` | `{on}` | `{}`; while on, `{"ev":"live","s":[12 × 0–255]}` about 10×/s |
| `pulse.preview` | `{ms, mask, restart}` | `{}`. For `ms` (≤ 60000; 0 stops), the positions in `mask` pulse as if missing. `restart` replays every spot's delay and fade-in |
| `celebrate` | `{kind}` | `{}`. 1–5 or 7–9 (fw 1.5.11+) plays that celebration (audio at `celebrationVolume`), 0 a random one, -1 stops |
| `startup.play` | `{kind}` | `{}`. Plays power-on greeting 1–3 (default: the selected one), about 2 s; audio at `startupVolume`, lights follow `lights` |
| `sound.play` | `{slot, kind?}` | `{}`. `slot`: `place`, `remove` or `tack`; optional `kind` (fw 1.5.0+, 0–1) previews that place/remove sound at `placeVolume` / `removeVolume` (fw 1.5.4+) |
| `cal.empty` | – | `{calibration}`. Quick calibration: all sockets out (also saves the empty capture in RAM for an optional `cal.pair`). About 1 s |
| `cal.full` | – | `{calibration}`. Quick calibration (fw 1.5.9+): all 12 sockets in (also saves the full capture in RAM for an optional `cal.pair`). About 1 s |
| `cal.pair` | `{state}` | `{calibration}` (fw 1.5.9+). Second step of 2-point calibration: `state` is `"full"` (after `cal.empty`) or `"empty"` (after `cal.full`); validates all 12 slots and saves exact 2-point shifts. About 1 s |
| `cal.wizard` | `{action}` | `{phase, step, total, socket}`. `action`: `start`, `next` (capture this step), `cancel` |

- `present`: a 12-bit mask in physical order (bit 0 = 4 mm).
- `strength`: 0–255 per position; ≥ 95 counts as present, ≤ 40 as missing (fw 1.5.12+; earlier: ≥ 192 / ≤ 64).
- `calibration`: `guided`, `defaults` or `none`.
- Wizard phases: `empty` (remove every socket), `full` (insert every
  socket), `missing` (all present except `socket`), `done`. `step` runs 1–14.

Events: `{"ev":"sockets","present":mask}` whenever a socket is placed or
removed, sent to every connected app whether or not `live` is on.
