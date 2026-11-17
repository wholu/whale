#!/usr/bin/env python3
"""End-to-end contentgen gate: generate, validate, cook, and read 100 assets.

The gate is headless and deterministic. It writes only under the OS temporary
directory unless --keep is given. It also mutates copies of the source bundle
and cooked products to prove that duplicate, NaN, traversal, and truncated
assets are rejected.
"""

from __future__ import annotations

import argparse
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "contentgen"))

import contentgen as cg  # noqa: E402


def codes(result):
    return [entry["code"] for entry in result.get("diagnostics", [])]


def run_checker(check_bin: Path, cooked: Path, world: Path, assets: int, actors: int):
    return subprocess.run(
        [
            str(check_bin),
            "--cooked",
            str(cooked),
            "--world",
            str(world),
            "--expect-assets",
            str(assets),
            "--expect-actors",
            str(actors),
            "--json",
        ],
        text=True,
        capture_output=True,
    )


def single_cook(cook_bin: Path, out: Path) -> tuple[int, str, str]:
    result = subprocess.run(
        [
            str(cook_bin),
            "--manifest",
            str(out / "project.json"),
            "--out",
            str(out / "cooked-single"),
        ],
        text=True,
        capture_output=True,
    )
    manifest_hash = ""
    output_hash = ""
    for line in result.stdout.splitlines():
        if line.startswith("manifest hash:"):
            manifest_hash = line.split(":", 1)[1].strip()
        elif line.startswith("output hash:"):
            output_hash = line.split(":", 1)[1].strip()
    return result.returncode, manifest_hash, output_hash


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--count", type=int, default=100)
    parser.add_argument("--seed", type=int, default=None)
    parser.add_argument("--cook-bin", required=True)
    parser.add_argument("--check-bin", required=True)
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args(argv)

    cook_bin = Path(args.cook_bin)
    check_bin = Path(args.check_bin)
    for binary in (cook_bin, check_bin):
        if not binary.is_file():
            print(json.dumps({"ok": False, "error": f"missing binary {binary}"}))
            return 1

    brief_path = ROOT / "tools" / "contentgen" / "examples" / "courtyard.brief.json"
    brief = cg.read_json(brief_path)
    temp = Path(tempfile.mkdtemp(prefix="whale-contentgen-gate-"))
    started = time.perf_counter()
    summary = {
        "ok": False,
        "count": args.count,
        "seed": int(brief["seed"]) if args.seed is None else args.seed,
        "temp": str(temp),
    }

    try:
        out = temp / "bundle"
        generate_started = time.perf_counter()
        cg.generate_bundle(brief, out, seed=args.seed, count=args.count)
        generate_ms = (time.perf_counter() - generate_started) * 1000.0

        validation = cg.validate_bundle(out, count=args.count)
        summary.update(
            {
                "assets": validation.get("assets"),
                "meshes": validation.get("meshes"),
                "textures": validation.get("textures"),
                "placements": validation.get("placements"),
                "validation": validation.get("ok"),
                "diagnostics": validation.get("diagnostics", []),
                "generateMs": round(generate_ms, 1),
            }
        )
        if not validation["ok"]:
            summary["stage"] = "validate"
            return 1
        if validation["assets"] != args.count:
            summary["stage"] = "count"
            summary["error"] = (
                f"expected {args.count} assets, got {validation['assets']}"
            )
            return 1

        cook_started = time.perf_counter()
        gate = cg.run_cook_gate(out, cook_bin, check_bin, args.count)
        summary["cookMs"] = round((time.perf_counter() - cook_started) * 1000.0, 1)
        summary["cook"] = gate
        if not gate["ok"]:
            summary["stage"] = gate.get("stage", "cook")
            summary["diagnostics"] = gate.get("diagnostics", [])
            return 1
        summary["manifestHash"] = gate["manifestHash"]
        summary["outputHash"] = gate["outputHash"]
        summary["reader"] = gate["reader"]

        # An independent output tree with the same brief and seed must produce
        # the same bundle and the same cook digest.
        out2 = temp / "bundle-repeat"
        cg.generate_bundle(brief, out2, seed=args.seed, count=args.count)
        repeat_bundle = json.loads((out2 / "contentgen.json").read_text(encoding="utf-8"))
        if repeat_bundle["bundleHash"] != validation["bundleHash"]:
            summary["stage"] = "repeat-bundle"
            summary["error"] = "same-seed bundle hash differs"
            return 1
        repeat_rc, repeat_manifest, repeat_output = single_cook(cook_bin, out2)
        summary["repeatOutputHash"] = repeat_output
        if repeat_rc != 0 or repeat_output != gate["outputHash"] or repeat_manifest != gate["manifestHash"]:
            summary["stage"] = "repeat-cook"
            summary["error"] = "same-seed cook digest differs"
            summary["repeatManifestHash"] = repeat_manifest
            return 1

        # Rejection matrix against copies of the valid source bundle and cooked
        # products. Each case must produce a non-zero exit.
        rejections = []

        def check_source_rejection(label, mutation):
            bad = temp / f"bad-{label}"
            shutil.copytree(out, bad)
            bundle = json.loads((bad / "contentgen.json").read_text(encoding="utf-8"))
            mutation(bundle)
            bundle["bundleHash"] = cg.bundle_hash(bundle)
            cg.write_json(bad / "contentgen.json", bundle)
            result = cg.validate_bundle(bad, count=args.count)
            rejections.append(
                {
                    "case": label,
                    "rejected": not result["ok"],
                    "codes": codes(result)[:8],
                }
            )
            return not result["ok"]

        def duplicate(bundle):
            bundle["assets"][1]["id"] = bundle["assets"][0]["id"]

        def traversal(bundle):
            bundle["assets"][0]["source"] = "../../escape.png"

        def nan_transform(bundle):
            bundle["placements"][0]["position"][1] = float("nan")

        def oversized(bundle):
            texture = next(asset for asset in bundle["assets"] if asset["kind"] == "texture")
            texture["width"] = bundle["budgets"]["max_texture_dimension"] + 1

        def budget(bundle):
            mesh = next(asset for asset in bundle["assets"] if asset["kind"] == "mesh")
            mesh["triangleCount"] = bundle["budgets"]["max_triangles"] + 1

        source_ok = all(
            [
                check_source_rejection("duplicate", duplicate),
                check_source_rejection("traversal", traversal),
                check_source_rejection("nan", nan_transform),
                check_source_rejection("oversized-texture", oversized),
                check_source_rejection("budget", budget),
            ]
        )

        def check_cooked_rejection(label, mutation):
            bad = temp / f"bad-cooked-{label}"
            shutil.copytree(gate["cookedDir"], bad)
            mesh_path = sorted(bad.glob("meshes/*.kmesh"))[0]
            data = bytearray(mesh_path.read_bytes())
            mutation(data)
            mesh_path.write_bytes(data)
            result = run_checker(
                check_bin, bad, out / "scene.whaleworld", args.count, validation["placements"]
            )
            rejections.append(
                {
                    "case": label,
                    "rejected": result.returncode != 0,
                    "stderr": result.stderr.strip()[:200],
                }
            )
            return result.returncode != 0

        def truncate(data):
            del data[-16:]

        def nan_bounds(data):
            # CookedMeshHeader::bounds_min starts at offset 44 (see
            # engine/asset/include/whale/asset/CookedFormat.h).
            struct.pack_into("<f", data, 44, float("nan"))

        cooked_ok = all(
            [
                check_cooked_rejection("truncated", truncate),
                check_cooked_rejection("nan-bounds", nan_bounds),
            ]
        )
        summary["rejections"] = rejections
        summary["rejectionMatrix"] = bool(source_ok and cooked_ok)
        if not (source_ok and cooked_ok):
            summary["stage"] = "rejection"
            return 1

        summary["ok"] = True
        summary["stage"] = "complete"
        summary["totalMs"] = round((time.perf_counter() - started) * 1000.0, 1)
        return 0
    finally:
        keep = args.keep or not summary.get("ok", False)
        if not keep:
            shutil.rmtree(temp, ignore_errors=True)
        print(json.dumps(summary, indent=2, sort_keys=True))


if __name__ == "__main__":
    sys.exit(main())
