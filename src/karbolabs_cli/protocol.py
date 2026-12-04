"""Karbo Labs BLE Protocol v1 definitions, enums, and helpers."""

from __future__ import annotations

SERVICE_UUID = "4b4c0001-6b61-7262-6f6c-616273000000"
RX_UUID = "4b4c0002-6b61-7262-6f6c-616273000000"
TX_UUID = "4b4c0003-6b61-7262-6f6c-616273000000"
DATA_UUID = "4b4c0004-6b61-7262-6f6c-616273000000"

PRODUCTS: dict[str, dict[str, object]] = {
    "4b4c0001-6b61-7262-6f6c-616273000000": {
        "id": 1,
        "slug": "socket-guardian",
        "name": "Socket Guardian",
        "sockets": ["4", "4.5", "5", "5.5", "6", "7", "8", "9", "10", "11", "12", "13"],
    },
    "4b4c0101-6b61-7262-6f6c-616273000000": {
        "id": 2,
        "slug": "bit-guardian",
        "name": "Bit Guardian",
    },
}

DEFAULT_SOCKETS: list[str] = ["4", "4.5", "5", "5.5", "6", "7", "8", "9", "10", "11", "12", "13"]

IDLE_MODES: dict[str, int] = {
    "off": 0,
    "rainbow": 1,
    "backlight": 2,
    "mystery": 3,
}

PLACE_SOUNDS: dict[str, int] = {
    "none": 0,
    "chime": 1,
}

REMOVE_SOUNDS: dict[str, int] = {
    "none": 0,
    "tack": 1,
}

CELEBRATIONS: dict[str, int] = {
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

STARTUPS: dict[str, int] = {
    "none": 0,
    "sunrise": 1,
    "strum": 2,
    "harp": 3,
}

PULSE_STYLES: dict[str, int] = {
    "breathe": 0,
    "blink": 1,
    "heartbeat": 2,
    "solid": 3,
    "off": 4,
}

PULSE_CURVES: dict[str, int] = {
    "sine": 0,
    "breath": 1,
    "triangle": 2,
}


def reverse_map(mapping: dict[str, int]) -> dict[int, str]:
    out: dict[int, str] = {}
    for name, value in mapping.items():
        if value not in out:
            out[value] = name
    return out


IDLE_MODE_NAMES = reverse_map(IDLE_MODES)
PLACE_SOUND_NAMES = reverse_map(PLACE_SOUNDS)
REMOVE_SOUND_NAMES = reverse_map(REMOVE_SOUNDS)
CELEBRATION_NAMES = reverse_map(CELEBRATIONS)
STARTUP_NAMES = reverse_map(STARTUPS)
PULSE_STYLE_NAMES = reverse_map(PULSE_STYLES)
PULSE_CURVE_NAMES = reverse_map(PULSE_CURVES)


def parse_enum(value: str, mapping: dict[str, int], label: str) -> int:
    """Parse either an integer string or a case-insensitive enum name."""
    raw = value.strip().lower()
    if raw in mapping:
        return mapping[raw]
    try:
        return int(raw, 0)
    except ValueError as exc:
        choices = ", ".join(sorted({k for k in mapping if "_" not in k}))
        raise ValueError(f"invalid {label} {value!r}; expected an int or one of: {choices}") from exc


def parse_bool(value: str) -> bool:
    raw = value.strip().lower()
    if raw in ("1", "true", "yes", "on"):
        return True
    if raw in ("0", "false", "no", "off"):
        return False
    raise ValueError(f"invalid boolean {value!r}; expected on/off or true/false")


def parse_color(value: str) -> int:
    """Parse '#RRGGBB', '0xRRGGBB', 'RRGGBB', or decimal int into 0..0xFFFFFF."""
    raw = value.strip().lower()
    if raw.startswith("#"):
        n = int(raw[1:], 16)
    elif raw.startswith("0x"):
        n = int(raw, 16)
    elif len(raw) == 6 and all(c in "0123456789abcdef" for c in raw):
        n = int(raw, 16)
    else:
        n = int(raw, 10)
    if not (0 <= n <= 0xFFFFFF):
        raise ValueError(f"color out of range 0x000000..0xFFFFFF: {value!r}")
    return n


def format_color(value: int) -> str:
    return f"#{value & 0xFFFFFF:06X}"


def decode_sockets(mask: int, labels: list[str] | None = None) -> dict[str, object]:
    """Decode a 12-bit socket presence bitmask into structured lists."""
    names = labels or DEFAULT_SOCKETS
    present: list[str] = []
    missing: list[str] = []
    slots: list[dict[str, object]] = []
    for idx, label in enumerate(names):
        is_present = bool((mask >> idx) & 1)
        (present if is_present else missing).append(label)
        slots.append({"index": idx, "label": label, "present": is_present})
    return {
        "mask": mask,
        "total": len(names),
        "present_count": len(present),
        "present": present,
        "missing": missing,
        "slots": slots,
    }


def encode_socket_mask(spec: str, labels: list[str] | None = None) -> int:
    """Encode 'all', a hex/binary/int mask, or comma-separated socket labels like '10,12,4.5'."""
    names = labels or DEFAULT_SOCKETS
    raw = spec.strip().lower()
    if raw == "all":
        return (1 << len(names)) - 1
    if raw == "none":
        return 0
    if raw.startswith(("0x", "0b")):
        return int(raw, 0)
    parts = [p.strip().removesuffix("mm") for p in raw.split(",") if p.strip()]
    if parts and all(p in names for p in parts):
        mask = 0
        for p in parts:
            mask |= 1 << names.index(p)
        return mask
    try:
        return int(raw, 0)
    except ValueError as exc:
        raise ValueError(
            f"invalid socket mask {spec!r}; use socket sizes like '10,12', 'all', or a bitmask like 0xFFF"
        ) from exc


def diff_masks(prev: int, curr: int, labels: list[str] | None = None) -> list[dict[str, object]]:
    """Return per-socket change events between two bitmasks."""
    names = labels or DEFAULT_SOCKETS
    changes: list[dict[str, object]] = []
    changed = prev ^ curr
    for idx, label in enumerate(names):
        if (changed >> idx) & 1:
            is_present = bool((curr >> idx) & 1)
            changes.append(
                {
                    "index": idx,
                    "socket": label,
                    "action": "returned" if is_present else "removed",
                    "present": is_present,
                }
            )
    return changes
