#!/usr/bin/env python3
"""Unit and validation-matrix tests for tools/contentgen/contentgen.py."""

from __future__ import annotations

import json
import math
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "contentgen"))

import contentgen as cg  # noqa: E402


BRIEF = {
    "format": cg.BRIEF_FORMAT,
    "version": cg.BRIEF_VERSION,
    "name": "test_yard",
    "theme": "test",
    "seed": 12345,
    "dimensions": {"world_size_m": 64.0, "cell_size_m": 16.0},
    "palette": ["#8c7a5e", "#6b4a2f", "#3e5b2a"],
    "material_classes": ["stone", "wood", "foliage"],
    "prop_counts": {"crate": 4, "barrel": 3, "pillar": 2, "roof": 2, "bush": 3},
    "texture_size": 32,
    "budgets": {
        "max_triangles": 1024,
        "max_vertices": 2048,
        "max_texture_dimension": 128,
        "max_texture_bytes": 65536,
        "max_assets": 4096,
    },
}


def codes(result):
    return [entry["code"] for entry in result["diagnostics"]]


class BundleTests(unittest.TestCase):
    def setUp(self):
        self.temp = Path(tempfile.mkdtemp(prefix="whale-contentgen-unit-"))

    def tearDown(self):
        shutil.rmtree(self.temp, ignore_errors=True)

    def make_bundle(self, name="bundle", seed=9001, count=9, brief=None):
        out = self.temp / name
        cg.generate_bundle(brief if brief is not None else BRIEF, out, seed=seed, count=count)
        return out

    def load(self, out):
        return json.loads((out / "contentgen.json").read_text(encoding="utf-8"))

    def store(self, out, bundle, recompute=True):
        if recompute:
            bundle["bundleHash"] = cg.bundle_hash(bundle)
        cg.write_json(out / "contentgen.json", bundle)

    def mutate(self, out, function):
        bundle = self.load(out)
        function(bundle)
        self.store(out, bundle)

    def tree_hashes(self, root):
        result = {}
        for path in sorted(root.rglob("*")):
            if path.is_file():
                result[path.relative_to(root).as_posix()] = cg.hash128_hex(path.read_bytes())
        return result

    # -- generation and determinism -------------------------------------

    def test_generation_is_deterministic(self):
        first = self.make_bundle("first")
        second = self.make_bundle("second")
        self.assertEqual(
            (first / "contentgen.json").read_bytes(),
            (second / "contentgen.json").read_bytes(),
        )
        self.assertEqual(
            (first / "scene.whaleworld").read_bytes(),
            (second / "scene.whaleworld").read_bytes(),
        )
        self.assertEqual(self.tree_hashes(first), self.tree_hashes(second))

    def test_seed_changes_output(self):
        first = self.make_bundle("first", seed=1)
        second = self.make_bundle("second", seed=2)
        self.assertNotEqual(
            self.load(first)["bundleHash"], self.load(second)["bundleHash"]
        )
        first_mesh = self.tree_hashes(first / "source" / "meshes")
        second_mesh = self.tree_hashes(second / "source" / "meshes")
        self.assertNotEqual(first_mesh, second_mesh)

    def test_text_outputs_use_lf(self):
        out = self.make_bundle()
        for name in ("contentgen.json", "project.json", "materials.json", "scene.whaleworld"):
            self.assertNotIn(b"\r\n", (out / name).read_bytes(), name)
        for gltf in (out / "source" / "meshes").glob("*.gltf"):
            self.assertNotIn(b"\r\n", gltf.read_bytes(), gltf.name)

    def test_generated_bundle_validates(self):
        out = self.make_bundle(count=9)
        result = cg.validate_bundle(out, count=9)
        self.assertTrue(result["ok"], result["diagnostics"])
        self.assertEqual(result["assets"], 9)
        self.assertEqual(result["textures"], 3)
        self.assertEqual(result["meshes"], 6)
        self.assertGreater(result["placements"], 0)

    def test_count_mismatch_rejected(self):
        out = self.make_bundle(count=9)
        result = cg.validate_bundle(out, count=10)
        self.assertFalse(result["ok"])
        self.assertIn("bundle.count", codes(result))

    # -- validation matrix ----------------------------------------------

    def test_duplicate_asset_id_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bundle["assets"][1]["id"] = bundle["assets"][0]["id"]
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("id.duplicate", codes(result))

    def test_duplicate_actor_guid_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bundle["placements"][1]["guid"] = bundle["placements"][0]["guid"]
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("id.duplicate", codes(result))

    def test_path_traversal_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bundle["assets"][0]["source"] = "../../outside.bin"
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("asset.path", codes(result))

    def test_nan_transform_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bundle["placements"][0]["position"][1] = float("nan")
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("transform.nonfinite", codes(result))

    def test_zero_extent_bounds_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bounds = bundle["placements"][0]["bounds"]
            bounds["min"][0] = bounds["max"][0]
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("bounds.zero_extent", codes(result))

    def test_inverted_bounds_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bounds = bundle["placements"][0]["bounds"]
            bounds["min"][0] = bounds["max"][0] + 1.0
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("bounds.inverted", codes(result))

    def test_unsupported_material_class_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            bundle["materials"][0]["class"] = "lava"
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("material.class", codes(result))

    def test_missing_material_manifest_rejected(self):
        out = self.make_bundle()
        (out / "materials.json").unlink()
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("material.file_missing", codes(result))

    def test_missing_texture_rejected(self):
        out = self.make_bundle()
        texture = out / self.load(out)["assets"][0]["source"]
        texture.unlink()
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("texture.missing", codes(result))

    def test_oversized_texture_rejected(self):
        out = self.make_bundle()
        def mutate(bundle):
            texture = next(asset for asset in bundle["assets"] if asset["kind"] == "texture")
            texture["width"] = bundle["budgets"]["max_texture_dimension"] + 1
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("texture.oversized", codes(result))

    def test_budget_triangle_rejection(self):
        out = self.make_bundle()
        def mutate(bundle):
            mesh = next(asset for asset in bundle["assets"] if asset["kind"] == "mesh")
            mesh["triangleCount"] = bundle["budgets"]["max_triangles"] + 1
        self.mutate(out, mutate)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("asset.budget_triangles", codes(result))

    def test_tampered_mesh_source_rejected(self):
        out = self.make_bundle()
        mesh = next(asset for asset in self.load(out)["assets"] if asset["kind"] == "mesh")
        binary = out / Path(mesh["source"]).with_suffix(".bin")
        data = bytearray(binary.read_bytes())
        data[0] ^= 0xFF
        binary.write_bytes(data)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("asset.hash", codes(result))

    def test_world_grid_mismatch_rejected(self):
        out = self.make_bundle()
        world = out / "scene.whaleworld"
        lines = world.read_text(encoding="utf-8").splitlines()
        lines = ["grid\t99\t99" if line.startswith("grid\t") else line for line in lines]
        world.write_text("\n".join(lines) + "\n", encoding="utf-8")
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("world.grid", codes(result))

    def test_tampered_bundle_hash_rejected(self):
        out = self.make_bundle()
        bundle = self.load(out)
        bundle["bundleHash"] = "0" * 32
        self.store(out, bundle, recompute=False)
        result = cg.validate_bundle(out)
        self.assertFalse(result["ok"])
        self.assertIn("bundle.hash", codes(result))

    # -- brief validation ------------------------------------------------

    def test_brief_rejects_unsupported_class(self):
        brief = json.loads(json.dumps(BRIEF))
        brief["material_classes"] = ["lava"]
        errors = cg.brief_errors(brief)
        self.assertIn("material.class", [entry["code"] for entry in errors])

    def test_brief_rejects_path_name(self):
        for name in ("../escape", "..", "a..b", "/absolute"):
            brief = json.loads(json.dumps(BRIEF))
            brief["name"] = name
            errors = cg.brief_errors(brief)
            self.assertIn("brief.name", [entry["code"] for entry in errors], name)

    def test_generation_rejects_unsupported_class(self):
        brief = json.loads(json.dumps(BRIEF))
        brief["material_classes"] = ["lava"]
        with self.assertRaises(cg.ContentgenError) as context:
            cg.generate_bundle(brief, self.temp / "bad", seed=1, count=9)
        self.assertEqual(context.exception.code, "material.class")

    def test_generation_rejects_count_below_textures(self):
        with self.assertRaises(cg.ContentgenError) as context:
            cg.generate_bundle(BRIEF, self.temp / "bad", seed=1, count=2)
        self.assertEqual(context.exception.code, "brief.count")

    # -- hashing ---------------------------------------------------------

    def test_hash_is_stable(self):
        # FNV-1a 128 of the empty string is the offset basis.
        self.assertEqual(cg.hash128_hex(b""), "6c62272e07bb014262b821756295c58d")
        self.assertEqual(cg.hash128_hex(b"a"), cg.hash128_hex(b"a"))
        self.assertNotEqual(cg.hash128_hex(b"a"), cg.hash128_hex(b"b"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
