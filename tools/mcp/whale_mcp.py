#!/usr/bin/env python3
"""Local MCP server for whale development.

The server exposes a small, fixed set of repository tools over the MCP stdio
transport (newline-delimited JSON-RPC 2.0). It deliberately does not offer an
arbitrary shell: every tool maps to a fixed command or a read-only file query,
so an AI client can build, test, capture, read logs and search docs without
turning the repository into a remote shell.

Run:
    python tools/mcp/whale_mcp.py

Configure OpenCode with the `whale` server in opencode.jsonc (see docs/mcp.md).
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build" / "windows-x64"
PROTOCOL_VERSION = "2024-11-05"
TARGETS = {"whale_tests", "whale_pbr", "whale_editor", "whale_game", "whale_cook", "whale_pak"}
CAPTURE_MODES = {"default", "courtyard", "toon", "deferred", "style-anime", "style-realistic", "glint"}
FILTER_RE = re.compile(r"^[A-Za-z0-9_.\- ]{0,64}$")


def _text(value: str) -> dict[str, Any]:
    return {"content": [{"type": "text", "text": value}]}


def _error(message: str) -> dict[str, Any]:
    return {"content": [{"type": "text", "text": message}], "isError": True}


def _run(args: list[str], timeout: int = 900) -> tuple[int, str]:
    try:
        completed = subprocess.run(
            args,
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
        return completed.returncode, completed.stdout
    except subprocess.TimeoutExpired as exc:
        output = exc.stdout or ""
        if isinstance(output, bytes):
            output = output.decode("utf-8", "replace")
        return 124, output + f"\nMCP: command timed out after {timeout}s"


def _tail(text: str, lines: int = 80) -> str:
    rows = text.splitlines()
    return "\n".join(rows[-lines:])


def _png_size(path: Path) -> tuple[int, int] | None:
    try:
        data = path.read_bytes()[:24]
    except OSError:
        return None
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    return int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")


def repo_status(_: dict[str, Any]) -> dict[str, Any]:
    code, status = _run(["git", "status", "--short"], timeout=30)
    if code != 0:
        return _error(status)
    code, log = _run(["git", "log", "-5", "--format=%h %cI %s"], timeout=30)
    if code != 0:
        return _error(log)
    branch = _run(["git", "rev-parse", "--abbrev-ref", "HEAD"], timeout=30)[1].strip()
    ahead = _run(["git", "rev-list", "--count", "origin/main..HEAD"], timeout=30)[1].strip()
    return _text(
        f"branch={branch} ahead={ahead}\n"
        f"status:\n{status.strip() or '(clean)'}\n"
        f"recent:\n{log.strip()}"
    )


def build(args: dict[str, Any]) -> dict[str, Any]:
    target = str(args.get("target", "whale_tests"))
    if target not in TARGETS:
        return _error(f"target must be one of {sorted(TARGETS)}")
    lane = str(args.get("lane", "mcp"))[:32]
    if not re.fullmatch(r"[A-Za-z0-9_-]+", lane):
        return _error("lane must be letters, digits, _ or -")
    configure = bool(args.get("configure", False))
    command = [
        "powershell",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        str(ROOT / "scripts" / "build-with-lock.ps1"),
        "-Lane",
        lane,
        "-Priority",
        "normal",
        "-Parallel",
        "2",
        "-Target",
        target,
    ]
    if configure:
        command.append("-Configure")
    code, output = _run(command, timeout=1800)
    return _text(f"exit={code}\n{_tail(output)}")


def tests(args: dict[str, Any]) -> dict[str, Any]:
    test_filter = str(args.get("filter", ""))
    if not FILTER_RE.fullmatch(test_filter):
        return _error("filter must be 0-64 chars of letters, digits, _ . - or space")
    executable = BUILD / "bin" / "whale_tests.exe"
    if not executable.exists():
        return _error(f"missing {executable}; run build first")
    command = [str(executable)]
    if test_filter:
        command += ["--filter", test_filter]
    code, output = _run(command, timeout=900)
    return _text(f"exit={code}\n{_tail(output, 60)}")


def capture(args: dict[str, Any]) -> dict[str, Any]:
    mode = str(args.get("mode", "courtyard"))
    if mode not in CAPTURE_MODES:
        return _error(f"mode must be one of {sorted(CAPTURE_MODES)}")
    frames = int(args.get("frames", 30))
    frames = max(1, min(frames, 600))
    output = Path(tempfile.gettempdir()) / "whale-mcp" / f"capture-{mode}-{frames}.png"
    output.parent.mkdir(parents=True, exist_ok=True)
    command = [
        str(BUILD / "bin" / "whale_pbr.exe"),
        "--headless",
        "--deterministic",
        "--width",
        "1280",
        "--height",
        "720",
        "--frames",
        str(frames),
        "--dump-frame",
        str(output),
    ]
    if mode == "courtyard":
        command += ["--courtyard"]
    elif mode == "toon":
        command += ["--toon"]
    elif mode == "deferred":
        command += ["--deferred"]
    elif mode == "style-anime":
        command += ["--style", "anime"]
    elif mode == "style-realistic":
        command += ["--style", "realistic"]
    elif mode == "glint":
        command += ["--glint"]
    code, log = _run(command, timeout=600)
    if code != 0 or not output.exists():
        return _error(f"capture failed (exit {code})\n{_tail(log, 40)}")
    size = output.stat().st_size
    dimensions = _png_size(output)
    dims = f"{dimensions[0]}x{dimensions[1]}" if dimensions else "unknown"
    return _text(f"captured={output}\nsize={size} bytes\ndimensions={dims}\nexit=0")


def docs_search(args: dict[str, Any]) -> dict[str, Any]:
    query = str(args.get("query", "")).strip()
    if len(query) < 2 or len(query) > 80:
        return _error("query must be 2-80 characters")
    limit = max(1, min(int(args.get("limit", 12)), 50))
    needle = query.lower()
    hits: list[str] = []
    # The documentation set moved out of the engine repository into the
    # whale-website repository. Search it in place when that repo is checked out
    # beside this one, so the tool keeps answering the same way; otherwise report
    # where the docs went rather than an empty result that reads like "no match".
    docs_root = ROOT / "docs"
    if not docs_root.is_dir():
        sibling = ROOT.parent / "whale-website" / "docs"
        if sibling.is_dir():
            docs_root = sibling
        else:
            return _text(
                "no docs/ directory in this repository; the documentation "
                "lives in the whale-website repository"
            )
    for path in sorted(docs_root.rglob("*.md")):
        try:
            rows = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        relative = path.relative_to(docs_root).as_posix()
        for number, row in enumerate(rows, 1):
            if needle in row.lower():
                hits.append(f"{relative}:{number}: {row.strip()[:200]}")
                if len(hits) >= limit:
                    return _text("\n".join(hits))
    return _text("\n".join(hits) if hits else "no matches")


def bench_latest(_: dict[str, Any]) -> dict[str, Any]:
    folder = ROOT / "docs" / "bench"
    if not folder.is_dir():
        sibling = ROOT.parent / "whale-website" / "docs" / "bench"
        if sibling.is_dir():
            folder = sibling
    if not folder.is_dir():
        return _text("no docs/bench directory")
    files = sorted(folder.glob("*.json"), key=lambda p: p.stat().st_mtime, reverse=True)
    if not files:
        return _text("no bench JSON files")
    path = files[0]
    try:
        payload = path.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        return _error(str(exc))
    return _text(f"{path.relative_to(ROOT).as_posix()} ({len(payload)} bytes)\n{payload[:12000]}")


def log_tail(args: dict[str, Any]) -> dict[str, Any]:
    raw = str(args.get("path", ""))
    lines = max(1, min(int(args.get("lines", 80)), 200))
    candidate = Path(raw)
    if not candidate.is_absolute():
        candidate = ROOT / candidate
    resolved = candidate.resolve()
    allowed_roots = [ROOT / "build", Path(tempfile.gettempdir())]
    if not any(resolved == root or root in resolved.parents for root in allowed_roots):
        return _error("path must be under build/ or the system temp directory")
    if not resolved.is_file():
        return _error(f"not a file: {resolved}")
    try:
        text = resolved.read_text(encoding="utf-8", errors="replace")
    except OSError as exc:
        return _error(str(exc))
    return _text(f"{resolved}\n{_tail(text, lines)}")


TOOLS = {
    "repo_status": {
        "description": "Git branch, ahead count, short status and the last five commits.",
        "inputSchema": {"type": "object", "properties": {}},
        "handler": repo_status,
    },
    "build": {
        "description": "Build one fixed target through scripts/build-with-lock.ps1.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "target": {"type": "string", "enum": sorted(TARGETS)},
                "lane": {"type": "string", "maxLength": 32},
                "configure": {"type": "boolean"},
            },
        },
        "handler": build,
    },
    "tests": {
        "description": "Run whale_tests, optionally filtered, and return the tail.",
        "inputSchema": {
            "type": "object",
            "properties": {"filter": {"type": "string", "maxLength": 64}},
        },
        "handler": tests,
    },
    "capture": {
        "description": "Render a deterministic 1280x720 sample capture into the temp directory.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "mode": {"type": "string", "enum": sorted(CAPTURE_MODES)},
                "frames": {"type": "integer", "minimum": 1, "maximum": 600},
            },
        },
        "handler": capture,
    },
    "docs_search": {
        "description": "Case-insensitive search over docs/*.md with file:line hits.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "query": {"type": "string", "minLength": 2, "maxLength": 80},
                "limit": {"type": "integer", "minimum": 1, "maximum": 50},
            },
            "required": ["query"],
        },
        "handler": docs_search,
    },
    "bench_latest": {
        "description": "Return the newest JSON under docs/bench.",
        "inputSchema": {"type": "object", "properties": {}},
        "handler": bench_latest,
    },
    "log_tail": {
        "description": "Tail a log under build/ or the temp directory.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "lines": {"type": "integer", "minimum": 1, "maximum": 200},
            },
            "required": ["path"],
        },
        "handler": log_tail,
    },
}


# Opt-in guard for malformed tool-call arguments. Default OFF: an unset or
# non-truthy WHALE_MCP_STRICT_ARGUMENTS keeps today's exact behaviour and wire
# format (arguments = params.get("arguments") or {}, raw values reach handlers).
STRICT_ARGUMENTS_ENV = "WHALE_MCP_STRICT_ARGUMENTS"


def _strict_arguments_enabled() -> bool:
    return os.getenv(STRICT_ARGUMENTS_ENV, "").strip().lower() in {"1", "true", "yes", "on"}


# rejects malformed JSON tool-call arguments

# The check is unconditional in engines that validate arguments strictly, whereas
# Whale opts in via the env var above so default-off behaviour stays byte-identical. The sibling
# tools/mcp/whale_game_mcp.py already checks isinstance(arguments, dict) at its
# tools/call seam and is intentionally untouched.
def _prepare_arguments(name: str, raw: Any) -> tuple[dict[str, Any], str | None]:
    """Return (arguments, None), or (_, error) if the arguments are malformed.

    Absent/None/empty/whitespace-only text still normalizes to {}. Text that
    cannot be parsed, or that parses to a non-object, yields an error that the
    caller must return before invoking any handler (no side effects).
    """
    if raw is None:
        return {}, None
    if isinstance(raw, dict):
        return raw, None
    if isinstance(raw, str):
        if not raw.strip():
            return {}, None
        try:
            decoded = json.loads(raw)
        except ValueError as exc:  # JSONDecodeError is a ValueError subclass
            return {}, f"tool {name!r}: malformed JSON arguments (raw input: {raw!r}): {exc}"
        if not isinstance(decoded, dict):
            return {}, (
                f"tool {name!r}: arguments must be a valid JSON object, "
                f"got {type(decoded).__name__} (raw input: {raw!r})"
            )
        return decoded, None
    return {}, (
        f"tool {name!r}: arguments must be a valid JSON object, "
        f"got {type(raw).__name__} (raw input: {raw!r})"
    )


def call_tool(name: str, arguments: dict[str, Any]) -> dict[str, Any]:
    entry = TOOLS.get(name)
    if entry is None:
        return _error(f"unknown tool: {name}")
    return entry["handler"](arguments)


def handle(request: dict[str, Any]) -> dict[str, Any] | None:
    method = request.get("method")
    request_id = request.get("id")
    if method is None:
        return None
    if method == "initialize":
        return {
            "jsonrpc": "2.0",
            "id": request_id,
            "result": {
                "protocolVersion": PROTOCOL_VERSION,
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "whale", "version": "1.0.0"},
                "instructions": (
                    "whale development tools. Build/test/capture run fixed commands; "
                    "nothing here opens an arbitrary shell. resources/ is read-only."
                ),
            },
        }
    if method == "notifications/initialized":
        return None
    if method == "ping":
        return {"jsonrpc": "2.0", "id": request_id, "result": {}}
    if method == "tools/list":
        return {
            "jsonrpc": "2.0",
            "id": request_id,
            "result": {
                "tools": [
                    {"name": name, "description": entry["description"], "inputSchema": entry["inputSchema"]}
                    for name, entry in TOOLS.items()
                ]
            },
        }
    if method == "resources/list":
        return {"jsonrpc": "2.0", "id": request_id, "result": {"resources": []}}
    if method == "tools/call":
        params = request.get("params") or {}
        name = params.get("name", "")
        raw_arguments = params.get("arguments")
        if _strict_arguments_enabled():
            arguments, error = _prepare_arguments(name, raw_arguments)
            if error is not None:
                return {"jsonrpc": "2.0", "id": request_id, "result": _error(error)}
        else:
            arguments = raw_arguments or {}
        try:
            result = call_tool(name, arguments)
        except Exception as exc:  # keep the server alive; report the failure as a tool error
            result = _error(f"{type(exc).__name__}: {exc}")
        return {"jsonrpc": "2.0", "id": request_id, "result": result}
    return {
        "jsonrpc": "2.0",
        "id": request_id,
        "error": {"code": -32601, "message": f"method not found: {method}"},
    }


def main() -> int:
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            request = json.loads(line)
        except json.JSONDecodeError as exc:
            response = {
                "jsonrpc": "2.0",
                "id": None,
                "error": {"code": -32700, "message": f"parse error: {exc}"},
            }
        else:
            response = handle(request)
        if response is not None:
            sys.stdout.write(json.dumps(response, separators=(",", ":")) + "\n")
            sys.stdout.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
