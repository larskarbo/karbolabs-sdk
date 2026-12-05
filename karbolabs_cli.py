#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = ["bleak>=0.22"]
# ///
"""Karbo Labs BLE CLI & reference Python client (PROTOCOL.md v1).

Run directly with uv (zero install):
  uvx --from git+https://github.com/larskarbo/karbolabs-sdk karbolabs-cli scan --probe
  uv run karbolabs_cli.py status --json

Or import as an async Python library:
  from karbolabs_cli import KarboLink, scan_devices
"""

from __future__ import annotations

import argparse
import asyncio
import hashlib
import json
import sys
import time
import urllib.request
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

from bleak import BleakClient, BleakScanner
from bleak.backends.device import BLEDevice

__version__ = "0.4.1"

__all__ = [
    "SERVICE_UUID",
    "RX_UUID",
    "TX_UUID",
    "DATA_UUID",
    "PRODUCTS",
    "DEFAULT_SOCKETS",
    "ScannedDevice",
    "KarboLink",
    "scan_devices",
    "decode_sockets",
    "diff_masks",
    "encode_socket_mask",
]

SERVICE_UUID = "4b4c0001-6b61-7262-6f6c-616273000000"
RX_UUID = "4b4c0002-6b61-7262-6f6c-616273000000"
TX_UUID = "4b4c0003-6b61-7262-6f6c-616273000000"
DATA_UUID = "4b4c0004-6b61-7262-6f6c-616273000000"

# Advertised service UUID per product; the GATT service is always SERVICE_UUID.
PRODUCTS: dict[str, dict[str, Any]] = {
    "4b4c0001-6b61-7262-6f6c-616273000000": {
        "id": 1,
        "slug": "socket-guardian",
        "name": "Socket Guardian",
    },
    "4b4c0101-6b61-7262-6f6c-616273000000": {
        "id": 2,
        "slug": "bit-guardian",
        "name": "Bit Guardian",
    },
}

DEFAULT_SOCKETS = ["4", "4.5", "5", "5.5", "6", "7", "8", "9", "10", "11", "12", "13"]

IDLE_MODES = {"off": 0, "rainbow": 1, "backlight": 2, "mystery": 3}
PLACE_SOUNDS = {"none": 0, "chime": 1}
REMOVE_SOUNDS = {"none": 0, "tack": 1}
CELEBRATIONS = {
    "stop": -1,
    "random": 0,
    "wave": 1,
    "twinkle": 2,
    "fireworks": 3,
    "fanfare": 4,
    "glissando": 5,
    "piano": 5,
    "none": 6,
    "mission-passed": 7,
    "mission_passed": 7,
    "power-cell": 8,
    "power_cell": 8,
    "lightsaber": 9,
}
STARTUPS = {"none": 0, "sunrise": 1, "strum": 2, "harp": 3}
PULSE_STYLES = {"breathe": 0, "blink": 1, "heartbeat": 2, "solid": 3, "off": 4}
PULSE_CURVES = {"sine": 0, "breath": 1, "triangle": 2}


def _rev_map(mapping: dict[str, int], skip: set[str] | None = None) -> dict[int, str]:
    out: dict[int, str] = {}
    for k, v in mapping.items():
        if skip and k in skip:
            continue
        out.setdefault(v, k)
    return out


IDLE_NAMES = _rev_map(IDLE_MODES)
PLACE_SOUND_NAMES = _rev_map(PLACE_SOUNDS)
REMOVE_SOUND_NAMES = _rev_map(REMOVE_SOUNDS)
CELEBRATION_NAMES = _rev_map(CELEBRATIONS, skip={"piano", "mission_passed", "power_cell"})
STARTUP_NAMES = _rev_map(STARTUPS)
PULSE_STYLE_NAMES = _rev_map(PULSE_STYLES)
PULSE_CURVE_NAMES = _rev_map(PULSE_CURVES)


def parse_bool(raw: str) -> bool:
    s = raw.strip().lower()
    if s in ("1", "true", "yes", "on"):
        return True
    if s in ("0", "false", "no", "off"):
        return False
    raise ValueError(f"invalid boolean {raw!r}; expected on/off or true/false")


def parse_enum(raw: str, table: dict[str, int], label: str) -> int:
    s = raw.strip().lower()
    if s in table:
        return table[s]
    try:
        return int(s)
    except ValueError as exc:
        opts = ", ".join(table.keys())
        raise ValueError(f"invalid {label} {raw!r}; expected {opts}, or int") from exc


def parse_color(raw: str) -> int:
    s = raw.strip().lower()
    try:
        if s.startswith("#"):
            n = int(s[1:], 16)
        elif s.startswith("0x"):
            n = int(s[2:], 16)
        elif len(s) == 6 and all(c in "0123456789abcdef" for c in s):
            n = int(s, 16)
        else:
            n = int(s)
    except ValueError as exc:
        raise ValueError(f"invalid color {raw!r}; expected #RRGGBB, 0xRRGGBB, or decimal int") from exc
    if not (0 <= n <= 0xFFFFFF):
        raise ValueError(f"color out of range 0x000000..0xFFFFFF: {raw!r}")
    return n


def format_color(val: int | None) -> str:
    if val is None:
        return "-"
    return f"#{val & 0xFFFFFF:06X}"


def iso_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def socket_labels_from_hello(hello: dict[str, Any]) -> list[str]:
    sockets = hello.get("sockets")
    if isinstance(sockets, list) and sockets:
        return [str(s) for s in sockets]
    return list(DEFAULT_SOCKETS)


def decode_sockets(mask: int, labels: list[str] | None = None) -> dict[str, Any]:
    labels = labels or list(DEFAULT_SOCKETS)
    slots = []
    present = []
    missing = []
    for idx, label in enumerate(labels):
        is_present = bool((mask >> idx) & 1)
        slots.append({"index": idx, "label": label, "present": is_present})
        (present if is_present else missing).append(label)
    return {
        "mask": mask,
        "present_count": len(present),
        "total": len(labels),
        "present": present,
        "missing": missing,
        "slots": slots,
    }


def diff_masks(prev_mask: int, new_mask: int, labels: list[str] | None = None) -> list[dict[str, Any]]:
    labels = labels or list(DEFAULT_SOCKETS)
    changes = []
    for idx, label in enumerate(labels):
        was = bool((prev_mask >> idx) & 1)
        now = bool((new_mask >> idx) & 1)
        if was != now:
            changes.append(
                {
                    "index": idx,
                    "socket": label,
                    "action": "returned" if now else "removed",
                    "present": now,
                }
            )
    return changes


def encode_socket_mask(spec: str, labels: list[str] | None = None) -> int:
    labels = labels or list(DEFAULT_SOCKETS)
    s = spec.strip().lower()
    if s == "all":
        return (1 << len(labels)) - 1
    if s in ("none", "0"):
        return 0
    if s.startswith("0x") or s.startswith("0b"):
        return int(s, 0)
    mask = 0
    by_label = {lbl.lower(): idx for idx, lbl in enumerate(labels)}
    for part in (p.strip() for p in s.split(",") if p.strip()):
        key = part.removesuffix("mm").strip()
        if key in by_label:
            mask |= 1 << by_label[key]
        else:
            raise ValueError(f"unknown socket {part!r}; available: {', '.join(labels)}")
    return mask


@dataclass
class ScannedDevice:
    address: str
    name: str
    product: str
    product_slug: str
    product_id: int
    rssi: int
    ble_device: BLEDevice

    def to_dict(self) -> dict[str, Any]:
        return {
            "address": self.address,
            "name": self.name,
            "product": self.product,
            "product_slug": self.product_slug,
            "product_id": self.product_id,
            "rssi": self.rssi,
        }


async def scan_devices(timeout: float = 4.0) -> list[ScannedDevice]:
    try:
        found = await asyncio.wait_for(
            BleakScanner.discover(
                timeout=timeout,
                service_uuids=list(PRODUCTS.keys()),
                return_adv=True,
            ),
            timeout=timeout + 8.0,
        )
    except asyncio.TimeoutError as exc:
        raise RuntimeError(
            "BLE adapter did not become ready — check that Bluetooth is turned on and that your "
            "terminal/app has Bluetooth permission (macOS: System Settings -> Privacy & Security -> Bluetooth)"
        ) from exc
    results: list[ScannedDevice] = []
    for dev, adv in found.values():
        prod = None
        for uuid in adv.service_uuids:
            if uuid.lower() in PRODUCTS:
                prod = PRODUCTS[uuid.lower()]
                break
        if not prod:
            continue
        results.append(
            ScannedDevice(
                address=dev.address,
                name=dev.name or adv.local_name or prod["name"],
                product=prod["name"],
                product_slug=prod["slug"],
                product_id=prod["id"],
                rssi=adv.rssi if adv.rssi is not None else -127,
                ble_device=dev,
            )
        )
    results.sort(key=lambda d: d.rssi, reverse=True)
    return results


class KarboLink:
    """Async BLE JSON-RPC + DATA client for a single Karbo Labs device."""

    def __init__(self, scanned: ScannedDevice) -> None:
        self.device = scanned
        self.client = BleakClient(scanned.ble_device, disconnected_callback=self._on_disconnect)
        self._buffer = bytearray()
        self._next_id = 1
        self._pending: dict[int, asyncio.Future[dict[str, Any]]] = {}
        self.events: asyncio.Queue[dict[str, Any]] = asyncio.Queue()
        self.disconnected = asyncio.Event()

    def _on_disconnect(self, _client: BleakClient) -> None:
        self.disconnected.set()
        for fut in list(self._pending.values()):
            if not fut.done():
                fut.set_exception(ConnectionError(f"disconnected from {self.device.address}"))
        self._pending.clear()

    def _on_notify(self, _sender: Any, data: bytearray) -> None:
        self._buffer.extend(data)
        while b"\n" in self._buffer:
            line, rest = self._buffer.split(b"\n", 1)
            self._buffer = bytearray(rest)
            if not line.strip():
                continue
            try:
                msg = json.loads(line.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                continue
            rid = msg.get("id")
            if rid is not None and rid in self._pending:
                fut = self._pending.pop(rid)
                if not fut.done():
                    fut.set_result(msg)
            else:
                self.events.put_nowait(msg)

    async def connect(self, timeout: float = 15.0) -> KarboLink:
        await asyncio.wait_for(self.client.connect(), timeout=timeout)
        await self.client.start_notify(TX_UUID, self._on_notify)
        return self

    async def close(self) -> None:
        if self.client.is_connected:
            try:
                await self.client.stop_notify(TX_UUID)
            except Exception:
                pass
            await self.client.disconnect()

    async def __aenter__(self) -> KarboLink:
        return await self.connect()

    async def __aexit__(self, *_exc: Any) -> None:
        await self.close()

    async def call(
        self,
        method: str,
        params: dict[str, Any] | None = None,
        timeout: float = 15.0,
    ) -> Any:
        if not self.client.is_connected:
            raise ConnectionError(f"not connected to {self.device.address}")
        rid = self._next_id
        self._next_id += 1
        payload: dict[str, Any] = {"id": rid, "m": method}
        if params is not None:
            payload["p"] = params
        raw = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        fut: asyncio.Future[dict[str, Any]] = asyncio.get_running_loop().create_future()
        self._pending[rid] = fut
        chunk_size = max(20, (getattr(self.client, "mtu_size", 23) or 23) - 3)
        try:
            for offset in range(0, len(raw), chunk_size):
                await self.client.write_gatt_char(RX_UUID, raw[offset : offset + chunk_size], response=True)
            reply = await asyncio.wait_for(fut, timeout=timeout)
        except Exception:
            self._pending.pop(rid, None)
            raise
        if "e" in reply:
            raise RuntimeError(f"{method}: {reply['e']}")
        return reply.get("r", {})


async def probe_device(dev: ScannedDevice) -> dict[str, Any]:
    """Connect briefly to fetch identity (hello) and live socket state."""
    info = dev.to_dict()
    try:
        async with KarboLink(dev) as link:
            hello = await link.call("hello")
            state = await link.call("state.get")
            labels = socket_labels_from_hello(hello)
            decoded = decode_sockets(int(state.get("present", 0)), labels)
            info.update(
                {
                    "serial": hello.get("serial"),
                    "custom_name": hello.get("name"),
                    "model": hello.get("model"),
                    "fw": hello.get("fw"),
                    "fwBuild": hello.get("fwBuild"),
                    "calibration": state.get("calibration"),
                    "present_count": decoded["present_count"],
                    "total": decoded["total"],
                    "missing": decoded["missing"],
                    "hello": hello,
                    "state": state,
                }
            )
    except Exception as exc:
        info["probe_error"] = str(exc)
    return info


async def resolve_targets(
    device_query: str | None,
    all_devices: bool,
    scan_timeout: float,
) -> list[ScannedDevice]:
    devices = await scan_devices(scan_timeout)
    if not devices:
        raise RuntimeError(
            "no Karbo Labs devices found nearby (check Bluetooth permission and ensure device is powered on)"
        )
    if all_devices:
        return devices
    if not device_query:
        return [devices[0]]

    q = device_query.strip().lower()
    direct = [
        d
        for d in devices
        if d.address.lower().startswith(q)
        or q in d.address.lower()
        or q in d.name.lower()
        or q in d.product.lower()
    ]
    if direct:
        return [direct[0]]

    # Advertised BLE name is always the model name (PROTOCOL.md), so probe
    # devices in parallel to match by custom name (e.g. "Bay 1") or serial (e.g. "SG-0ABF3E").
    probed = await asyncio.gather(*(probe_device(d) for d in devices))
    for d, p in zip(devices, probed):
        serial = str(p.get("serial") or "").lower()
        cname = str(p.get("custom_name") or "").lower()
        if (serial and (serial == q or q in serial)) or (cname and q in cname):
            return [d]

    found_desc = ", ".join(
        f"{p.get('custom_name') or d.name} ({p.get('serial') or d.address[:8]}, addr {d.address[:8]})"
        for d, p in zip(devices, probed)
    )
    raise RuntimeError(f"no device matched {device_query!r}; nearby: {found_desc}")


# ── Formatting helpers ────────────────────────────────────────────────────────

def out_json(obj: Any) -> None:
    print(json.dumps(obj, indent=2), flush=True)


def out_ndjson(obj: Any) -> None:
    print(json.dumps(obj, separators=(",", ":")), flush=True)


def format_rack(decoded: dict[str, Any], strength: list[int] | None = None) -> str:
    parts = []
    for s in decoded["slots"]:
        mark = "●" if s["present"] else "○"
        if strength and s["index"] < len(strength):
            parts.append(f"[{s['label']} {mark} {strength[s['index']]:3d}]")
        else:
            parts.append(f"[{s['label']} {mark}]")
    return " ".join(parts)


def format_settings_human(s: dict[str, Any]) -> str:
    idle_str = IDLE_NAMES.get(s.get("idle"), str(s.get("idle", "-")))
    celeb_str = CELEBRATION_NAMES.get(s.get("celebration"), str(s.get("celebration", "-")))
    startup_str = STARTUP_NAMES.get(s.get("startup"), str(s.get("startup", "-")))
    place_str = PLACE_SOUND_NAMES.get(s.get("placeSound"), str(s.get("placeSound", "-")))
    remove_str = REMOVE_SOUND_NAMES.get(s.get("removeSound"), str(s.get("removeSound", "-")))

    lines = [
        f"name:               {s.get('name', '-')}",
        f"lights:             {'on' if s.get('lights') else 'off'} (brightness {s.get('brightness', '-')}/255)",
        f"idle:               {idle_str} (color {format_color(s.get('idleColor'))}, brightness {s.get('idleBrightness', '-')}/255)",
        f"sound:              {'on' if s.get('sound') else 'off'} (legacy volume {s.get('volume', '-')}/255)",
        f"place sound:        {place_str} (volume {s.get('placeVolume', '-')}/255)",
        f"remove sound:       {remove_str} (volume {s.get('removeVolume', '-')}/255)",
        f"celebration:        {celeb_str} (volume {s.get('celebrationVolume', '-')}/255)",
        f"startup:            {startup_str} (volume {s.get('startupVolume', '-')}/255)",
    ]
    pulse = s.get("pulse")
    if isinstance(pulse, dict):
        p_style = PULSE_STYLE_NAMES.get(pulse.get("style"), str(pulse.get("style", "-")))
        p_curve = PULSE_CURVE_NAMES.get(pulse.get("curve"), str(pulse.get("curve", "-")))
        lines.append("pulse:")
        lines.append(
            f"  style/curve:      {p_style} / {p_curve} (period {pulse.get('periodMs', '-')} ms, duty {pulse.get('dutyPercent', '-')}%)"
        )
        lines.append(
            f"  color/white:      {format_color(pulse.get('color'))} / white {pulse.get('white', '-')}"
        )
        lines.append(
            f"  levels:           floor {pulse.get('floor', '-')} -> peak {pulse.get('peak', '-')} (gamma {'on' if pulse.get('gamma') else 'off'})"
        )
        lines.append(
            f"  timing:           delay {pulse.get('delayMs', '-')} ms, fade-in {pulse.get('fadeInMs', '-')} ms, spread {pulse.get('spreadMs', '-')} ms"
        )
        lines.append(f"  approach glow:    {'on' if pulse.get('approachGlow') else 'off'}")
    return "\n".join(lines)


def parse_headers(raw_headers: list[str]) -> dict[str, str]:
    headers: dict[str, str] = {}
    for item in raw_headers:
        if ":" not in item:
            raise ValueError(f"invalid --header {item!r}; expected 'Name: Value'")
        k, v = item.split(":", 1)
        headers[k.strip()] = v.strip()
    return headers


def _post_json_sync(url: str, payload: dict[str, Any], headers: dict[str, str]) -> int:
    data = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    req_headers = {
        "Content-Type": "application/json",
        "User-Agent": f"karbolabs-cli/{__version__}",
        **headers,
    }
    req = urllib.request.Request(url, data=data, headers=req_headers, method="POST")
    with urllib.request.urlopen(req, timeout=10) as resp:
        return int(resp.status)


async def post_webhook(url: str, payload: dict[str, Any], headers: dict[str, str]) -> None:
    try:
        status = await asyncio.to_thread(_post_json_sync, url, payload, headers)
        if status >= 400:
            print(f"[webhook] HTTP {status} from {url}", file=sys.stderr, flush=True)
    except Exception as exc:
        print(f"[webhook] failed posting to {url}: {exc}", file=sys.stderr, flush=True)


# ── Settings patch builder ────────────────────────────────────────────────────

def build_settings_patch(args: argparse.Namespace) -> dict[str, Any]:
    patch: dict[str, Any] = {}
    if args.raw:
        raw_obj = json.loads(args.raw)
        if not isinstance(raw_obj, dict):
            raise ValueError("--raw must be a JSON object")
        patch.update(raw_obj)

    if args.set_name is not None:
        patch["name"] = args.set_name
    if args.lights is not None:
        patch["lights"] = parse_bool(args.lights)
    if args.brightness is not None:
        patch["brightness"] = args.brightness
    if args.idle is not None:
        patch["idle"] = parse_enum(args.idle, IDLE_MODES, "idle mode")
    if args.idle_color is not None:
        patch["idleColor"] = parse_color(args.idle_color)
    if args.idle_brightness is not None:
        patch["idleBrightness"] = args.idle_brightness
    if args.sound is not None:
        patch["sound"] = parse_bool(args.sound)
    if args.volume is not None:
        patch["volume"] = args.volume
    if args.place_sound is not None:
        patch["placeSound"] = parse_enum(args.place_sound, PLACE_SOUNDS, "place sound")
    if args.remove_sound is not None:
        patch["removeSound"] = parse_enum(args.remove_sound, REMOVE_SOUNDS, "remove sound")
    if args.place_volume is not None:
        patch["placeVolume"] = args.place_volume
    if args.remove_volume is not None:
        patch["removeVolume"] = args.remove_volume
    if args.celebration is not None:
        patch["celebration"] = parse_enum(args.celebration, CELEBRATIONS, "celebration")
    if args.celebration_volume is not None:
        patch["celebrationVolume"] = args.celebration_volume
    if args.startup is not None:
        patch["startup"] = parse_enum(args.startup, STARTUPS, "startup")
    if args.startup_volume is not None:
        patch["startupVolume"] = args.startup_volume

    pulse: dict[str, Any] = {}
    if isinstance(patch.get("pulse"), dict):
        pulse.update(patch["pulse"])

    if args.pulse_style is not None:
        pulse["style"] = parse_enum(args.pulse_style, PULSE_STYLES, "pulse style")
    if args.pulse_curve is not None:
        pulse["curve"] = parse_enum(args.pulse_curve, PULSE_CURVES, "pulse curve")
    if args.pulse_period is not None:
        pulse["periodMs"] = args.pulse_period
    if args.pulse_peak is not None:
        pulse["peak"] = args.pulse_peak
    if args.pulse_floor is not None:
        pulse["floor"] = args.pulse_floor
    if args.pulse_gamma is not None:
        pulse["gamma"] = 1 if parse_bool(args.pulse_gamma) else 0
    if args.pulse_color is not None:
        pulse["color"] = parse_color(args.pulse_color)
    if args.pulse_white is not None:
        pulse["white"] = args.pulse_white
    if args.pulse_duty is not None:
        pulse["dutyPercent"] = args.pulse_duty
    if args.pulse_delay is not None:
        pulse["delayMs"] = args.pulse_delay
    if args.pulse_fade is not None:
        pulse["fadeInMs"] = args.pulse_fade
    if args.pulse_spread is not None:
        pulse["spreadMs"] = args.pulse_spread
    if args.pulse_approach_glow is not None:
        pulse["approachGlow"] = 1 if parse_bool(args.pulse_approach_glow) else 0

    if pulse:
        patch["pulse"] = pulse
    if not patch:
        raise ValueError("no settings specified; pass flags like --brightness 180 or --raw '{...}'")
    return patch


# ── Commands ──────────────────────────────────────────────────────────────────

async def cmd_scan(args: argparse.Namespace) -> None:
    devices = await scan_devices(args.scan_timeout)
    if args.probe and devices:
        probed = await asyncio.gather(*(probe_device(d) for d in devices))
        if args.json:
            out_json(probed)
            return
        for p in probed:
            short_id = p["address"][:8]
            if "probe_error" in p:
                print(f"{p['rssi']:4d} dBm  {short_id}  {p['name']:<20}  [probe error: {p['probe_error']}]")
            else:
                cname = p.get("custom_name") or p["name"]
                serial = p.get("serial") or "-"
                fw = p.get("fw") or "-"
                sockets = f"{p['present_count']}/{p['total']} home"
                missing = f"  missing: {', '.join(s + 'mm' for s in p['missing'])}" if p["missing"] else ""
                print(f"{p['rssi']:4d} dBm  {short_id}  {serial:<10}  {cname:<20}  fw {fw:<8}  {sockets}{missing}")
        return

    if args.json:
        out_json([d.to_dict() for d in devices])
    elif not devices:
        print("No Karbo Labs devices found nearby.")
    else:
        for d in devices:
            print(f"{d.rssi:4d} dBm  {d.address[:8]}  {d.name:<22}  {d.product}")


GREET_SWEEP_MS = 480


async def cmd_greet(args: argparse.Namespace) -> None:
    """Discover all nearby racks, read their identity/state, and sweep a
    synchronized aurora light + rising pentatonic arpeggio wave across them."""
    targets = await resolve_targets(args.device, all_devices=(args.device is None), scan_timeout=args.scan_timeout)

    links: list[KarboLink] = []
    entries: list[dict[str, Any]] = []
    try:
        async def open_and_read(dev: ScannedDevice) -> tuple[KarboLink, dict[str, Any]]:
            link = KarboLink(dev)
            await link.connect()
            hello = await link.call("hello")
            state = await link.call("state.get")
            labels = socket_labels_from_hello(hello)
            decoded = decode_sockets(int(state.get("present", 0)), labels)
            return link, {
                "address": dev.address,
                "rssi": dev.rssi,
                "serial": hello.get("serial"),
                "name": hello.get("name") or dev.name,
                "model": hello.get("model") or dev.product,
                "fw": hello.get("fw"),
                "fwBuild": hello.get("fwBuild"),
                "caps": hello.get("caps") or [],
                "calibration": state.get("calibration"),
                "present_count": decoded["present_count"],
                "total": decoded["total"],
                "missing": decoded["missing"],
                "mask": decoded["mask"],
            }

        results = await asyncio.gather(*(open_and_read(t) for t in targets), return_exceptions=True)
        opened: list[tuple[KarboLink, dict[str, Any]]] = []
        failed: list[dict[str, Any]] = []
        for dev, res in zip(targets, results):
            if isinstance(res, BaseException):
                failed.append({"address": dev.address, "name": dev.name, "error": str(res)})
            else:
                opened.append(res)
                links.append(res[0])
        if not opened:
            first_err = failed[0]["error"] if failed else "no devices responded"
            raise RuntimeError(f"failed connecting to nearby racks: {first_err}")
        # Deterministic wave order: named units alphabetically (e.g. Bay 1, Bay 2, Bay 3),
        # otherwise strongest RSSI first.
        def sort_key(pair: tuple[KarboLink, dict[str, Any]]) -> tuple[int, str, int]:
            info = pair[1]
            is_default = info["name"] == info["model"]
            return (1 if is_default else 0, info["name"].lower(), -info["rssi"])

        opened.sort(key=sort_key)
        links = [p[0] for p in opened]
        entries = [p[1] for p in opened]
        count = len(links)

        async def fire_one(idx: int, link: KarboLink, info: dict[str, Any]) -> None:
            delay_ms = idx * GREET_SWEEP_MS
            if "greet" in info["caps"]:
                await link.call(
                    "identify",
                    {"wave": True, "index": idx, "count": count, "delayMs": delay_ms},
                )
            else:
                if delay_ms:
                    await asyncio.sleep(delay_ms / 1000.0)
                await link.call("identify")

        # Fire all racks concurrently so delayMs keeps millisecond sync across units.
        await asyncio.gather(*(fire_one(i, l, e) for i, (l, e) in enumerate(zip(links, entries))))

        for idx, info in enumerate(entries, start=1):
            info["order"] = idx

        if args.json:
            payload: dict[str, Any] = {"count": count, "wave": True, "devices": entries}
            if failed:
                payload["failed"] = failed
            out_json(payload)
        else:
            plural = "rack" if count == 1 else "racks"
            print(f"Greeted {count} {plural} in wave order:")
            for info in entries:
                missing = f"  missing: {', '.join(s + 'mm' for s in info['missing'])}" if info["missing"] else ""
                print(
                    f"  {info['order']}/{count}  {info['name']:<20}  {info['serial'] or '-':<10}  "
                    f"fw {info['fw'] or '-':<8}  {info['present_count']}/{info['total']} home{missing}"
                )
            for err in failed:
                print(f"  skipped {err['address'][:8]} ({err['name']}): {err['error']}", file=sys.stderr)
    finally:
        await asyncio.gather(*(l.close() for l in links), return_exceptions=True)


async def cmd_info(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    async def fetch(dev: ScannedDevice) -> dict[str, Any]:
        async with KarboLink(dev) as link:
            hello = await link.call("hello")
            state = await link.call("state.get")
            labels = socket_labels_from_hello(hello)
            decoded = decode_sockets(int(state.get("present", 0)), labels)
            return {"device": dev.to_dict(), "hello": hello, "state": state, "sockets": decoded}

    results = await asyncio.gather(*(fetch(t) for t in targets))
    if args.json:
        out_json(results if args.all else results[0])
        return

    for idx, item in enumerate(results):
        if idx:
            print()
        hello = item["hello"]
        state = item["state"]
        decoded = item["sockets"]
        dev = item["device"]
        caps = ", ".join(hello.get("caps", []))
        print(f"{hello.get('name', dev['name'])}  ({hello.get('model', dev['product'])})")
        print(f"  serial:       {hello.get('serial', '-')}")
        print(f"  firmware:     {hello.get('fw', '-')} (build {hello.get('fwBuild', '-')}, proto v{hello.get('proto', '-')})")
        print(f"  address:      {dev['address']} ({dev['rssi']} dBm)")
        print(f"  caps:         {caps}")
        print(f"  calibration:  {state.get('calibration', '-')}")
        print(f"  sockets:      {decoded['present_count']}/{decoded['total']} home")
        print(f"  rack:         {format_rack(decoded)}")
        if decoded["missing"]:
            print(f"  missing:      {', '.join(s + 'mm' for s in decoded['missing'])}")


async def cmd_status(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    async def fetch(dev: ScannedDevice) -> dict[str, Any]:
        async with KarboLink(dev) as link:
            hello = await link.call("hello")
            state = await link.call("state.get")
            labels = socket_labels_from_hello(hello)
            decoded = decode_sockets(int(state.get("present", 0)), labels)
            entry = {
                "serial": hello.get("serial"),
                "name": hello.get("name"),
                "address": dev.address,
                "calibration": state.get("calibration"),
                **decoded,
            }
            if args.strength and isinstance(state.get("strength"), list):
                entry["strength"] = state["strength"]
            return entry

    results = await asyncio.gather(*(fetch(t) for t in targets))
    if args.json:
        out_json(results if args.all else results[0])
        return

    for idx, item in enumerate(results):
        if idx:
            print()
        title = f"{item['name']} ({item['serial']})"
        print(f"{title} — {item['present_count']}/{item['total']} sockets home (cal: {item['calibration']})")
        print(format_rack(item, item.get("strength")))
        if item["missing"]:
            print(f"Missing: {', '.join(s + 'mm' for s in item['missing'])}")


async def _watch_one(
    target: ScannedDevice,
    args: argparse.Namespace,
    webhook_headers: dict[str, str],
    deadline: float | None,
) -> None:
    last_mask: int | None = None
    known_serial: str | None = None
    current_dev = target

    while True:
        if deadline is not None and time.monotonic() >= deadline:
            return
        try:
            async with KarboLink(current_dev) as link:
                hello = await link.call("hello")
                state = await link.call("state.get")
                labels = socket_labels_from_hello(hello)
                serial = hello.get("serial") or current_dev.address[:8]
                known_serial = serial
                name = hello.get("name") or current_dev.name
                mask = int(state.get("present", 0))
                decoded = decode_sockets(mask, labels)

                if last_mask is None:
                    last_mask = mask
                    if args.json:
                        out_ndjson(
                            {
                                "timestamp": iso_now(),
                                "event": "connected",
                                "serial": serial,
                                "name": name,
                                "address": current_dev.address,
                                "present_count": decoded["present_count"],
                                "total": decoded["total"],
                                "present": decoded["present"],
                                "missing": decoded["missing"],
                                "mask": mask,
                            }
                        )
                    else:
                        print(
                            f"[{iso_now()}] Connected: {name} ({serial}) — {decoded['present_count']}/{decoded['total']} home",
                            flush=True,
                        )
                        print(f"  {format_rack(decoded)}", flush=True)
                elif mask != last_mask:
                    # Emit any change that occurred while disconnected.
                    changes = diff_masks(last_mask, mask, labels)
                    last_mask = mask
                    payload = {
                        "timestamp": iso_now(),
                        "event": "sockets",
                        "serial": serial,
                        "name": name,
                        "address": current_dev.address,
                        "changes": changes,
                        "present_count": decoded["present_count"],
                        "total": decoded["total"],
                        "present": decoded["present"],
                        "missing": decoded["missing"],
                        "mask": mask,
                    }
                    _emit_socket_event(payload, args.json)
                    if args.webhook:
                        asyncio.create_task(post_webhook(args.webhook, payload, webhook_headers))

                if args.live:
                    await link.call("live", {"on": True})

                while True:
                    timeout = None
                    if deadline is not None:
                        timeout = deadline - time.monotonic()
                        if timeout <= 0:
                            if args.live:
                                try:
                                    await link.call("live", {"on": False}, timeout=3.0)
                                except Exception:
                                    pass
                            return

                    ev_task = asyncio.create_task(link.events.get())
                    disc_task = asyncio.create_task(link.disconnected.wait())
                    done, pending = await asyncio.wait(
                        {ev_task, disc_task},
                        timeout=timeout,
                        return_when=asyncio.FIRST_COMPLETED,
                    )
                    for t in pending:
                        t.cancel()
                    if not done:
                        if args.live:
                            try:
                                await link.call("live", {"on": False}, timeout=3.0)
                            except Exception:
                                pass
                        return
                    if disc_task in done:
                        raise ConnectionError(f"lost BLE connection to {name} ({serial})")

                    ev = ev_task.result()
                    ev_type = ev.get("ev")
                    if ev_type == "sockets":
                        new_mask = int(ev.get("present", last_mask))
                        changes = diff_masks(last_mask, new_mask, labels)
                        last_mask = new_mask
                        decoded = decode_sockets(new_mask, labels)
                        payload = {
                            "timestamp": iso_now(),
                            "event": "sockets",
                            "serial": serial,
                            "name": name,
                            "address": current_dev.address,
                            "changes": changes,
                            "present_count": decoded["present_count"],
                            "total": decoded["total"],
                            "present": decoded["present"],
                            "missing": decoded["missing"],
                            "mask": new_mask,
                        }
                        _emit_socket_event(payload, args.json)
                        if args.webhook:
                            asyncio.create_task(post_webhook(args.webhook, payload, webhook_headers))
                    elif ev_type == "live" and args.live:
                        live_payload = {
                            "timestamp": iso_now(),
                            "event": "live",
                            "serial": serial,
                            "name": name,
                            "strength": ev.get("s", []),
                        }
                        if args.json:
                            out_ndjson(live_payload)
                        else:
                            print(f"[{iso_now()}] {name} live: {ev.get('s', [])}", flush=True)
                    elif ev_type == "settings":
                        if isinstance(ev.get("settings"), dict) and ev["settings"].get("name"):
                            name = str(ev["settings"]["name"])
                        if args.json:
                            out_ndjson(
                                {
                                    "timestamp": iso_now(),
                                    "event": "settings",
                                    "serial": serial,
                                    "name": name,
                                    "settings": ev.get("settings"),
                                }
                            )
        except asyncio.CancelledError:
            raise
        except Exception as exc:
            if deadline is not None and time.monotonic() >= deadline:
                return
            label = known_serial or current_dev.address[:8]
            print(f"[watch {label}] {exc}; reconnecting in 2s...", file=sys.stderr, flush=True)
            await asyncio.sleep(2.0)
            try:
                rescanned = await scan_devices(min(args.scan_timeout, 3.0))
                match = next((d for d in rescanned if d.address.lower() == current_dev.address.lower()), None)
                if match:
                    current_dev = match
            except Exception:
                pass


def _emit_socket_event(payload: dict[str, Any], as_json: bool) -> None:
    if as_json:
        out_ndjson(payload)
        return
    changes_str = ", ".join(
        f"{'↑ removed' if c['action'] == 'removed' else '↓ returned'} {c['socket']}mm"
        for c in payload["changes"]
    ) or "unchanged"
    missing_str = (
        f" (missing: {', '.join(s + 'mm' for s in payload['missing'])})"
        if payload["missing"]
        else " (all home)"
    )
    print(
        f"[{payload['timestamp']}] {payload['name']} ({payload['serial']}): "
        f"{changes_str} — {payload['present_count']}/{payload['total']}{missing_str}",
        flush=True,
    )


async def cmd_watch(args: argparse.Namespace) -> None:
    webhook_headers = parse_headers(args.header) if args.header else {}
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)
    deadline = (time.monotonic() + args.duration) if args.duration and args.duration > 0 else None
    tasks = [
        asyncio.create_task(_watch_one(dev, args, webhook_headers, deadline))
        for dev in targets
    ]
    try:
        await asyncio.gather(*tasks)
    except (KeyboardInterrupt, asyncio.CancelledError):
        for t in tasks:
            t.cancel()
        await asyncio.gather(*tasks, return_exceptions=True)


async def cmd_settings(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    if args.settings_cmd == "get":
        async def fetch(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                settings = await link.call("settings.get")
                return {"serial": hello.get("serial"), "address": dev.address, "settings": settings}

        results = await asyncio.gather(*(fetch(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["settings"])
        else:
            for idx, r in enumerate(results):
                if idx:
                    print()
                if args.all:
                    print(f"=== {r['settings'].get('name', '-')} ({r['serial']}) ===")
                print(format_settings_human(r["settings"]))
        return

    if args.settings_cmd == "set":
        patch = build_settings_patch(args)

        async def apply(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                updated = await link.call("settings.set", patch)
                return {"serial": hello.get("serial"), "address": dev.address, "settings": updated}

        results = await asyncio.gather(*(apply(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["settings"])
        else:
            for idx, r in enumerate(results):
                if idx:
                    print()
                if args.all:
                    print(f"=== {r['settings'].get('name', '-')} ({r['serial']}) ===")
                print(format_settings_human(r["settings"]))
        return

    if args.settings_cmd == "reset":
        async def do_reset(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                updated = await link.call("reset")
                return {"serial": hello.get("serial"), "address": dev.address, "settings": updated}

        results = await asyncio.gather(*(do_reset(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["settings"])
        else:
            for idx, r in enumerate(results):
                if idx:
                    print()
                print(f"Reset {r['settings'].get('name', '-')} ({r['serial']}) to factory defaults (calibration kept).")
                print(format_settings_human(r["settings"]))


async def cmd_play(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    async def trigger(dev: ScannedDevice) -> dict[str, Any]:
        async with KarboLink(dev) as link:
            hello = await link.call("hello")
            if args.play_cmd == "identify":
                res = await link.call("identify")
            elif args.play_cmd == "celebrate":
                kind = parse_enum(args.kind, CELEBRATIONS, "celebration")
                res = await link.call("celebrate", {"kind": kind})
            elif args.play_cmd == "startup":
                params = {"kind": parse_enum(args.kind, STARTUPS, "startup")} if args.kind else {}
                res = await link.call("startup.play", params)
            elif args.play_cmd == "sound":
                params: dict[str, Any] = {"slot": args.slot}
                if args.kind is not None:
                    params["kind"] = args.kind
                res = await link.call("sound.play", params)
            elif args.play_cmd == "pulse":
                labels = socket_labels_from_hello(hello)
                mask = encode_socket_mask(args.sockets, labels)
                res = await link.call(
                    "pulse.preview",
                    {"ms": args.ms, "mask": mask, "restart": bool(args.restart)},
                )
            else:
                raise ValueError(f"unknown play subcommand: {args.play_cmd}")
            return {"serial": hello.get("serial"), "name": hello.get("name"), "result": res}

    results = await asyncio.gather(*(trigger(t) for t in targets))
    if args.json:
        out_json(results if args.all else results[0])
    else:
        for r in results:
            print(f"Triggered {args.play_cmd} on {r['name']} ({r['serial']}).")


async def cmd_calibrate(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, False, args.scan_timeout)
    async with KarboLink(targets[0]) as link:
        if args.cal_cmd == "empty":
            res = await link.call("cal.empty")
            out_json(res) if args.json else print(f"Calibration: {res.get('calibration')}")
        elif args.cal_cmd == "full":
            res = await link.call("cal.full")
            out_json(res) if args.json else print(f"Calibration: {res.get('calibration')}")
        elif args.cal_cmd == "pair":
            res = await link.call("cal.pair", {"state": args.state})
            out_json(res) if args.json else print(f"Calibration: {res.get('calibration')}")
        elif args.cal_cmd == "wizard":
            step = await link.call("cal.wizard", {"action": "start"})
            try:
                while True:
                    phase = step.get("phase")
                    if phase == "done":
                        print("Guided calibration complete!")
                        break
                    s_num = step.get("step")
                    total = step.get("total")
                    sock = step.get("socket")
                    if phase == "empty":
                        prompt = f"[{s_num}/{total}] Remove ALL sockets, then press Enter (or 'q' to cancel): "
                    elif phase == "full":
                        prompt = f"[{s_num}/{total}] Insert ALL 12 sockets, then press Enter (or 'q' to cancel): "
                    else:
                        prompt = f"[{s_num}/{total}] Remove ONLY the {sock}mm socket (keep all others in), then press Enter (or 'q' to cancel): "
                    ans = await asyncio.to_thread(input, prompt)
                    if ans.strip().lower() in ("q", "quit", "cancel"):
                        await link.call("cal.wizard", {"action": "cancel"})
                        print("Calibration cancelled.")
                        break
                    step = await link.call("cal.wizard", {"action": "next"})
            except KeyboardInterrupt:
                try:
                    await link.call("cal.wizard", {"action": "cancel"})
                except Exception:
                    pass
                print("\nCalibration cancelled.")


async def cmd_ota(args: argparse.Namespace) -> None:
    image = Path(args.file).read_bytes()
    md5 = hashlib.md5(image).hexdigest()
    targets = await resolve_targets(args.device, False, args.scan_timeout)
    async with KarboLink(targets[0]) as link:
        info = await link.call("hello")
        if not args.json:
            print(
                f"{info.get('name')} ({info.get('serial')}): "
                f"fw {info.get('fw')} build {info.get('fwBuild')} -> {len(image)} bytes (md5 {md5[:8]}...)"
            )
        begin = await link.call("ota.begin", {"size": len(image), "md5": md5})
        chunk = int(begin["chunk"])
        acked = 0
        offset = 0
        window = 12288
        started = time.monotonic()

        while acked < len(image):
            while offset < len(image) and offset - acked < window:
                part = image[offset : offset + chunk]
                packet = offset.to_bytes(4, "little") + part
                await link.client.write_gatt_char(DATA_UUID, packet, response=False)
                offset += len(part)
            ev = await asyncio.wait_for(link.events.get(), timeout=15.0)
            if ev.get("ev") != "ota":
                continue
            if "error" in ev:
                raise RuntimeError(f"device OTA error: {ev['error']}")
            acked = int(ev["received"])
            if ev.get("gap"):
                offset = acked
            if not args.json:
                elapsed = max(0.001, time.monotonic() - started)
                rate = acked / elapsed / 1024.0
                pct = acked * 100 // len(image)
                print(f"\r{pct:3d}%  {acked}/{len(image)} bytes  {rate:5.1f} KiB/s", end="", flush=True)
        if not args.json:
            print()
        try:
            await link.call("ota.end", timeout=30.0)
        except ConnectionError:
            # A rejected image returns an RPC error while staying connected;
            # a sudden disconnect right after ota.end means the device rebooted into it.
            pass
        elapsed = round(time.monotonic() - started, 1)
        if args.json:
            out_json({"ok": True, "serial": info.get("serial"), "bytes": len(image), "md5": md5, "seconds": elapsed})
        else:
            print(f"OTA complete in {elapsed:.1f}s; device restarting.")


async def cmd_reboot(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    async def do_reboot(dev: ScannedDevice) -> dict[str, Any]:
        async with KarboLink(dev) as link:
            hello = await link.call("hello")
            await link.call("reboot")
            return {"serial": hello.get("serial"), "name": hello.get("name"), "rebooting": True}

    results = await asyncio.gather(*(do_reboot(t) for t in targets))
    if args.json:
        out_json(results if args.all else results[0])
    else:
        for r in results:
            print(f"Rebooting {r['name']} ({r['serial']}).")


def _format_wifi_human(name: str, serial: str, w: dict[str, Any]) -> str:
    state = w.get("state", "off")
    ssid = w.get("ssid") or ""
    ip = w.get("ip") or ""
    rssi = w.get("rssi", 0)
    mac = w.get("mac") or "-"
    err = w.get("lastError") or ""
    if state == "connected":
        return f"{name} ({serial}): connected to {ssid!r} — IP {ip} ({rssi} dBm, MAC {mac})"
    if state == "connecting":
        return f"{name} ({serial}): connecting to {ssid!r}... (MAC {mac})"
    if state == "failed":
        return f"{name} ({serial}): failed joining {ssid!r} ({err or 'unknown error'}, MAC {mac})"
    return f"{name} ({serial}): Wi-Fi off (not configured, MAC {mac})"


def _format_webhook_human(name: str, serial: str, wh: dict[str, Any]) -> str:
    url = wh.get("url") or "(not set)"
    state = "enabled" if wh.get("enabled") else "disabled"
    auth = f"configured ({wh.get('headerName', 'Authorization')})" if wh.get("hasAuth") else "none"
    hb = f"{wh['heartbeatSec']}s" if wh.get("heartbeatSec") else "off"
    lines = [
        f"{name} ({serial}) webhook [{state}]:",
        f"  url:         {url}",
        f"  auth:        {auth}",
        f"  tls verify:  {'off (insecure)' if wh.get('insecure') else 'on'}",
        f"  heartbeat:   {hb}",
        f"  deliveries:  {wh.get('sentCount', 0)} ok, {wh.get('failCount', 0)} failed (last HTTP {wh.get('lastStatus', 0)})",
    ]
    if wh.get("lastError"):
        lines.append(f"  last error:  {wh['lastError']}")
    return "\n".join(lines)


async def cmd_wifi(args: argparse.Namespace) -> None:
    if args.wifi_cmd == "scan":
        targets = await resolve_targets(args.device, False, args.scan_timeout)
        async with KarboLink(targets[0]) as link:
            hello = await link.call("hello")
            res = await link.call("wifi.scan", timeout=20.0)
            nets = res.get("networks", [])
            if args.json:
                out_json({"serial": hello.get("serial"), "name": hello.get("name"), "networks": nets})
            elif not nets:
                print("No 2.4 GHz Wi-Fi networks found.")
            else:
                print(f"2.4 GHz networks seen by {hello.get('name')} ({hello.get('serial')}):")
                for n in nets:
                    sec = "WPA" if n.get("secure") else "OPEN"
                    print(f"  {int(n.get('rssi', 0)):4d} dBm  ch {int(n.get('channel', 0)):2d}  {sec:<4}  {n.get('ssid', '')}")
        return

    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    if args.wifi_cmd in ("status", "get"):
        async def fetch(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                wifi = await link.call("wifi.get")
                return {"serial": hello.get("serial"), "name": hello.get("name"), "wifi": wifi}

        results = await asyncio.gather(*(fetch(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["wifi"])
        else:
            for r in results:
                print(_format_wifi_human(r["name"], r["serial"], r["wifi"]))
        return

    if args.wifi_cmd == "clear":
        async def do_clear(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                wifi = await link.call("wifi.clear")
                return {"serial": hello.get("serial"), "name": hello.get("name"), "wifi": wifi}

        results = await asyncio.gather(*(do_clear(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["wifi"])
        else:
            for r in results:
                print(_format_wifi_human(r["name"], r["serial"], r["wifi"]))
        return

    if args.wifi_cmd == "set":
        params: dict[str, Any] = {"ssid": args.ssid}
        if args.password is not None:
            params["password"] = args.password

        async def do_set(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                wifi = await link.call("wifi.set", params)
                if not args.no_wait:
                    deadline = time.monotonic() + float(args.wait_timeout)
                    while wifi.get("state") == "connecting" and time.monotonic() < deadline:
                        try:
                            ev = await asyncio.wait_for(
                                link.events.get(),
                                timeout=min(1.0, max(0.05, deadline - time.monotonic())),
                            )
                            if ev.get("ev") == "wifi":
                                wifi = await link.call("wifi.get")
                        except asyncio.TimeoutError:
                            wifi = await link.call("wifi.get")
                return {"serial": hello.get("serial"), "name": hello.get("name"), "wifi": wifi}

        results = await asyncio.gather(*(do_set(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["wifi"])
        else:
            for r in results:
                print(_format_wifi_human(r["name"], r["serial"], r["wifi"]))
        if not args.no_wait and any(r["wifi"].get("state") != "connected" for r in results):
            raise SystemExit(1)


async def cmd_webhook(args: argparse.Namespace) -> None:
    targets = await resolve_targets(args.device, args.all, args.scan_timeout)

    if args.webhook_cmd in ("status", "get"):
        async def fetch(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                wh = await link.call("webhook.get")
                return {"serial": hello.get("serial"), "name": hello.get("name"), "webhook": wh}

        results = await asyncio.gather(*(fetch(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["webhook"])
        else:
            for idx, r in enumerate(results):
                if idx:
                    print()
                print(_format_webhook_human(r["name"], r["serial"], r["webhook"]))
        return

    if args.webhook_cmd == "clear":
        async def do_clear(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                wh = await link.call(
                    "webhook.set",
                    {
                        "url": "",
                        "auth": "",
                        "headerName": "Authorization",
                        "enabled": False,
                        "insecure": False,
                        "heartbeatSec": 0,
                    },
                )
                return {"serial": hello.get("serial"), "name": hello.get("name"), "webhook": wh}

        results = await asyncio.gather(*(do_clear(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["webhook"])
        else:
            for idx, r in enumerate(results):
                if idx:
                    print()
                print(_format_webhook_human(r["name"], r["serial"], r["webhook"]))
        return

    if args.webhook_cmd == "set":
        patch: dict[str, Any] = {}
        if args.url is not None:
            patch["url"] = args.url
        if args.auth is not None:
            patch["auth"] = args.auth
        if args.header_name is not None:
            patch["headerName"] = args.header_name
        if args.enabled is not None:
            patch["enabled"] = parse_bool(args.enabled)
        if args.insecure is not None:
            patch["insecure"] = parse_bool(args.insecure)
        if args.heartbeat is not None:
            patch["heartbeatSec"] = args.heartbeat
        if not patch:
            raise ValueError("no webhook fields specified; pass --url, --auth, --enabled, --header-name, --insecure, or --heartbeat")

        async def do_set(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                wh = await link.call("webhook.set", patch)
                return {"serial": hello.get("serial"), "name": hello.get("name"), "webhook": wh}

        results = await asyncio.gather(*(do_set(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0]["webhook"])
        else:
            for idx, r in enumerate(results):
                if idx:
                    print()
                print(_format_webhook_human(r["name"], r["serial"], r["webhook"]))
        return

    if args.webhook_cmd == "test":
        async def do_test(dev: ScannedDevice) -> dict[str, Any]:
            async with KarboLink(dev) as link:
                hello = await link.call("hello")
                res = await link.call("webhook.test", timeout=20.0)
                return {"serial": hello.get("serial"), "name": hello.get("name"), **res}

        results = await asyncio.gather(*(do_test(t) for t in targets))
        if args.json:
            out_json(results if args.all else results[0])
        else:
            for r in results:
                if r.get("ok"):
                    print(f"{r['name']} ({r['serial']}): webhook OK — HTTP {r.get('status')} ({r.get('latencyMs')} ms)")
                else:
                    print(f"{r['name']} ({r['serial']}): webhook FAILED — {r.get('error')} (HTTP {r.get('status')}, {r.get('latencyMs')} ms)")
        if any(not r.get("ok") for r in results):
            raise SystemExit(1)


async def cmd_call(args: argparse.Namespace) -> None:
    params = json.loads(args.params) if args.params else None
    targets = await resolve_targets(args.device, False, args.scan_timeout)
    async with KarboLink(targets[0]) as link:
        result = await link.call(args.method, params)
        out_json(result)


async def cmd_test(args: argparse.Namespace) -> None:
    """Run non-destructive protocol self-test against a real unit."""
    targets = await resolve_targets(args.device, False, args.scan_timeout)
    ok = True
    checks: list[dict[str, Any]] = []

    async with KarboLink(targets[0]) as link:
        async def check(label: str, coro: Any, expect_error: bool = False) -> Any:
            nonlocal ok
            try:
                res = await coro
                if expect_error:
                    ok = False
                    checks.append({"label": label, "ok": False, "detail": f"expected error, got {res}"})
                    if not args.json:
                        print(f"FAIL {label}: expected error, got {res}")
                else:
                    checks.append({"label": label, "ok": True})
                    if not args.json:
                        print(f"ok   {label}")
                return res
            except RuntimeError as exc:
                if expect_error:
                    checks.append({"label": label, "ok": True, "detail": str(exc)})
                    if not args.json:
                        print(f"ok   {label} (rejected: {exc})")
                else:
                    ok = False
                    checks.append({"label": label, "ok": False, "detail": str(exc)})
                    if not args.json:
                        print(f"FAIL {label}: {exc}")
                return None

        t0 = time.monotonic()
        hello = await check("hello", link.call("hello"))
        if hello and not args.json:
            print(f"     {hello.get('model')} {hello.get('serial')} fw {hello.get('fw')} ({(time.monotonic()-t0)*1000:.0f} ms)")
        before = await check("settings.get", link.call("settings.get"))
        if before:
            await check("settings.set volume", link.call("settings.set", {"volume": before["volume"]}))
            await check("settings.set pulse.peak", link.call("settings.set", {"pulse": {"peak": before["pulse"]["peak"]}}))
        await check("reject volume 300", link.call("settings.set", {"volume": 300}), expect_error=True)
        await check("reject floor > peak", link.call("settings.set", {"pulse": {"floor": 255, "peak": 10}}), expect_error=True)
        await check("reject unknown method", link.call("nope"), expect_error=True)
        state = await check("state.get", link.call("state.get"))
        if state and not args.json:
            print(f"     present={int(state['present']):012b} calibration={state['calibration']}")
        await check("live on", link.call("live", {"on": True}))
        live_count = 0
        end = time.monotonic() + 1.5
        while time.monotonic() < end:
            try:
                ev = await asyncio.wait_for(link.events.get(), timeout=max(0.01, end - time.monotonic()))
                if ev.get("ev") == "live":
                    live_count += 1
            except asyncio.TimeoutError:
                break
        live_ok = live_count >= 5
        ok = ok and live_ok
        checks.append({"label": "live events", "ok": live_ok, "count": live_count})
        if not args.json:
            print(f"{'ok  ' if live_ok else 'FAIL'} live events: {live_count} in 1.5s")
        await check("live off", link.call("live", {"on": False}))
        if before:
            await check("multi-chunk set", link.call("settings.set", {"name": before["name"], "pulse": before["pulse"]}))
            after = await check("settings unchanged", link.call("settings.get"))
            if after != before:
                ok = False
                checks.append({"label": "settings equality", "ok": False})
                if not args.json:
                    print(f"FAIL settings changed: {before} -> {after}")
        await check("pulse.preview", link.call("pulse.preview", {"ms": 1500, "mask": 0b101010101010}))
        await check("identify", link.call("identify"))

    if args.json:
        out_json({"ok": ok, "checks": checks})
    else:
        print("ALL OK" if ok else "FAILURES")
    if not ok:
        raise SystemExit(1)


# ── CLI parser ────────────────────────────────────────────────────────────────

def build_parser() -> argparse.ArgumentParser:
    # Shared global options attached to every subparser with SUPPRESS so
    # flags like `--json`, `-d`, and `--all` work before OR after subcommands.
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument(
        "-d", "--device", "--name", dest="device", default=argparse.SUPPRESS,
        help="Target device by BLE address prefix, serial (e.g. SG-0ABF3E), or custom name (e.g. 'Bay 1')",
    )
    common.add_argument(
        "--all", dest="all", action="store_true", default=argparse.SUPPRESS,
        help="Run across all nearby Karbo Labs devices",
    )
    common.add_argument(
        "--json", dest="json", action="store_true", default=argparse.SUPPRESS,
        help="Machine-readable JSON output (NDJSON stream for watch)",
    )
    common.add_argument(
        "--scan-timeout", dest="scan_timeout", type=float, default=argparse.SUPPRESS,
        help="BLE scan timeout in seconds (default: 4.0)",
    )

    parser = argparse.ArgumentParser(
        prog="karbolabs-cli",
        description="Control Karbo Labs hardware over BLE — for humans, scripts, and AI agents.",
    )
    parser.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    parser.add_argument("-d", "--device", "--name", dest="device", default=None, help="Target device (address, serial, or name)")
    parser.add_argument("--all", dest="all", action="store_true", default=False, help="Run across all nearby devices")
    parser.add_argument("--json", dest="json", action="store_true", default=False, help="Machine-readable JSON output")
    parser.add_argument("--scan-timeout", dest="scan_timeout", type=float, default=4.0, help="BLE scan timeout in seconds")

    sub = parser.add_subparsers(dest="cmd", required=True)

    p_scan = sub.add_parser("scan", parents=[common], help="Discover nearby Karbo Labs BLE devices")
    p_scan.add_argument("--probe", action="store_true", help="Connect briefly to each unit to read serial, custom name, firmware, and socket status")
    p_scan.set_defaults(func=cmd_scan)

    p_greet = sub.add_parser(
        "greet",
        aliases=["hi"],
        parents=[common],
        help="Discover all nearby racks and sweep a synchronized light + arpeggio greeting across them",
    )
    p_greet.set_defaults(func=cmd_greet)

    p_info = sub.add_parser("info", parents=[common], help="Show device identity, firmware, and socket summary")
    p_info.set_defaults(func=cmd_info)

    p_status = sub.add_parser("status", parents=[common], help="Show which sockets are present or missing")
    p_status.add_argument("--strength", action="store_true", help="Include raw 0-255 sensor strength per slot")
    p_status.set_defaults(func=cmd_status)

    p_watch = sub.add_parser("watch", parents=[common], help="Stream live socket events (optionally forward to an HTTP webhook)")
    p_watch.add_argument("--live", action="store_true", help="Also stream ~10Hz raw sensor strengths")
    p_watch.add_argument("--duration", type=float, default=0.0, help="Stop after N seconds (0 = run until Ctrl+C)")
    p_watch.add_argument("--webhook", help="HTTP POST each socket event as JSON to this URL")
    p_watch.add_argument("--header", action="append", default=[], help="Extra webhook header ('Authorization: Bearer ...'), repeatable")
    p_watch.set_defaults(func=cmd_watch)

    p_settings = sub.add_parser("settings", parents=[common], help="Get, set, or reset device settings")
    s_sub = p_settings.add_subparsers(dest="settings_cmd", required=True)
    s_sub.add_parser("get", parents=[common], help="Read all current settings").set_defaults(func=cmd_settings)
    s_sub.add_parser("reset", parents=[common], help="Reset settings to factory defaults (keeps calibration)").set_defaults(func=cmd_settings)
    p_set = s_sub.add_parser("set", parents=[common], help="Partially update settings (safe alongside mobile app)")
    p_set.add_argument("--set-name", help="Device display name (1-24 bytes)")
    p_set.add_argument("--lights", help="Master LEDs on/off")
    p_set.add_argument("--brightness", type=int, help="LED brightness 0-255")
    p_set.add_argument("--idle", help="Idle light mode: off, rainbow, backlight, mystery")
    p_set.add_argument("--idle-color", help="Idle backlight RGB color (e.g. #FF8800)")
    p_set.add_argument("--idle-brightness", type=int, help="Idle brightness 0-255")
    p_set.add_argument("--sound", help="Master sound on/off")
    p_set.add_argument("--volume", type=int, help="Legacy volume 0-255")
    p_set.add_argument("--place-sound", help="Place sound: none, chime")
    p_set.add_argument("--remove-sound", help="Remove sound: none, tack")
    p_set.add_argument("--place-volume", type=int, help="Place sound volume 0-255")
    p_set.add_argument("--remove-volume", type=int, help="Remove sound volume 0-255")
    p_set.add_argument("--celebration", help="Celebration: random, wave, twinkle, fireworks, fanfare, glissando, none, mission-passed, power-cell, lightsaber")
    p_set.add_argument("--celebration-volume", type=int, help="Celebration volume 0-255")
    p_set.add_argument("--startup", help="Power-on greeting: none, sunrise, strum, harp")
    p_set.add_argument("--startup-volume", type=int, help="Startup volume 0-255")
    p_set.add_argument("--pulse-style", help="Missing pulse style: breathe, blink, heartbeat, solid, off")
    p_set.add_argument("--pulse-curve", help="Breathe curve: sine, breath, triangle")
    p_set.add_argument("--pulse-period", type=int, help="Pulse period in ms (200-20000)")
    p_set.add_argument("--pulse-peak", type=int, help="Pulse peak brightness 0-255")
    p_set.add_argument("--pulse-floor", type=int, help="Pulse floor brightness 0-peak")
    p_set.add_argument("--pulse-gamma", help="Perceptual gamma easing on/off")
    p_set.add_argument("--pulse-color", help="Pulse RGB color (e.g. #FF2200)")
    p_set.add_argument("--pulse-white", type=int, help="Pulse extra white channel 0-255")
    p_set.add_argument("--pulse-duty", type=int, help="Blink duty percent 1-99")
    p_set.add_argument("--pulse-delay", type=int, help="Delay before nag in ms (0-60000)")
    p_set.add_argument("--pulse-fade", type=int, help="Fade-in duration in ms (0-20000)")
    p_set.add_argument("--pulse-spread", type=int, help="Per-slot ripple lag in ms (0-5000)")
    p_set.add_argument("--pulse-approach-glow", help="Approach glow on/off")
    p_set.add_argument("--raw", help="Raw JSON settings patch merged with flags")
    p_set.set_defaults(func=cmd_settings)

    p_play = sub.add_parser("play", parents=[common], help="Trigger lights, sounds, and celebrations")
    pl_sub = p_play.add_subparsers(dest="play_cmd", required=True)
    pl_sub.add_parser("identify", parents=[common], help="Flash LEDs and play 3-note identify chime").set_defaults(func=cmd_play)
    p_cel = pl_sub.add_parser("celebrate", parents=[common], help="Play a celebration animation + sound")
    p_cel.add_argument("kind", nargs="?", default="random", help="random, wave, twinkle, fireworks, fanfare, glissando, mission-passed, power-cell, lightsaber, stop")
    p_cel.set_defaults(func=cmd_play)
    p_st = pl_sub.add_parser("startup", parents=[common], help="Play a power-on greeting")
    p_st.add_argument("kind", nargs="?", default=None, help="sunrise, strum, harp (omit for selected)")
    p_st.set_defaults(func=cmd_play)
    p_snd = pl_sub.add_parser("sound", parents=[common], help="Preview a place or remove sound")
    p_snd.add_argument("slot", choices=["place", "remove", "tack"])
    p_snd.add_argument("--kind", type=int, default=None, help="Optional sound variant index (0-1)")
    p_snd.set_defaults(func=cmd_play)
    p_pls = pl_sub.add_parser("pulse", parents=[common], help="Preview the missing-socket LED pulse")
    p_pls.add_argument("--sockets", default="all", help="Socket sizes (e.g. '10,12'), 'all', or bitmask (e.g. 0xFFF)")
    p_pls.add_argument("--ms", type=int, default=3000, help="Preview duration in ms (0 stops, max 60000)")
    p_pls.add_argument("--restart", action="store_true", help="Replay delay and fade-in from zero")
    p_pls.set_defaults(func=cmd_play)

    p_cal = sub.add_parser("calibrate", parents=[common], help="Run quick or guided sensor calibration")
    c_sub = p_cal.add_subparsers(dest="cal_cmd", required=True)
    c_sub.add_parser("empty", parents=[common], help="Quick calibrate with all sockets removed").set_defaults(func=cmd_calibrate)
    c_sub.add_parser("full", parents=[common], help="Quick calibrate with all 12 sockets seated").set_defaults(func=cmd_calibrate)
    p_pair = c_sub.add_parser("pair", parents=[common], help="Second step of 2-point calibration")
    p_pair.add_argument("state", choices=["empty", "full"])
    p_pair.set_defaults(func=cmd_calibrate)
    c_sub.add_parser("wizard", parents=[common], help="Interactive 14-step guided calibration").set_defaults(func=cmd_calibrate)

    p_ota = sub.add_parser("ota", parents=[common], help="Flash a firmware .bin image over BLE")
    p_ota.add_argument("file", help="Path to firmware.bin")
    p_ota.set_defaults(func=cmd_ota)

    p_wifi = sub.add_parser("wifi", parents=[common], help="Configure on-device Wi-Fi (scan, status, set, clear)")
    w_sub = p_wifi.add_subparsers(dest="wifi_cmd", required=True)
    w_sub.add_parser("scan", parents=[common], help="Scan nearby 2.4 GHz Wi-Fi networks using the device").set_defaults(func=cmd_wifi)
    w_sub.add_parser("status", aliases=["get"], parents=[common], help="Show Wi-Fi connection status and IP").set_defaults(func=cmd_wifi)
    p_wset = w_sub.add_parser("set", parents=[common], help="Save Wi-Fi credentials on the device and connect")
    p_wset.add_argument("--ssid", required=True, help="2.4 GHz Wi-Fi network name (1-32 bytes)")
    p_wset.add_argument("--password", default="", help="Wi-Fi password (omit or empty for open network)")
    p_wset.add_argument("--no-wait", action="store_true", help="Return immediately without waiting for IP")
    p_wset.add_argument("--wait-timeout", type=float, default=18.0, help="Seconds to wait for connection (default: 18)")
    p_wset.set_defaults(func=cmd_wifi)
    w_sub.add_parser("clear", parents=[common], help="Forget Wi-Fi credentials and power off Wi-Fi radio").set_defaults(func=cmd_wifi)

    p_wh = sub.add_parser("webhook", parents=[common], help="Configure on-device HTTP/HTTPS webhooks (status, set, clear, test)")
    wh_sub = p_wh.add_subparsers(dest="webhook_cmd", required=True)
    wh_sub.add_parser("status", aliases=["get"], parents=[common], help="Show on-device webhook config and delivery stats").set_defaults(func=cmd_webhook)
    p_whset = wh_sub.add_parser("set", parents=[common], help="Configure on-device HTTP/HTTPS webhook (partial patch)")
    p_whset.add_argument("--url", help="Destination http:// or https:// URL (max 256 bytes)")
    p_whset.add_argument("--auth", help="Auth header value (e.g. 'Bearer YOUR_TOKEN'; empty string clears)")
    p_whset.add_argument("--header-name", help="Auth header name (default: Authorization, e.g. X-API-Key)")
    p_whset.add_argument("--enabled", help="Enable/disable webhook (on/off)")
    p_whset.add_argument("--insecure", help="Skip TLS cert verification for self-signed HTTPS (on/off)")
    p_whset.add_argument("--heartbeat", type=int, help="Periodic heartbeat interval in seconds (0=off, or 30-86400)")
    p_whset.set_defaults(func=cmd_webhook)
    wh_sub.add_parser("clear", parents=[common], help="Clear and disable the on-device webhook").set_defaults(func=cmd_webhook)
    wh_sub.add_parser("test", parents=[common], help="Have the device POST a test event over Wi-Fi right now").set_defaults(func=cmd_webhook)

    p_reb = sub.add_parser("reboot", parents=[common], help="Restart the device")
    p_reb.set_defaults(func=cmd_reboot)

    p_call = sub.add_parser("call", parents=[common], help="Call any raw JSON-RPC method from PROTOCOL.md")
    p_call.add_argument("method", help="RPC method name (e.g. hello, state.get, settings.set)")
    p_call.add_argument("params", nargs="?", help="Optional JSON object of parameters")
    p_call.set_defaults(func=cmd_call)

    p_test = sub.add_parser("test", parents=[common], help="Run non-destructive protocol self-test against a real device")
    p_test.set_defaults(func=cmd_test)

    return parser


def main(argv: list[str] | None = None) -> None:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        asyncio.run(args.func(args))
    except KeyboardInterrupt:
        pass
    except Exception as exc:
        if getattr(args, "json", False):
            out_json({"error": str(exc)})
        else:
            print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)


if __name__ == "__main__":
    main()
