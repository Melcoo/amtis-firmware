"""Bounded SDK header grep across Arduino-ESP32 and ESP32-S3 IDF headers (< 3 KB, <= 30 matches).

Usage:
    python scripts/sdk_grep.py <regex_pattern> <relative_subdir_or_file>
Examples:
    python scripts/sdk_grep.py "setCACert" libraries/NetworkClientSecure/src/NetworkClientSecure.h
    python scripts/sdk_grep.py "esp_task_wdt_" esp_system/include/esp_task_wdt.h
"""

from __future__ import annotations

import os
import re
import sys
from pathlib import Path

DEFAULT_CORE = Path(os.environ.get("PLATFORMIO_CORE_DIR", str(Path.home() / ".platformio"))) / "packages"
SDK_ROOTS = [
    Path(os.environ.get("AMTIS_ARDUINO_SDK", str(DEFAULT_CORE / "framework-arduinoespressif32"))).resolve(),
    Path(os.environ.get("AMTIS_IDF_SDK", str(DEFAULT_CORE / "framework-arduinoespressif32-esp32s3-libs" / "include"))).resolve(),
]

MAX_MATCHES = 30
MAX_LINE_CHARS = 160
MAX_BYTES = 3000
ALLOWED_EXTS = {".h", ".hpp", ".c", ".cpp", ".inc"}


def clip(text: str) -> str:
    text = text.strip()
    return text if len(text) <= MAX_LINE_CHARS else text[: MAX_LINE_CHARS - 3] + "..."


def resolve_target(rel_target: str) -> tuple[Path, Path] | None:
    for root in SDK_ROOTS:
        if not root.exists():
            continue
        candidate = (root / rel_target).resolve()
        try:
            candidate.relative_to(root)
        except ValueError:
            continue
        if candidate.exists():
            return root, candidate
    return None


def main() -> int:
    if len(sys.argv) != 3:
        print("Usage: python scripts/sdk_grep.py <regex_pattern> <relative_subdir_or_file>", file=sys.stderr)
        return 2

    pattern_str, rel_target = sys.argv[1], sys.argv[2].strip()
    if not rel_target or rel_target in (".", "/", "\\"):
        print("Refusing whole-SDK scan; specify a concrete subdir or header file.", file=sys.stderr)
        return 2

    if ".." in Path(rel_target).parts:
        print("Path traversal is not allowed.", file=sys.stderr)
        return 2

    resolved = resolve_target(rel_target)
    if resolved is None:
        print(f"Not found under Arduino/IDF SDK roots: {rel_target}", file=sys.stderr)
        return 1
    sdk_root, target = resolved

    try:
        regex = re.compile(pattern_str)
    except re.error as exc:
        print(f"Invalid regex: {exc}", file=sys.stderr)
        return 2

    files = [target] if target.is_file() else [
        p for p in sorted(target.rglob("*")) if p.is_file() and p.suffix.lower() in ALLOWED_EXTS
    ]

    matches: list[str] = []
    total_matches = 0

    for fp in files:
        rel = fp.relative_to(sdk_root).as_posix()
        try:
            with fp.open("r", encoding="utf-8", errors="replace") as f:
                for lineno, line in enumerate(f, start=1):
                    if regex.search(line):
                        total_matches += 1
                        if len(matches) < MAX_MATCHES:
                            matches.append(f"{rel}:{lineno}: {clip(line)}")
        except OSError:
            continue

    header = f"SDK_GREP /{pattern_str}/ in {rel_target} -> {total_matches} match(es)"
    lines = [header]
    if total_matches > MAX_MATCHES:
        lines.append(f"(showing first {MAX_MATCHES}; narrow subdir/pattern if needed)")
    lines.extend(matches)

    out_bytes = 0
    final_lines: list[str] = []
    for line in lines:
        b = len(line.encode("utf-8")) + 1
        if out_bytes + b > MAX_BYTES - 48:
            final_lines.append("... (truncated at 3 KB cap)")
            break
        final_lines.append(line)
        out_bytes += b

    print("\n".join(final_lines))
    return 0 if total_matches > 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
