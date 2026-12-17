#!/usr/bin/env python3
"""
tools/macho_inspect.py — инспектор ARM64 Mach-O бинарников для CyPort-Android.

Парсит заголовки, load commands, сегменты/секции, dylib-зависимости,
LC_SYMTAB, LC_DYLD_INFO_ONLY, LC_DYLD_CHAINED_FIXUPS, TLS, unwind,
Objective-C метаданные и признаки использования Metal API / шейдеров.

Генерирует отчёты в docs/ и JSON-дамп в work/inspect_report.json.
"""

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

sys.path.insert(0, str(Path(__file__).resolve().parent))
from macho_inspector import MachOInspector
from macho_reports import write_reports

def main() -> int:
    parser = argparse.ArgumentParser(description="Inspect ARM64 Mach-O binary for CyPort-Android")
    parser.add_argument(
        "binary",
        nargs="?",
        type=Path,
        default=Path("work/cp2077_bin/payload/Cyberpunk2077.app/Contents/MacOS/Cyberpunk2077"),
        help="Path to Mach-O binary",
    )
    parser.add_argument("--docs", type=Path, default=Path("docs"), help="Output docs directory")
    parser.add_argument(
        "--json-out",
        type=Path,
        default=Path("work/inspect_report.json"),
        help="Output JSON report path",
    )
    args = parser.parse_args()

    if not args.binary.exists():
        print(f"ERROR: binary not found: {args.binary}", file=sys.stderr)
        return 1

    app_plist = None
    plist_path = args.binary.parent.parent / "Info.plist"
    if plist_path.exists():
        with plist_path.open("rb") as pf:
            app_plist = plistlib.load(pf)

    inspector = MachOInspector(args.binary)
    inspector.parse()
    write_reports(inspector, args.docs, app_plist)

    args.json_out.parent.mkdir(parents=True, exist_ok=True)
    args.json_out.write_text(json.dumps(inspector.to_dict(), indent=2), encoding="utf-8")

    print(f"Inspected: {args.binary}")
    print(f"  Dylibs:  {len(inspector.dylibs)}")
    print(f"  Imports: {len(inspector.imports)}")
    print(f"  ObjC external classrefs: {len(inspector.objc_info['external_classrefs'])}")
    print(f"  ObjC selrefs:            {len(inspector.objc_info['selrefs'])}")
    print(f"  Metal selectors:         {len(inspector.metal_info['metal_selectors'])}")
    print(f"  Embedded MTLB hits:      {inspector.metal_info['embedded_mtlb_total']}")
    print(f"Reports written to {args.docs}/ and {args.json_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
