"""Command-line interface for Karbo Labs devices."""

from __future__ import annotations

import argparse
import asyncio
import datetime as dt
import json
import sys
import time
from pathlib import Path
from typing import Any

from . import __version__
from .ble import KarboError, connect_device, scan_devices
from .protocol import (
    CELEBRATION_NAMES,
    CELEBRATIONS,
    DEFAULT_SOCKETS,
    IDLE_MODE_NAMES,
    IDLE_MODES,
    PLACE_SOUND_NAMES,
    PLACE_SOUNDS,
    PULSE_CURVE_NAMES,
    PULSE_CURVES,
    PULSE_STYLE_NAMES,
    PULSE_STYLES,
    REMOVE_SOUND_NAMES,
    REMOVE_SOUNDS,
    STARTUP_NAMES,
    STARTUPS,
    decode_sockets,
    diff_masks,
    encode_socket_mask,
    format_color,
    parse_bool,
    parse_color,
    parse_enum,
)
from .webhook import parse_headers, post_json


def _out_json(data: Any) -> None:
    print(json.dumps(data, indent=2))


def _iso_now() -> str:
    return dt.datetime.now(dt.timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z")


def _format_rack(decoded: dict[str, Any], strength: list[int] | None = None) -> str:
    parts: list[str] = []
    for slot in decoded["slots"]:
        mark = "●" if slot["present"] else "○"
        label = slot["label"]
        if strength is not None and slot["index"] < len(strength):
            parts.append(f"[{label} {mark} {strength[slot['index']]:3d}]")
        else:
            parts.append(f"[{label} {mark}]")
    return " ".join(parts)


def _format_settings_human(s: dict[str, Any]) -> str:
    lines: list[str] = []
    idle_v = s.get("idle")
    idle_name = IDLE_MODE_NAMES.get(idle_v, str(idle_v)) if idle_v is not None else "-"
    idle_col = format_color(s["idleColor"]) if "idleColor" in s else "-"
    celeb_v = s.get("celebration")
    celeb_name = CELEBRATION_NAMES.get(celeb_v, str(celeb_v)) if celeb_v is not None else "-"
    startup_v = s.get("startup")
    startup_name = STARTUP_NAMES.get(startup_v, str(startup_v)) if startup_v is not None else "-"
    place_v = s.get("placeSound")
    place_name = PLACE_SOUND_NAMES.get(place_v, str(place_v)) if place_v is not None else "-"
    remove_v = s.get("removeSound")
    remove_name = REMOVE_SOUND_NAMES.get(remove_v, str(remove_v)) if remove_v is not None else "-"

    lines.append(f"name:               {s.get('name', '-')}")
    lines.append(f"lights:             {'on' if s.get('lights') else 'off'} (brightness {s.get('brightness', '-')}/255)")
    lines.append(f"idle:               {idle_name} (color {idle_col}, brightness {s.get('idleBrightness', '-')}/255)")
    lines.append(f"sound:              {'on' if s.get('sound') else 'off'}")
    lines.append(f"  place:            {place_name} (vol {s.get('placeVolume', s.get('volume', '-'))}/255)")
    lines.append(f"  remove:           {remove_name} (vol {s.get('removeVolume', s.get('volume', '-'))}/255)")
    lines.append(f"  celebration:      {celeb_name} (vol {s.get('celebrationVolume', '-')}/255)")
    lines.append(f"  startup:          {startup_name} (vol {s.get('startupVolume', '-')}/255)")

    pulse = s.get("pulse")
    if isinstance(pulse, dict):
        p_style = PULSE_STYLE_NAMES.get(pulse.get("style"), str(pulse.get("style")))
        p_curve = PULSE_CURVE_NAMES.get(pulse.get("curve"), str(pulse.get("curve")))
        p_col = format_color(pulse["color"]) if "color" in pulse else "-"
        lines.append(
            f"pulse:              {p_style} ({p_curve}), color {p_col}, white {pulse.get('white', '-')}, "
            f"period {pulse.get('periodMs', '-')}ms, peak {pulse.get('peak', '-')}, floor {pulse.get('floor', '-')}"
        )
        lines.append(
            f"  timing:           delay {pulse.get('delayMs', '-')}ms, fadeIn {pulse.get('fadeInMs', '-')}ms, "
            f"spread {pulse.get('spreadMs', '-')}ms, duty {pulse.get('dutyPercent', '-')}%, "
            f"gamma {pulse.get('gamma', '-')}, approachGlow {pulse.get('approachGlow', '-')}"
        )
    return "\n".join(lines)


def build_settings_patch(args: argparse.Namespace) -> dict[str, Any]:
    """Build a minimal partial `settings.set` payload from CLI flags + optional --raw JSON."""
    patch: dict[str, Any] = {}
    if getattr(args, "raw", None):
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
        val = parse_enum(args.celebration, CELEBRATIONS, "celebration")
        if val < 0:
            raise ValueError("celebration setting cannot be 'stop'; use 'none' to disable")
        patch["celebration"] = val
    if args.celebration_volume is not None:
        patch["celebrationVolume"] = args.celebration_volume
    if args.startup is not None:
        patch["startup"] = parse_enum(args.startup, STARTUPS, "startup greeting")
    if args.startup_volume is not None:
        patch["startupVolume"] = args.startup_volume

    pulse: dict[str, Any] = dict(patch.get("pulse", {})) if isinstance(patch.get("pulse"), dict) else {}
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


# --- Subcommand handlers ---


async def cmd_scan(args: argparse.Namespace) -> None:
    devices = await scan_devices(timeout=args.scan_timeout)
    if args.json:
        _out_json([d.to_dict() for d in devices])
        return
    if not devices:
        print("No Karbo Labs devices found nearby.")
        return
    for d in devices:
        print(f"{d.rssi:4d} dBm  {d.address[:8]}  {d.name:<22s}  {d.product}")


async def cmd_info(args: argparse.Namespace) -> None:
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        hello = await link.call("hello")
        state = await link.call("state.get")
        labels = hello.get("sockets") or DEFAULT_SOCKETS
        decoded = decode_sockets(int(state["present"]), labels)
        if args.json:
            _out_json(
                {
                    "device": link.device.to_dict(),
                    "hello": hello,
                    "state": state,
                    "sockets": decoded,
                }
            )
            return
        print(f"{hello.get('name', link.device.name)}  ({hello.get('model', link.device.product)})")
        print(f"  serial:       {hello.get('serial', '-')}")
        print(f"  firmware:     {hello.get('fw', '-')} (build {hello.get('fwBuild', '-')}, proto v{hello.get('proto', '-')})")
        print(f"  address:      {link.device.address} ({link.device.rssi} dBm)")
        print(f"  caps:         {', '.join(hello.get('caps', []))}")
        print(f"  calibration:  {state.get('calibration', '-')}")
        print(f"  sockets:      {decoded['present_count']}/{decoded['total']} home")
        print(f"  rack:         {_format_rack(decoded)}")
        if decoded["missing"]:
            print(f"  missing:      {', '.join(f'{s}mm' for s in decoded['missing'])}")
    finally:
        await link.close()


async def cmd_status(args: argparse.Namespace) -> None:
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        hello = await link.call("hello")
        state = await link.call("state.get")
        labels = hello.get("sockets") or DEFAULT_SOCKETS
        decoded = decode_sockets(int(state["present"]), labels)
        if args.json:
            _out_json(
                {
                    "serial": hello.get("serial"),
                    "name": hello.get("name"),
                    "calibration": state.get("calibration"),
                    "strength": state.get("strength"),
                    **decoded,
                }
            )
            return
        strength = state.get("strength") if args.strength else None
        print(f"{hello.get('name', link.device.name)} ({hello.get('serial', '-')}) — {decoded['present_count']}/{decoded['total']} home")
        print(_format_rack(decoded, strength))
        if decoded["missing"]:
            print(f"Missing: {', '.join(f'{s}mm' for s in decoded['missing'])}")
        else:
            print("All sockets home.")
    finally:
        await link.close()


async def cmd_watch(args: argparse.Namespace) -> None:
    headers = parse_headers(args.header) if args.webhook else {}
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        hello = await link.call("hello")
        state = await link.call("state.get")
        labels = hello.get("sockets") or DEFAULT_SOCKETS
        prev_mask = int(state["present"])
        serial = hello.get("serial", link.device.address)
        dev_name = hello.get("name", link.device.name)

        if args.live:
            await link.call("live", {"on": True})

        if not args.json:
            mode = " + 10Hz sensor stream" if args.live else ""
            wh = f" -> webhook {args.webhook}" if args.webhook else ""
            print(f"Watching {dev_name} ({serial}){mode}{wh} (Ctrl+C to stop)")
            decoded = decode_sockets(prev_mask, labels)
            print(f"  initial: {_format_rack(decoded)}")

        deadline = (time.monotonic() + args.duration) if args.duration and args.duration > 0 else None
        while True:
            timeout = None
            if deadline is not None:
                timeout = deadline - time.monotonic()
                if timeout <= 0:
                    break
            try:
                ev = await asyncio.wait_for(link.events.get(), timeout=timeout)
            except asyncio.TimeoutError:
                break

            ev_type = ev.get("ev")
            ts = _iso_now()

            if ev_type == "sockets":
                mask = int(ev["present"])
                changes = diff_masks(prev_mask, mask, labels)
                prev_mask = mask
                decoded = decode_sockets(mask, labels)
                record = {
                    "timestamp": ts,
                    "event": "sockets",
                    "serial": serial,
                    "name": dev_name,
                    "changes": changes,
                    "present_count": decoded["present_count"],
                    "total": decoded["total"],
                    "present": decoded["present"],
                    "missing": decoded["missing"],
                    "mask": mask,
                }
                if args.json:
                    print(json.dumps(record), flush=True)
                else:
                    if changes:
                        summary = ", ".join(f"{c['socket']}mm {c['action']}" for c in changes)
                    else:
                        summary = f"mask={mask:012b}"
                    missing_str = (
                        f" (missing: {', '.join(decoded['missing'])})" if decoded["missing"] else " (all home)"
                    )
                    print(f"[{ts}] {summary}{missing_str}", flush=True)

                if args.webhook:
                    ok, status, err = await post_json(args.webhook, record, headers=headers)
                    if not ok:
                        print(
                            f"  webhook error ({status or 'network'}): {err}",
                            file=sys.stderr,
                            flush=True,
                        )
            elif ev_type == "live":
                record = {"timestamp": ts, "event": "live", "serial": serial, "strength": ev.get("s", [])}
                if args.json:
                    print(json.dumps(record), flush=True)
                else:
                    vals = " ".join(f"{v:3d}" for v in ev.get("s", []))
                    print(f"[{ts}] live: {vals}", flush=True)
            else:
                record = {"timestamp": ts, "serial": serial, **ev}
                if args.json:
                    print(json.dumps(record), flush=True)
                else:
                    print(f"[{ts}] {json.dumps(ev)}", flush=True)
    except KeyboardInterrupt:
        pass
    finally:
        if args.live and link.client.is_connected:
            try:
                await link.call("live", {"on": False}, timeout=3.0)
            except Exception:
                pass
        await link.close()


async def cmd_settings(args: argparse.Namespace) -> None:
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        if args.settings_cmd == "get":
            result = await link.call("settings.get")
        elif args.settings_cmd == "set":
            patch = build_settings_patch(args)
            result = await link.call("settings.set", patch)
        elif args.settings_cmd == "reset":
            result = await link.call("reset")
        else:
            raise KarboError(f"unknown settings subcommand: {args.settings_cmd}")

        if args.json:
            _out_json(result)
        else:
            print(_format_settings_human(result))
    finally:
        await link.close()


async def cmd_play(args: argparse.Namespace) -> None:
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        if args.play_cmd == "identify":
            res = await link.call("identify")
            msg = "Played identify chime and flash."
        elif args.play_cmd == "celebrate":
            kind = parse_enum(args.kind, CELEBRATIONS, "celebration")
            res = await link.call("celebrate", {"kind": kind})
            msg = f"Triggered celebration: {CELEBRATION_NAMES.get(kind, kind)}"
        elif args.play_cmd == "startup":
            params: dict[str, Any] = {}
            if args.kind is not None:
                params["kind"] = parse_enum(args.kind, STARTUPS, "startup")
            res = await link.call("startup.play", params or None)
            msg = "Played startup greeting."
        elif args.play_cmd == "sound":
            params = {"slot": args.slot}
            if args.kind is not None:
                params["kind"] = args.kind
            res = await link.call("sound.play", params)
            msg = f"Played sound slot: {args.slot}"
        elif args.play_cmd == "pulse":
            hello = await link.call("hello")
            labels = hello.get("sockets") or DEFAULT_SOCKETS
            mask = encode_socket_mask(args.sockets, labels)
            params = {"ms": args.ms, "mask": mask, "restart": bool(args.restart)}
            res = await link.call("pulse.preview", params)
            msg = f"Previewing pulse for {args.ms} ms (mask 0x{mask:03X})."
        else:
            raise KarboError(f"unknown play subcommand: {args.play_cmd}")

        if args.json:
            _out_json({"ok": True, "result": res})
        else:
            print(msg)
    finally:
        await link.close()


async def cmd_calibrate(args: argparse.Namespace) -> None:
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        if args.cal_cmd == "empty":
            res = await link.call("cal.empty")
        elif args.cal_cmd == "full":
            res = await link.call("cal.full")
        elif args.cal_cmd == "pair":
            res = await link.call("cal.pair", {"state": args.state})
        elif args.cal_cmd == "wizard":
            res = await link.call("cal.wizard", {"action": "start"})
            while True:
                phase = res.get("phase")
                step = res.get("step")
                total = res.get("total")
                sock = res.get("socket")
                if phase == "done":
                    if args.json:
                        _out_json(res)
                    else:
                        print("Calibration complete!")
                    return
                if phase == "empty":
                    prompt = f"[{step}/{total}] Remove ALL sockets, then press Enter (or 'q' to cancel): "
                elif phase == "full":
                    prompt = f"[{step}/{total}] Insert ALL sockets, then press Enter (or 'q' to cancel): "
                else:
                    prompt = f"[{step}/{total}] Remove ONLY the {sock}mm socket, then press Enter (or 'q' to cancel): "
                ans = input(prompt).strip().lower()
                if ans in ("q", "quit", "cancel"):
                    await link.call("cal.wizard", {"action": "cancel"})
                    print("Calibration cancelled.")
                    return
                res = await link.call("cal.wizard", {"action": "next"})
        else:
            raise KarboError(f"unknown calibrate subcommand: {args.cal_cmd}")

        if args.json:
            _out_json(res)
        else:
            print(f"Calibration: {res.get('calibration', res)}")
    finally:
        await link.close()


async def cmd_ota(args: argparse.Namespace) -> None:
    path = Path(args.file)
    if not path.is_file():
        raise KarboError(f"firmware file not found: {path}")
    image = path.read_bytes()

    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        info = await link.call("hello")
        if not args.json:
            print(
                f"{info.get('name', link.device.name)} ({info.get('serial', '-')}): "
                f"fw {info.get('fw')} build {info.get('fwBuild')} -> {path.name} ({len(image):,} bytes)"
            )

        def on_progress(acked: int, total: int, rate: float) -> None:
            if not args.json:
                pct = acked * 100 // total
                print(f"\r  {pct:3d}%  {acked:,}/{total:,} bytes  ({rate:5.1f} KiB/s)", end="", flush=True)

        summary = await link.ota_flash(image, on_progress=on_progress)
        if args.json:
            _out_json({"ok": True, "serial": info.get("serial"), **summary})
        else:
            print()
            print(f"Done in {summary['seconds']:.1f}s ({summary['kib_per_sec']:.1f} KiB/s); device restarting.")
    finally:
        await link.close()


async def cmd_reboot(args: argparse.Namespace) -> None:
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        res = await link.call("reboot")
        if args.json:
            _out_json({"ok": True, "result": res})
        else:
            print("Rebooting device.")
    finally:
        await link.close()


async def cmd_call(args: argparse.Namespace) -> None:
    params = json.loads(args.params) if args.params else None
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    try:
        res = await link.call(args.method, params)
        _out_json(res)
    finally:
        await link.close()


async def cmd_test(args: argparse.Namespace) -> None:
    """Non-destructive protocol self-test against a real device."""
    link = await connect_device(args.device, scan_timeout=args.scan_timeout)
    ok = True
    checks: list[dict[str, Any]] = []

    async def check(label: str, coro: Any, expect_error: bool = False) -> Any:
        nonlocal ok
        try:
            result = await coro
            passed = not expect_error
            if not passed:
                ok = False
            checks.append({"label": label, "ok": passed})
            if not args.json:
                status = "ok  " if passed else "FAIL"
                detail = f": expected error, got {result}" if not passed else ""
                print(f"{status} {label}{detail}")
            return result
        except KarboError as error:
            passed = expect_error
            if not passed:
                ok = False
            checks.append({"label": label, "ok": passed, "error": str(error)})
            if not args.json:
                status = "ok  " if passed else "FAIL"
                detail = f" (rejected: {error})" if expect_error else f": {error}"
                print(f"{status} {label}{detail}")
            return None

    try:
        t0 = time.monotonic()
        hello = await check("hello", link.call("hello"))
        if hello and not args.json:
            ms = (time.monotonic() - t0) * 1000
            print(f"     {hello.get('model')} {hello.get('serial')} fw {hello.get('fw')} ({ms:.0f} ms)")
        before = await check("settings.get", link.call("settings.get"))
        if before:
            await check("settings.set volume", link.call("settings.set", {"volume": before["volume"]}))
            if "pulse" in before and "peak" in before["pulse"]:
                await check(
                    "settings.set pulse.peak",
                    link.call("settings.set", {"pulse": {"peak": before["pulse"]["peak"]}}),
                )
        await check("reject volume 300", link.call("settings.set", {"volume": 300}), expect_error=True)
        await check(
            "reject floor > peak",
            link.call("settings.set", {"pulse": {"floor": 255, "peak": 10}}),
            expect_error=True,
        )
        await check("reject unknown method", link.call("nope"), expect_error=True)
        state = await check("state.get", link.call("state.get"))
        if state and not args.json:
            print(f"     present={state['present']:012b} calibration={state['calibration']}")
        await check("live on", link.call("live", {"on": True}))
        live_count = 0
        end = time.monotonic() + 1.5
        while time.monotonic() < end:
            try:
                ev = await asyncio.wait_for(link.events.get(), timeout=max(0.05, end - time.monotonic()))
                if ev.get("ev") == "live":
                    live_count += 1
            except asyncio.TimeoutError:
                break
        live_ok = live_count >= 10
        ok &= live_ok
        checks.append({"label": "live events", "ok": live_ok, "count": live_count})
        if not args.json:
            print(f"{'ok  ' if live_ok else 'FAIL'} live events: {live_count} in 1.5s")
        await check("live off", link.call("live", {"on": False}))
        if before:
            big = {"name": before["name"], "pulse": before["pulse"]}
            await check("multi-chunk set", link.call("settings.set", big))
            after = await check("settings unchanged", link.call("settings.get"))
            if after != before:
                ok = False
                checks.append({"label": "settings diff", "ok": False})
                if not args.json:
                    print("FAIL settings changed during round-trip")
        await check("pulse.preview", link.call("pulse.preview", {"ms": 1500, "mask": 0b101010101010}))
        await check("identify", link.call("identify"))
    finally:
        await link.close()

    if args.json:
        _out_json({"ok": ok, "checks": checks})
    else:
        print("ALL OK" if ok else "FAILURES")
    sys.exit(0 if ok else 1)


def _common_parent() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument(
        "-d",
        "--device",
        "--name",
        dest="device",
        default=argparse.SUPPRESS,
        help="target device by name, product, or BLE address prefix (defaults to nearest)",
    )
    p.add_argument(
        "--json",
        action="store_true",
        default=argparse.SUPPRESS,
        help="output machine-readable JSON (NDJSON for watch)",
    )
    p.add_argument(
        "--scan-timeout",
        type=float,
        default=argparse.SUPPRESS,
        help="BLE scan timeout in seconds (default: 4.0)",
    )
    return p


def build_parser() -> argparse.ArgumentParser:
    common = _common_parent()
    parser = argparse.ArgumentParser(
        prog="karbolabs-cli",
        description="Control Karbo Labs hardware over BLE — for humans, scripts, and AI agents.",
    )
    parser.add_argument("-V", "--version", action="version", version=f"%(prog)s {__version__}")
    parser.add_argument(
        "-d",
        "--device",
        "--name",
        dest="device",
        default=None,
        help="target device by name, product, or BLE address prefix (defaults to nearest)",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        default=False,
        help="output machine-readable JSON (NDJSON for watch)",
    )
    parser.add_argument(
        "--scan-timeout",
        type=float,
        default=4.0,
        help="BLE scan timeout in seconds (default: 4.0)",
    )

    sub = parser.add_subparsers(dest="cmd", required=True)

    # scan
    sub.add_parser("scan", parents=[common], help="discover nearby Karbo Labs BLE devices")

    # info
    sub.add_parser("info", parents=[common], help="show device identity, firmware, and socket summary")

    # status
    p_status = sub.add_parser("status", parents=[common], help="show which sockets are present or missing")
    p_status.add_argument("--strength", action="store_true", help="include raw 0-255 sensor strength per slot")

    # watch
    p_watch = sub.add_parser("watch", parents=[common], help="stream live socket events (optionally forward to a webhook)")
    p_watch.add_argument("--live", action="store_true", help="also stream ~10Hz raw sensor strengths")
    p_watch.add_argument("--duration", type=float, default=0, help="stop after N seconds (0 = run until Ctrl+C)")
    p_watch.add_argument("--webhook", help="HTTP POST each socket event as JSON to this URL")
    p_watch.add_argument("--header", action="append", help="extra webhook header ('Authorization: Bearer ...'), repeatable")

    # settings
    p_set_grp = sub.add_parser("settings", parents=[common], help="get, set, or reset device settings")
    set_sub = p_set_grp.add_subparsers(dest="settings_cmd", required=True)
    set_sub.add_parser("get", parents=[common], help="read all current settings")
    set_sub.add_parser("reset", parents=[common], help="reset settings to factory defaults (keeps calibration)")

    p_set = set_sub.add_parser("set", parents=[common], help="update one or more settings")
    p_set.add_argument("--set-name", dest="set_name", help="device display name (1-24 bytes)")
    p_set.add_argument("--lights", help="master LEDs on/off")
    p_set.add_argument("--brightness", type=int, help="LED brightness 0-255")
    p_set.add_argument("--idle", help="idle light mode: off, rainbow, backlight, mystery")
    p_set.add_argument("--idle-color", help="idle backlight RGB color (e.g. #FF8800)")
    p_set.add_argument("--idle-brightness", type=int, help="idle brightness 0-255")
    p_set.add_argument("--sound", help="master sound on/off")
    p_set.add_argument("--volume", type=int, help="legacy volume 0-255")
    p_set.add_argument("--place-sound", help="place sound: none, chime")
    p_set.add_argument("--remove-sound", help="remove sound: none, tack")
    p_set.add_argument("--place-volume", type=int, help="place sound volume 0-255")
    p_set.add_argument("--remove-volume", type=int, help="remove sound volume 0-255")
    p_set.add_argument(
        "--celebration",
        help="celebration: random, wave, twinkle, fireworks, fanfare, glissando, none, mission-passed, power-cell, lightsaber",
    )
    p_set.add_argument("--celebration-volume", type=int, help="celebration volume 0-255")
    p_set.add_argument("--startup", help="power-on greeting: none, sunrise, strum, harp")
    p_set.add_argument("--startup-volume", type=int, help="startup volume 0-255")
    p_set.add_argument("--pulse-style", help="missing pulse style: breathe, blink, heartbeat, solid, off")
    p_set.add_argument("--pulse-curve", help="breathe curve: sine, breath, triangle")
    p_set.add_argument("--pulse-period", type=int, help="pulse period in ms (200-20000)")
    p_set.add_argument("--pulse-peak", type=int, help="pulse peak brightness 0-255")
    p_set.add_argument("--pulse-floor", type=int, help="pulse floor brightness 0-peak")
    p_set.add_argument("--pulse-gamma", help="perceptual gamma easing on/off")
    p_set.add_argument("--pulse-color", help="pulse RGB color (e.g. #FF2200)")
    p_set.add_argument("--pulse-white", type=int, help="pulse extra white channel 0-255")
    p_set.add_argument("--pulse-duty", type=int, help="blink duty percent 1-99")
    p_set.add_argument("--pulse-delay", type=int, help="delay before nag in ms (0-60000)")
    p_set.add_argument("--pulse-fade", type=int, help="fade-in duration in ms (0-20000)")
    p_set.add_argument("--pulse-spread", type=int, help="per-slot ripple lag in ms (0-5000)")
    p_set.add_argument("--pulse-approach-glow", help="approach glow on/off")
    p_set.add_argument("--raw", help="raw JSON settings patch merged with flags")

    # play
    p_play = sub.add_parser("play", parents=[common], help="trigger lights, sounds, and celebrations")
    play_sub = p_play.add_subparsers(dest="play_cmd", required=True)
    play_sub.add_parser("identify", parents=[common], help="flash LEDs and play the 3-note identify chime")

    p_cel = play_sub.add_parser("celebrate", parents=[common], help="play a celebration animation + sound")
    p_cel.add_argument(
        "kind",
        nargs="?",
        default="random",
        help="random, wave, twinkle, fireworks, fanfare, glissando, mission-passed, power-cell, lightsaber, stop",
    )

    p_st = play_sub.add_parser("startup", parents=[common], help="play a power-on greeting")
    p_st.add_argument("kind", nargs="?", default=None, help="sunrise, strum, harp (omit for selected)")

    p_snd = play_sub.add_parser("sound", parents=[common], help="preview a place or remove sound")
    p_snd.add_argument("slot", choices=["place", "remove", "tack"])
    p_snd.add_argument("--kind", type=int, default=None, help="sound variant index (0-1)")

    p_pul = play_sub.add_parser("pulse", parents=[common], help="preview the missing-socket LED pulse")
    p_pul.add_argument("--sockets", default="all", help="socket sizes (e.g. '10,12'), 'all', or bitmask (e.g. 0xFFF)")
    p_pul.add_argument("--ms", type=int, default=3000, help="preview duration in ms (0 stops, max 60000)")
    p_pul.add_argument("--restart", action="store_true", help="replay delay and fade-in from zero")

    # calibrate
    p_cal = sub.add_parser("calibrate", parents=[common], help="run quick or guided sensor calibration")
    cal_sub = p_cal.add_subparsers(dest="cal_cmd", required=True)
    cal_sub.add_parser("empty", parents=[common], help="quick calibrate with all sockets removed")
    cal_sub.add_parser("full", parents=[common], help="quick calibrate with all 12 sockets seated")
    p_pair = cal_sub.add_parser("pair", parents=[common], help="second step of 2-point calibration")
    p_pair.add_argument("state", choices=["empty", "full"])
    cal_sub.add_parser("wizard", parents=[common], help="interactive 14-step guided calibration")

    # ota
    p_ota = sub.add_parser("ota", parents=[common], help="flash a firmware .bin image over BLE")
    p_ota.add_argument("file", help="path to firmware.bin")

    # reboot
    sub.add_parser("reboot", parents=[common], help="reboot the device")

    # call
    p_call = sub.add_parser("call", parents=[common], help="call any raw JSON-RPC method from PROTOCOL.md")
    p_call.add_argument("method", help="RPC method name (e.g. hello, state.get, settings.set)")
    p_call.add_argument("params", nargs="?", default=None, help="optional JSON object of parameters")

    # test
    sub.add_parser("test", parents=[common], help="run non-destructive protocol self-test against a device")

    return parser


def main(argv: list[str] | None = None) -> None:
    parser = build_parser()
    args = parser.parse_args(argv)
    handlers = {
        "scan": cmd_scan,
        "info": cmd_info,
        "status": cmd_status,
        "watch": cmd_watch,
        "settings": cmd_settings,
        "play": cmd_play,
        "calibrate": cmd_calibrate,
        "ota": cmd_ota,
        "reboot": cmd_reboot,
        "call": cmd_call,
        "test": cmd_test,
    }
    try:
        asyncio.run(handlers[args.cmd](args))
    except (KarboError, ValueError, json.JSONDecodeError) as exc:
        if getattr(args, "json", False):
            _out_json({"ok": False, "error": str(exc)})
        else:
            print(f"error: {exc}", file=sys.stderr)
        sys.exit(1)
    except KeyboardInterrupt:
        sys.exit(130)


if __name__ == "__main__":
    main()
