"""Minimal stdlib HTTP POST webhook forwarder for `karbolabs-cli watch --webhook`."""

from __future__ import annotations

import asyncio
import json
import urllib.error
import urllib.request
from typing import Any


def parse_headers(header_args: list[str] | None) -> dict[str, str]:
    headers: dict[str, str] = {}
    for raw in header_args or []:
        if ":" not in raw:
            raise ValueError(f"invalid header {raw!r}; expected 'Name: Value'")
        key, val = raw.split(":", 1)
        headers[key.strip()] = val.strip()
    return headers


def post_json_sync(
    url: str,
    payload: dict[str, Any],
    headers: dict[str, str] | None = None,
    timeout: float = 8.0,
) -> tuple[bool, int | None, str]:
    body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    req_headers = {
        "Content-Type": "application/json",
        "User-Agent": "karbolabs-cli/0.1",
    }
    if headers:
        req_headers.update(headers)
    req = urllib.request.Request(url, data=body, headers=req_headers, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return True, resp.status, ""
    except urllib.error.HTTPError as err:
        return False, err.code, str(err.reason)
    except Exception as err:
        return False, None, str(err)


async def post_json(
    url: str,
    payload: dict[str, Any],
    headers: dict[str, str] | None = None,
    timeout: float = 8.0,
) -> tuple[bool, int | None, str]:
    loop = asyncio.get_running_loop()
    return await loop.run_in_executor(None, post_json_sync, url, payload, headers, timeout)
