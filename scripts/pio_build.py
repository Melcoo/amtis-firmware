"""Bounded PlatformIO build/test runner capping stdout to <= 60 lines / < 4 KB.

Full PlatformIO output is saved to `.pio/logs/<env>.log` (gitignored).
Usage:
    python scripts/pio_build.py <env> [--test]
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_PIO_CORE = Path(os.environ.get("PLATFORMIO_CORE_DIR", str(Path.home() / ".platformio")))
PIO_EXE_CANDIDATES = [
    Path.home() / ".platformio" / "penv" / "Scripts" / "pio.exe",
    Path.home() / ".platformio" / "penv" / "bin" / "pio",
]

MAX_LINES = 60
MAX_BYTES = 4000
MAX_DIAG_LINES = 40
MAX_LINE_CHARS = 160

DIAG_RE = re.compile(
    r"(?:^|:\s*)(?:fatal error|error|warning|#error|#warning)\b|^Error:|^FAIL\b",
    re.IGNORECASE,
)
SUMMARY_RE = re.compile(
    r"(?:^RAM:|^Flash:|===+\s+\[?(?:PASSED|FAILED|SUCCEEDED|ERROR)|test cases:|0 failed|Failures\b|^SUCCESS\b|^FAILED\b)",
    re.IGNORECASE,
)


def find_pio() -> str:
    for cand in PIO_EXE_CANDIDATES:
        if cand.is_file():
            return str(cand)
    found = shutil.which("pio") or shutil.which("pio.exe")
    if found:
        return found
    raise FileNotFoundError("Could not locate pio.exe")


def clip(text: str, limit: int = MAX_LINE_CHARS) -> str:
    text = text.rstrip("\r\n")
    return text if len(text) <= limit else text[: limit - 3] + "..."


def main() -> int:
    args = sys.argv[1:]
    if not args or args[0].startswith("-"):
        print("Usage: python scripts/pio_build.py <env> [--test]", file=sys.stderr)
        return 2

    env_name = args[0]
    if not re.fullmatch(r"[A-Za-z0-9_-]+", env_name):
        print(f"Invalid env name: {env_name}", file=sys.stderr)
        return 2

    is_test = "--test" in args[1:]
    extra = [a for a in args[1:] if a != "--test"]
    if extra:
        print(f"Unsupported arguments: {' '.join(extra)}", file=sys.stderr)
        return 2

    pio_bin = find_pio()
    env = os.environ.copy()
    if not env.get("PLATFORMIO_CORE_DIR") and DEFAULT_PIO_CORE.is_dir():
        env["PLATFORMIO_CORE_DIR"] = str(DEFAULT_PIO_CORE)

    subcmd = ["test", "-e", env_name] if is_test else ["run", "-e", env_name]
    cmd = [pio_bin, *subcmd]

    log_dir = ROOT / ".pio" / "logs"
    log_dir.mkdir(parents=True, exist_ok=True)
    log_path = log_dir / f"{env_name}.log"

    proc = subprocess.run(
        cmd,
        cwd=str(ROOT),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    raw = proc.stdout or ""
    log_path.write_text(raw, encoding="utf-8")

    lines = raw.splitlines()
    diag_seen: set[str] = set()
    diags: list[str] = []
    summaries: list[str] = []

    for line in lines:
        stripped = line.strip()
        if not stripped:
            continue
        if SUMMARY_RE.search(stripped):
            summaries.append(clip(stripped))
        elif DIAG_RE.search(stripped):
            norm = clip(stripped)
            if norm not in diag_seen:
                diag_seen.add(norm)
                diags.append(norm)

    out: list[str] = [
        f"CMD: {' '.join(subcmd)} | EXIT: {proc.returncode} | LOG: {log_path.relative_to(ROOT).as_posix()} ({len(lines)} lines)"
    ]

    if diags:
        out.append(f"DIAGNOSTICS (unique={len(diags)}, showing {min(len(diags), MAX_DIAG_LINES)}):")
        out.extend(diags[:MAX_DIAG_LINES])
    else:
        out.append("DIAGNOSTICS: 0 compiler errors/warnings matched")

    if summaries:
        out.append("SUMMARY:")
        out.extend(summaries[-12:])
    elif proc.returncode != 0:
        out.append("TAIL:")
        out.extend(clip(l) for l in lines[-12:] if l.strip())

    # Enforce strict <= 60 lines and < 4 KB cap
    final_lines = out[:MAX_LINES]
    rendered = "\n".join(final_lines)
    if len(rendered.encode("utf-8")) > MAX_BYTES:
        trimmed: list[str] = []
        used = 0
        for line in final_lines:
            b = len(line.encode("utf-8")) + 1
            if used + b > MAX_BYTES - 40:
                trimmed.append("... (truncated to 4 KB cap; inspect .pio/logs/)")
                break
            trimmed.append(line)
            used += b
        rendered = "\n".join(trimmed)

    print(rendered)
    return proc.returncode


if __name__ == "__main__":
    raise SystemExit(main())
