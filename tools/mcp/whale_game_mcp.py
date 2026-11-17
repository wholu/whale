#!/usr/bin/env python3
"""MCP stdio adapter for the whale game scene automation endpoint.

The adapter opens one short-lived loopback TCP connection per tool call. It never
runs a shell and never reads project files directly: every scene and asset
operation goes through the JSON-RPC endpoint, which enforces the project-root
containment, token, read-only asset tree, and write flag.
"""

from __future__ import annotations

import argparse
import itertools
import json
import os
import socket
import sys
import urllib.parse
from typing import Any

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 47831
DEFAULT_TIMEOUT = 5.0
MAX_RESPONSE_BYTES = 8 * 1024 * 1024
PROTOCOL_VERSION = "2024-11-05"


class EndpointError(Exception):
    def __init__(self, code: str, message: str, data: Any = None) -> None:
        super().__init__(message)
        self.code = code
        self.message = message
        self.data = data or {}

    def as_dict(self) -> dict[str, Any]:
        result = {"code": self.code, "message": self.message}
        if self.data:
            result["data"] = self.data
        return result


class Endpoint:
    def __init__(
        self,
        host: str,
        port: int,
        token: str,
        timeout: float = DEFAULT_TIMEOUT,
        project: str | None = None,
    ) -> None:
        self.host = host
        self.port = port
        self.token = token
        self.timeout = timeout
        self.project = project
        self._ids = itertools.count(1)

    def call(self, method: str, params: dict[str, Any] | None = None) -> Any:
        request = {
            "jsonrpc": "2.0",
            "id": next(self._ids),
            "method": method,
            "params": params or {},
            "token": self.token,
        }
        payload = json.dumps(request, separators=(",", ":")).encode("utf-8") + b"\n"
        try:
            with socket.create_connection((self.host, self.port), timeout=self.timeout) as sock:
                sock.settimeout(self.timeout)
                sock.sendall(payload)
                buffer = bytearray()
                while b"\n" not in buffer:
                    chunk = sock.recv(65536)
                    if not chunk:
                        raise EndpointError(
                            "connection_closed", "automation endpoint closed the connection"
                        )
                    buffer.extend(chunk)
                    if len(buffer) > MAX_RESPONSE_BYTES:
                        raise EndpointError(
                            "response_too_large",
                            "automation response exceeds the adapter limit",
                        )
        except OSError as exc:
            raise EndpointError(
                "connection_error",
                f"cannot reach {self.host}:{self.port}: {exc}",
            ) from exc

        line = bytes(buffer).split(b"\n", 1)[0]
        try:
            response = json.loads(line.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise EndpointError("invalid_response", f"endpoint returned invalid JSON: {exc}") from exc
        if not isinstance(response, dict):
            raise EndpointError("invalid_response", "endpoint returned a non-object response")
        error = response.get("error")
        if error is not None:
            data = error.get("data") if isinstance(error.get("data"), dict) else {}
            raise EndpointError(
                str(data.get("code", "rpc_error")),
                str(data.get("message", error.get("message", "automation error"))),
                data,
            )
        return response.get("result", {})


def _write_schema() -> dict[str, Any]:
    return {
        "revision": {"type": "integer", "minimum": 1},
        "dry_run": {"type": "boolean"},
    }


def _tool(
    name: str,
    description: str,
    properties: dict[str, Any],
    required: list[str] | None = None,
    write: bool = False,
) -> dict[str, Any]:
    merged = dict(properties)
    required_fields = list(required or [])
    if write:
        merged.update(_write_schema())
        if "revision" not in required_fields:
            required_fields.append("revision")
    schema: dict[str, Any] = {
        "type": "object",
        "properties": merged,
        "additionalProperties": False,
    }
    if required_fields:
        schema["required"] = required_fields
    return {"name": name, "description": description, "inputSchema": schema}


_TOOL_LIST = [
    _tool("scene_open", "Open an .whalescene file under the project root. This replaces the live document and requires the revision the caller read.", {
        "path": {"type": "string"},
        "force": {"type": "boolean", "description": "Discard unsaved changes."},
        "revision": {"type": "integer", "minimum": 1},
        "dry_run": {"type": "boolean"},
    }, ["path", "revision"]),
    _tool("scene_query", "Read the scene path, revision, dirty flag, and counts.", {}),
    _tool("scene_snapshot", "Read the full .whalescene JSON for the current or a retained revision.", {
        "revision": {"type": "integer", "minimum": 1},
    }),
    _tool("entity_list", "List entities with names, parents, transforms, and component names.", {
        "offset": {"type": "integer", "minimum": 0},
        "limit": {"type": "integer", "minimum": 0, "maximum": 10000},
    }),
    _tool("component_get", "Read one component or every component on an entity.", {
        "entity": {"type": "integer"},
        "component": {"type": "string"},
    }, ["entity"]),
    _tool("asset_list", "List assets under the project assets/ directory.", {
        "offset": {"type": "integer", "minimum": 0},
        "limit": {"type": "integer", "minimum": 0, "maximum": 10000},
        "kind": {"type": "string"},
    }),
    _tool("asset_search", "Search asset paths case-insensitively.", {
        "query": {"type": "string"},
        "limit": {"type": "integer", "minimum": 1, "maximum": 10000},
    }, ["query"]),
    _tool("asset_validate", "Validate an asset path and payload under the project root.", {
        "path": {"type": "string"},
    }, ["path"]),
    _tool("asset_read", "Read an asset payload for whale://assets/<id> resources.", {
        "path": {"type": "string"},
        "max_bytes": {"type": "integer", "minimum": 1},
    }, ["path"]),
    _tool("selection_get", "Read the editor selection.", {}),
    _tool("log_tail", "Read recent log lines.", {
        "lines": {"type": "integer", "minimum": 1, "maximum": 1000},
    }),
    _tool("revision", "Read the current monotonic scene revision.", {}),
    _tool("entity_create", "Create an entity with an optional transform and renderable.", {
        "name": {"type": "string"},
        "parent": {"type": "integer"},
        "position": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
        "rotation": {"type": "array", "items": {"type": "number"}, "minItems": 4, "maxItems": 4},
        "scale": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
        "mesh": {"type": "integer", "minimum": 0},
        "material": {"type": "integer", "minimum": 0},
    }, ["name"], write=True),
    _tool("entity_update", "Update an entity name, transform, or parent.", {
        "entity": {"type": "integer"},
        "name": {"type": "string"},
        "parent": {"type": "integer"},
        "position": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
        "rotation": {"type": "array", "items": {"type": "number"}, "minItems": 4, "maxItems": 4},
        "scale": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
    }, ["entity"], write=True),
    _tool("entity_delete", "Delete an entity and its subtree as one transaction.", {
        "entity": {"type": "integer"},
    }, ["entity"], write=True),
    _tool("component_set", "Set component fields with field-level validation.", {
        "entity": {"type": "integer"},
        "component": {"type": "string"},
        "value": {"type": "object"},
    }, ["entity", "component", "value"], write=True),
    _tool("material_assign", "Assign editor material fields and optionally a renderable material index.", {
        "entity": {"type": "integer"},
        "base_color": {"type": "array", "items": {"type": "number"}, "minItems": 4, "maxItems": 4},
        "metallic": {"type": "number"},
        "roughness": {"type": "number"},
        "emissive_strength": {"type": "number"},
        "flags": {"type": "integer", "minimum": 0},
        "renderable_material": {"type": "integer", "minimum": 0},
    }, ["entity"], write=True),
    _tool("light_create", "Create an entity with a LightComponent.", {
        "name": {"type": "string"},
        "parent": {"type": "integer"},
        "position": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
        "kind": {"type": "string", "enum": ["directional", "point", "spot"]},
        "color": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
        "intensity": {"type": "number"},
        "range": {"type": "number"},
        "inner_angle": {"type": "number"},
        "outer_angle": {"type": "number"},
        "cast_shadows": {"type": "boolean"},
        "enabled": {"type": "boolean"},
    }, [], write=True),
    _tool("light_update", "Update a LightComponent on an entity.", {
        "entity": {"type": "integer"},
        "kind": {"type": "string", "enum": ["directional", "point", "spot"]},
        "color": {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3},
        "intensity": {"type": "number"},
        "range": {"type": "number"},
        "inner_angle": {"type": "number"},
        "outer_angle": {"type": "number"},
        "cast_shadows": {"type": "boolean"},
        "enabled": {"type": "boolean"},
    }, ["entity"], write=True),
    _tool("selection_set", "Replace the editor selection as one undoable transaction.", {
        "entities": {"type": "array", "items": {"type": "integer"}},
        "active": {"type": "integer"},
    }, ["entities"], write=True),
    _tool("undo", "Undo the last transaction.", {}, write=True),
    _tool("redo", "Redo the last undone transaction.", {}, write=True),
    _tool("scene_save", "Atomically save the scene as .whalescene (temp file plus rename); refuses to overwrite a non-scene.", {
        "path": {"type": "string"},
    }, [], write=True),
    _tool("pie_state", "Read play-in-editor status and the last viewport capture.", {}),
    _tool("pie_play", "Start or resume play-in-editor.", {}, [], write=True),
    _tool("pie_pause", "Pause play-in-editor.", {}, [], write=True),
    _tool("pie_step", "Advance play-in-editor by one fixed tick and leave it paused.", {}, [], write=True),
    _tool("pie_stop", "Stop play-in-editor and restore the authored scene.", {}, [], write=True),
    _tool("pie_capture", "Queue a viewport PNG capture under the project root; poll pie_state or read whale://pie/capture.", {
        "path": {"type": "string", "description": "Project-relative .png path; defaults to captures/pie-<revision>.png."},
    }, [], write=True),
]

TOOL_METHODS = {
    "scene_open": "scene.open",
    "scene_query": "scene.query",
    "scene_snapshot": "scene.snapshot",
    "entity_list": "entity.list",
    "component_get": "component.get",
    "asset_list": "asset.list",
    "asset_search": "asset.search",
    "asset_validate": "asset.validate",
    "asset_read": "asset.read",
    "selection_get": "selection.get",
    "log_tail": "log.tail",
    "revision": "revision",
    "entity_create": "entity.create",
    "entity_update": "entity.update",
    "entity_delete": "entity.delete",
    "component_set": "component.set",
    "material_assign": "material.assign",
    "light_create": "light.create",
    "light_update": "light.update",
    "selection_set": "selection.set",
    "undo": "undo",
    "redo": "redo",
    "scene_save": "scene.save",
    "pie_state": "pie.state",
    "pie_play": "pie.play",
    "pie_pause": "pie.pause",
    "pie_step": "pie.step",
    "pie_stop": "pie.stop",
    "pie_capture": "pie.capture",
}


def _text_content(value: Any) -> list[dict[str, str]]:
    return [{"type": "text", "text": json.dumps(value, separators=(",", ":"), ensure_ascii=False)}]


def _mcp_error(code: int, message: str, data: Any = None) -> dict[str, Any]:
    error: dict[str, Any] = {"code": code, "message": message}
    if data is not None:
        error["data"] = data
    return {"jsonrpc": "2.0", "error": error}


def _tool_result(result: Any, is_error: bool = False) -> dict[str, Any]:
    response: dict[str, Any] = {
        "content": _text_content(result),
        "isError": is_error,
    }
    if not is_error and isinstance(result, (dict, list)):
        response["structuredContent"] = result
    return response


class McpServer:
    def __init__(self, endpoint: Endpoint) -> None:
        self.endpoint = endpoint

    def handle(self, message: dict[str, Any]) -> dict[str, Any] | None:
        method = message.get("method")
        request_id = message.get("id")
        is_notification = "id" not in message

        def reply(result: Any) -> dict[str, Any]:
            return {"jsonrpc": "2.0", "id": request_id, "result": result}

        def error(code: int, text: str, data: Any = None) -> dict[str, Any] | None:
            if is_notification:
                return None
            response = _mcp_error(code, text, data)
            response["id"] = request_id
            return response

        if not isinstance(method, str):
            return error(-32600, "method must be a string")
        if method == "initialize":
            requested = message.get("params", {}).get("protocolVersion")
            version = requested if isinstance(requested, str) and requested else PROTOCOL_VERSION
            return reply(
                {
                    "protocolVersion": version,
                    "capabilities": {"tools": {}, "resources": {}},
                    "serverInfo": {"name": "whale-game", "version": "1.0.0"},
                }
            )
        if method in ("notifications/initialized", "initialized"):
            return None
        if method == "ping":
            return reply({})
        if method == "shutdown":
            return reply({})
        if method == "tools/list":
            return reply({"tools": _TOOL_LIST})
        if method == "tools/call":
            params = message.get("params", {})
            if not isinstance(params, dict):
                return error(-32602, "tools/call params must be an object")
            name = params.get("name")
            arguments = params.get("arguments", {})
            if not isinstance(name, str) or name not in TOOL_METHODS:
                return error(-32602, f"unknown tool: {name!r}")
            if not isinstance(arguments, dict):
                return error(-32602, "tool arguments must be an object")
            try:
                result = self.endpoint.call(TOOL_METHODS[name], arguments)
            except EndpointError as exc:
                return reply(_tool_result(exc.as_dict(), is_error=True))
            return reply(_tool_result(result))
        if method == "resources/list":
            return reply(
                {
                    "resources": [
                        {
                            "uri": "whale://scene/current",
                            "name": "Current scene",
                            "description": "Full .whalescene JSON for the current revision.",
                            "mimeType": "application/json",
                        },
                        {
                            "uri": "whale://pie/state",
                            "name": "Play-in-editor state",
                            "description": "PIE status, play time, preview count, and capture state.",
                            "mimeType": "application/json",
                        },
                        {
                            "uri": "whale://pie/capture",
                            "name": "Last viewport capture",
                            "description": "PNG from the last completed pie_capture request.",
                            "mimeType": "image/png",
                        },
                    ]
                }
            )
        if method == "resources/templates/list":
            return reply(
                {
                    "resourceTemplates": [
                        {
                            "uriTemplate": "whale://scene/{revision}",
                            "name": "Scene revision",
                            "description": "A scene snapshot retained by the endpoint.",
                            "mimeType": "application/json",
                        },
                        {
                            "uriTemplate": "whale://assets/{id}",
                            "name": "Asset payload",
                            "description": "Read-only asset under the project assets/ directory.",
                        },
                    ]
                }
            )
        if method == "resources/read":
            params = message.get("params", {})
            uri = params.get("uri") if isinstance(params, dict) else None
            if not isinstance(uri, str):
                return error(-32602, "resources/read requires a uri")
            try:
                return reply(self.read_resource(uri))
            except EndpointError as exc:
                return error(-32000, exc.message, exc.as_dict())
        return error(-32601, f"unknown method: {method}")

    def read_resource(self, uri: str) -> dict[str, Any]:
        if uri == "whale://scene/current":
            result = self.endpoint.call("scene.snapshot", {})
            snapshot = result.get("snapshot", result)
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "application/json",
                        "text": json.dumps(snapshot, indent=2, ensure_ascii=False),
                    }
                ]
            }
        if uri.startswith("whale://scene/"):
            revision_text = uri[len("whale://scene/") :]
            if revision_text == "current":
                return self.read_resource("whale://scene/current")
            try:
                revision = int(revision_text)
            except ValueError as exc:
                raise EndpointError("invalid_uri", "scene revision must be an integer") from exc
            result = self.endpoint.call("scene.snapshot", {"revision": revision})
            snapshot = result.get("snapshot", result)
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "application/json",
                        "text": json.dumps(snapshot, indent=2, ensure_ascii=False),
                    }
                ]
            }
        if uri == "whale://pie/state":
            state = self.endpoint.call("pie.state", {})
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "application/json",
                        "text": json.dumps(state, indent=2, ensure_ascii=False),
                    }
                ]
            }
        if uri == "whale://pie/capture":
            result = self.endpoint.call("pie.capture.read", {})
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "image/png",
                        "blob": result.get("data", ""),
                    }
                ]
            }
        if uri.startswith("whale://assets/"):
            encoded = uri[len("whale://assets/") :]
            path = urllib.parse.unquote(encoded)
            result = self.endpoint.call("asset.read", {"path": path})
            mime_type = _mime_type(result.get("kind", ""), path)
            if result.get("encoding") == "utf8":
                return {
                    "contents": [
                        {"uri": uri, "mimeType": mime_type, "text": result.get("data", "")}
                    ]
                }
            return {
                "contents": [
                    {"uri": uri, "mimeType": mime_type, "blob": result.get("data", "")}
                ]
            }
        raise EndpointError("unknown_resource", f"unknown resource URI: {uri}")


def _mime_type(kind: str, path: str) -> str:
    lower = path.lower()
    if lower.endswith(".json") or lower.endswith(".whalescene"):
        return "application/json"
    if lower.endswith(".gltf"):
        return "model/gltf+json"
    if lower.endswith(".png"):
        return "image/png"
    if lower.endswith((".jpg", ".jpeg")):
        return "image/jpeg"
    if lower.endswith(".md"):
        return "text/markdown"
    if lower.endswith(".txt"):
        return "text/plain"
    if kind in ("Mesh", "Image"):
        return "application/octet-stream"
    return "application/octet-stream"


def run_stdio(server: McpServer) -> int:
    for raw in sys.stdin:
        line = raw.strip()
        if not line:
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError as exc:
            print(json.dumps(_mcp_error(-32700, f"parse error: {exc}")), flush=True)
            continue
        if not isinstance(message, dict):
            print(json.dumps(_mcp_error(-32600, "request must be an object")), flush=True)
            continue
        response = server.handle(message)
        if response is not None:
            print(json.dumps(response, separators=(",", ":"), ensure_ascii=False), flush=True)
    return 0


def build_endpoint(args: argparse.Namespace) -> Endpoint:
    token = args.token or os.environ.get("WHALE_GAME_MCP_TOKEN", "")
    if not token:
        raise SystemExit(
            "whale_game_mcp: --token or WHALE_GAME_MCP_TOKEN is required "
            "(the endpoint never accepts unauthenticated requests)"
        )
    host = args.host or os.environ.get("WHALE_GAME_MCP_HOST", DEFAULT_HOST)
    port = args.port or int(os.environ.get("WHALE_GAME_MCP_PORT", str(DEFAULT_PORT)))
    timeout = args.timeout or float(os.environ.get("WHALE_GAME_MCP_TIMEOUT", str(DEFAULT_TIMEOUT)))
    project = args.project or os.environ.get("WHALE_GAME_MCP_PROJECT")
    return Endpoint(host, port, token, timeout, project)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default=None, help="Automation endpoint host (default 127.0.0.1)")
    parser.add_argument("--port", type=int, default=0, help="Automation endpoint port")
    parser.add_argument("--token", default=None, help="Automation endpoint token")
    parser.add_argument("--timeout", type=float, default=0.0, help="Socket timeout in seconds")
    parser.add_argument("--project", default=None, help="Project root (informational)")
    parser.add_argument("--list-tools", action="store_true", help="Print the MCP tool list as JSON")
    parser.add_argument("--self-test", action="store_true", help="Call automation.capabilities")
    parser.add_argument("--call", metavar="TOOL", default=None, help="Call one tool and print JSON")
    parser.add_argument("--arguments", default="{}", help="JSON object for --call")
    args = parser.parse_args(argv)

    if args.list_tools:
        print(json.dumps({"tools": _TOOL_LIST}, indent=2, ensure_ascii=False))
        return 0

    endpoint = build_endpoint(args)
    if args.self_test:
        try:
            result = endpoint.call("automation.capabilities")
        except EndpointError as exc:
            print(json.dumps(exc.as_dict(), indent=2), file=sys.stderr)
            return 1
        print(json.dumps(result, indent=2, ensure_ascii=False))
        return 0

    if args.call:
        if args.call not in TOOL_METHODS:
            print(f"whale_game_mcp: unknown tool '{args.call}'", file=sys.stderr)
            return 2
        try:
            arguments = json.loads(args.arguments)
        except json.JSONDecodeError as exc:
            print(f"whale_game_mcp: --arguments is not valid JSON: {exc}", file=sys.stderr)
            return 2
        if not isinstance(arguments, dict):
            print("whale_game_mcp: --arguments must be a JSON object", file=sys.stderr)
            return 2
        try:
            result = endpoint.call(TOOL_METHODS[args.call], arguments)
        except EndpointError as exc:
            print(json.dumps(exc.as_dict(), indent=2), file=sys.stderr)
            return 1
        print(json.dumps(result, indent=2, ensure_ascii=False))
        return 0

    return run_stdio(McpServer(endpoint))


if __name__ == "__main__":
    raise SystemExit(main())
