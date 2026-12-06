"""Mach-O header/load-command, import-table and address helpers."""

from __future__ import annotations

import argparse
import json
import plistlib
import re
import struct
import sys
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any



def decode_version(v: int) -> str:
    return f"{(v >> 16) & 0xFFFF}.{(v >> 8) & 0xFF}.{v & 0xFF}"


def prot_str(p: int) -> str:
    return (
        ("r" if p & 1 else "-")
        + ("w" if p & 2 else "-")
        + ("x" if p & 4 else "-")
    )


def cstr(data: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(data):
        return ""
    end = data.find(b"\x00", offset)
    if end == -1:
        end = len(data)
    return data[offset:end].decode("utf-8", errors="replace")


def read_uleb128(data: bytes, pos: int) -> tuple[int, int]:
    result = 0
    shift = 0
    while pos < len(data):
        b = data[pos]
        pos += 1
        result |= (b & 0x7F) << shift
        if (b & 0x80) == 0:
            break
        shift += 7
    return result, pos


def read_sleb128(data: bytes, pos: int) -> tuple[int, int]:
    result = 0
    shift = 0
    b = 0
    while pos < len(data):
        b = data[pos]
        pos += 1
        result |= (b & 0x7F) << shift
        shift += 7
        if (b & 0x80) == 0:
            break
    if (b & 0x40) != 0:
        result -= 1 << shift
    return result, pos


@dataclass
class SectionInfo:
    sectname: str
    segname: str
    addr: int
    size: int
    offset: int
    align: int
    reloff: int
    nreloc: int
    flags: int


@dataclass
class SegmentInfo:
    segname: str
    vmaddr: int
    vmsize: int
    fileoff: int
    filesize: int
    maxprot: int
    initprot: int
    flags: int
    sections: list[SectionInfo] = field(default_factory=list)


@dataclass
class DylibInfo:
    cmd: str
    name: str
    timestamp: int
    current_version: str
    compat_version: str


@dataclass
class ImportSymbol:
    name: str
    lib_ordinal: int
    lib_name: str
    weak: bool = False
    addend: int = 0
    source: str = ""
