"""Unit tests for protocol helpers, settings patch building, and CLI parsing."""

from __future__ import annotations

import unittest

from karbolabs_cli.cli import build_parser, build_settings_patch
from karbolabs_cli.protocol import (
    CELEBRATIONS,
    decode_sockets,
    diff_masks,
    encode_socket_mask,
    format_color,
    parse_bool,
    parse_color,
    parse_enum,
)
from karbolabs_cli.webhook import parse_headers


class ProtocolTests(unittest.TestCase):
    def test_decode_sockets(self) -> None:
        # All 12 present except 10mm (index 8)
        mask = 0xFFF & ~(1 << 8)
        d = decode_sockets(mask)
        self.assertEqual(d["present_count"], 11)
        self.assertEqual(d["missing"], ["10"])
        self.assertNotIn("10", d["present"])

    def test_encode_socket_mask(self) -> None:
        self.assertEqual(encode_socket_mask("all"), 0xFFF)
        self.assertEqual(encode_socket_mask("none"), 0)
        self.assertEqual(encode_socket_mask("10"), 1 << 8)
        self.assertEqual(encode_socket_mask("4,10mm,13"), (1 << 0) | (1 << 8) | (1 << 11))
        self.assertEqual(encode_socket_mask("0x101"), 0x101)
        with self.assertRaises(ValueError):
            encode_socket_mask("99mm")

    def test_diff_masks(self) -> None:
        prev = 0xFFF
        curr = 0xFFF & ~(1 << 8)  # 10mm removed
        changes = diff_masks(prev, curr)
        self.assertEqual(changes, [{"index": 8, "socket": "10", "action": "removed", "present": False}])

        back = diff_masks(curr, prev)
        self.assertEqual(back, [{"index": 8, "socket": "10", "action": "returned", "present": True}])

    def test_colors(self) -> None:
        self.assertEqual(parse_color("#ff8800"), 0xFF8800)
        self.assertEqual(parse_color("0x00ff00"), 0x00FF00)
        self.assertEqual(parse_color("123456"), 0x123456)
        self.assertEqual(parse_color("255"), 255)
        self.assertEqual(format_color(0x00AB12), "#00AB12")
        with self.assertRaises(ValueError):
            parse_color("#1000000")

    def test_enums_and_bools(self) -> None:
        self.assertEqual(parse_enum("lightsaber", CELEBRATIONS, "celebration"), 9)
        self.assertEqual(parse_enum("mission-passed", CELEBRATIONS, "celebration"), 7)
        self.assertEqual(parse_enum("3", CELEBRATIONS, "celebration"), 3)
        self.assertTrue(parse_bool("on"))
        self.assertFalse(parse_bool("off"))
        with self.assertRaises(ValueError):
            parse_enum("invalid", CELEBRATIONS, "celebration")

    def test_settings_patch_partial(self) -> None:
        parser = build_parser()
        args = parser.parse_args(
            [
                "settings",
                "set",
                "--brightness",
                "180",
                "--idle",
                "backlight",
                "--idle-color",
                "#FF8800",
                "--pulse-style",
                "heartbeat",
                "--pulse-color",
                "#FF0000",
                "--json",
            ]
        )
        self.assertTrue(args.json)
        patch = build_settings_patch(args)
        self.assertEqual(
            patch,
            {
                "brightness": 180,
                "idle": 2,
                "idleColor": 0xFF8800,
                "pulse": {
                    "style": 2,
                    "color": 0xFF0000,
                },
            },
        )

    def test_global_flags_before_or_after(self) -> None:
        parser = build_parser()
        a = parser.parse_args(["--json", "-d", "19DE", "status"])
        b = parser.parse_args(["status", "--json", "-d", "19DE"])
        self.assertEqual((a.json, a.device), (True, "19DE"))
        self.assertEqual((b.json, b.device), (True, "19DE"))

    def test_parse_headers(self) -> None:
        self.assertEqual(
            parse_headers(["Authorization: Bearer abc", "X-Test: 1:2"]),
            {"Authorization": "Bearer abc", "X-Test": "1:2"},
        )
        with self.assertRaises(ValueError):
            parse_headers(["MissingColon"])


if __name__ == "__main__":
    unittest.main()
