#!/usr/bin/env python3
"""Protocol smoke test for tools/mcp/whale_mcp.py (no third-party packages)."""

from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SERVER = ROOT / "tools" / "mcp" / "whale_mcp.py"
MISSING = object()


class StrictEnv:
    """RAII toggle for WHALE_MCP_STRICT_ARGUMENTS (always restores the prior value)."""

    def __init__(self, value: str | None) -> None:
        self.value = value
        self.previous: str | None = None

    def __enter__(self) -> "StrictEnv":
        self.previous = os.environ.get("WHALE_MCP_STRICT_ARGUMENTS")
        if self.value is None:
            os.environ.pop("WHALE_MCP_STRICT_ARGUMENTS", None)
        else:
            os.environ["WHALE_MCP_STRICT_ARGUMENTS"] = self.value
        return self

    def __exit__(self, *_exc: object) -> bool:
        if self.previous is None:
            os.environ.pop("WHALE_MCP_STRICT_ARGUMENTS", None)
        else:
            os.environ["WHALE_MCP_STRICT_ARGUMENTS"] = self.previous
        return False


def _load_server():
    spec = importlib.util.spec_from_file_location("whale_mcp_selftest_server", SERVER)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def call_with_arguments(server, arguments=MISSING, name: str = "repo_status", request_id: int = 100) -> dict:
    params = {"name": name}
    if arguments is not MISSING:
        params["arguments"] = arguments
    response = server.handle(
        {"jsonrpc": "2.0", "id": request_id, "method": "tools/call", "params": params}
    )
    assert response is not None and "result" in response, response
    return response["result"]


def check_strict_arguments() -> None:
    """Seven cases for the opt-in malformed-arguments gate (in-process, stubbed handler)."""
    server = _load_server()
    entry = server.TOOLS["repo_status"]
    original_handler = entry["handler"]
    calls: list[object] = []

    def stub(arguments):
        calls.append(arguments)
        return server._text("stub called")

    entry["handler"] = stub
    try:
        # (1) baseline: absent and {} both normalize to {}; handler runs.
        with StrictEnv("1"):
            for arguments in (MISSING, {}):
                result = call_with_arguments(server, arguments)
                assert not result.get("isError", False), result
            assert calls == [{}, {}], calls
            calls.clear()

            # (2) empty and whitespace-only text normalize to {}.
            for arguments in ("  ", ""):
                result = call_with_arguments(server, arguments)
                assert not result.get("isError", False), result
            assert calls == [{}, {}], calls
            calls.clear()

            # (3) unparseable text: zero handler calls, tool name and raw input echoed.
            for raw in ("not json", '{"x":"'):
                result = call_with_arguments(server, raw)
                assert result.get("isError") is True, result
                message = result["content"][0]["text"]
                assert "repo_status" in message and raw in message, message
            assert calls == [], calls

            # (4) valid JSON but wrong type (text and native list): zero handler calls.
            for arguments in ("[1,2]", [1, 2]):
                result = call_with_arguments(server, arguments)
                assert result.get("isError") is True, result
                assert "valid JSON object" in result["content"][0]["text"], result
            assert calls == [], calls

            # (5) valid object passes through unchanged.
            valid = {"query": "renderer", "limit": 3}
            result = call_with_arguments(server, valid)
            assert not result.get("isError", False), result
            assert calls == [valid], calls
            calls.clear()

        # (6) gate OFF: malformed values reach the handler unchanged, one call each.
        with StrictEnv("0"):
            for arguments in ("not json", "[1,2]", [1, 2], "   ", {}):
                result = call_with_arguments(server, arguments)
                assert not result.get("isError", False), result
            assert calls == ["not json", "[1,2]", [1, 2], "   ", {}], calls
            calls.clear()
        with StrictEnv(None):
            result = call_with_arguments(server, "not json")
            assert not result.get("isError", False), result
            assert calls == ["not json"], calls
            calls.clear()

        # (7) cross-host parity: sibling guard intact and byte-identical to HEAD.
        sibling = ROOT / "tools" / "mcp" / "whale_game_mcp.py"
        source = sibling.read_text(encoding="utf-8")
        assert "if not isinstance(arguments, dict):" in source, "sibling dict guard missing"
        head = subprocess.run(
            ["git", "show", "HEAD:tools/mcp/whale_game_mcp.py"],
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        if head.returncode == 0:
            assert head.stdout.replace(b"\r\n", b"\n") == sibling.read_bytes().replace(b"\r\n", b"\n"), (
                "whale_game_mcp.py must remain untouched by this port"
            )
    finally:
        entry["handler"] = original_handler


def main() -> int:
    check_strict_arguments()
    process = subprocess.Popen(
        [sys.executable, str(SERVER)],
        cwd=ROOT,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
    )
    assert process.stdin is not None and process.stdout is not None

    def send(request: dict) -> dict:
        process.stdin.write(json.dumps(request) + "\n")
        process.stdin.flush()
        line = process.stdout.readline()
        if not line:
            raise RuntimeError("server closed stdout")
        return json.loads(line)

    init = send(
        {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "selftest"}},
        }
    )
    assert init["result"]["serverInfo"]["name"] == "whale"

    listed = send({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
    names = {tool["name"] for tool in listed["result"]["tools"]}
    expected = {"repo_status", "build", "tests", "capture", "docs_search", "bench_latest", "log_tail"}
    assert expected <= names, names

    status = send(
        {"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "repo_status", "arguments": {}}}
    )
    assert not status["result"].get("isError", False)
    assert "branch=" in status["result"]["content"][0]["text"]

    docs = send(
        {
            "jsonrpc": "2.0",
            "id": 4,
            "method": "tools/call",
            "params": {"name": "docs_search", "arguments": {"query": "renderer", "limit": 3}},
        }
    )
    assert not docs["result"].get("isError", False)
    # The documentation set now lives in the whale-website repository, so the tool
    # answers from there when that repo is checked out beside this one (and reports
    # where the docs are otherwise). Either way it must answer rather than error.
    text = docs["result"]["content"][0].get("text")
    assert text, docs
    # Two correct answers, because the CI checks out only this repository: a real hit
    # from the sibling whale-website checkout, or the pointer that says the set lives
    # there. Asserting on a real hit only made the self-test fail on every run that
    # has no docs/ beside it - which is every CI run, and none of the developers'
    # setups that copy the repo alone.
    assert ("renderer" in text) or ("documentation lives in the whale-website repository" in text), docs

    blocked = send(
        {
            "jsonrpc": "2.0",
            "id": 5,
            "method": "tools/call",
            "params": {"name": "log_tail", "arguments": {"path": "C:/Windows/win.ini", "lines": 1}},
        }
    )
    assert blocked["result"].get("isError", False), blocked

    process.stdin.close()
    process.wait(timeout=10)
    print("PASS: strict arguments (7 cases), initialize, tools/list, repo_status, docs_search, log_tail containment")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
