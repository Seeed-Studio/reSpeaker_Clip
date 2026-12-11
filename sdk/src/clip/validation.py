"""Validation for protocol values that are used in AT command strings or paths."""

from __future__ import annotations

import re


_SESSION_RE = re.compile(r"^[0-9]{14}$")
_CHUNK_RE = re.compile(r"^[0-9]{4}\.opus$")


def session_id(value: str) -> str:
    """Return a valid firmware session id, or raise :class:`ValueError`."""
    if not isinstance(value, str) or not _SESSION_RE.fullmatch(value):
        raise ValueError("session_id must be exactly 14 decimal digits (YYYYMMDDHHMMSS)")
    return value


def chunk_name(value: str) -> str:
    """Return a valid logical Clip chunk name, or raise :class:`ValueError`."""
    if not isinstance(value, str) or not _CHUNK_RE.fullmatch(value):
        raise ValueError("chunk name must be NNNN.opus")
    if value[:4] == "0000":
        raise ValueError("chunk number must be at least 0001")
    return value


def page(value: int, *, name: str = "page", maximum: int | None = None) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value < 1:
        raise ValueError(f"{name} must be a positive integer")
    if maximum is not None and value > maximum:
        raise ValueError(f"{name} must be at most {maximum}")
    return value


def has_control_character(value: str) -> bool:
    return any(ord(char) < 0x20 or ord(char) == 0x7F for char in value)


def wifi_ssid(value: str) -> str:
    """Return a network name the firmware accepts, or raise :class:`ValueError`.

    The firmware splits ``AT+WSTA=<ssid>,<psk>`` on the first comma and puts
    the name unescaped into its JSON answers, so a name with a comma, a
    quote or a backslash cannot be used (its scan list leaves those out too).
    """
    if not isinstance(value, str) or not 1 <= len(value.encode("utf-8")) <= 32:
        raise ValueError("ssid must contain 1..32 UTF-8 bytes")
    if has_control_character(value) or any(char in value for char in ',"\\'):
        raise ValueError("ssid cannot contain control characters, a comma, a quote or a backslash")
    return value


def wifi_password(value: str) -> str:
    """Return a WPA2 personal password (``""`` for an open network)."""
    if not isinstance(value, str) or not (value == "" or 8 <= len(value.encode("utf-8")) <= 64):
        raise ValueError("password must be empty for an open network or contain 8..64 bytes")
    if has_control_character(value):
        raise ValueError("password cannot contain control characters")
    return value
