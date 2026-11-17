#!/usr/bin/env python3
"""Self-test for `scripts/package.py package --platform windows`.

Stdlib `unittest` only. The test builds a synthetic bin tree in a temporary
directory, so it is runnable with `python scripts/tests/test_package_windows.py`
without a build tree, Vulkan SDK, or network access.

The staged layout mirrors a versioned portable distribution (one versioned
root, binaries beside loose data, a launcher, and legal notices). It is an
independent re-derivation of that packaging pattern; no third-party engine code
or assets are used.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
PACKAGER = REPO_ROOT / "scripts" / "package.py"
EPOCH = "1700000000"
ROOT = "whale-1.2.3-windows-x64"


class WindowsPackagerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = Path(tempfile.mkdtemp(prefix="whale-package-windows-"))
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.bin_dir = self.temp / "bin"
        self.bin_dir.mkdir()
        for name, payload in (("whale_game.exe", b"MZgame"),
                              ("whale_editor.exe", b"MZeditor")):
            self._write(self.bin_dir / name, payload)
        self._write(self.bin_dir / "assets" / "demo" / "scene.json", b"{}\n")
        self._write(self.bin_dir / "shaders" / "pbr.vert.spv", b"SPV")
        self._write(self.bin_dir / "cooked" / "manifest.whalebin", b"MANIFEST")
        self._write(self.bin_dir / "cooked" / ".whalecook-state", b"do not ship")
        # The packager reads the canonical legal files from the repo root. These
        # stand-ins document the expected release inputs but are not copied.
        self._write(self.bin_dir / "LICENSE", b"fake license")
        self._write(self.bin_dir / "THIRD_PARTY_NOTICES.txt", b"fake notices")

    @staticmethod
    def _write(path: Path, data: bytes) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def _run(self, *arguments: str, check: bool = True) -> subprocess.CompletedProcess:
        environment = os.environ.copy()
        environment["SOURCE_DATE_EPOCH"] = EPOCH
        environment.pop("GITHUB_SHA", None)
        result = subprocess.run(
            [sys.executable, str(PACKAGER), *arguments],
            cwd=self.temp,
            env=environment,
            capture_output=True,
            text=True,
        )
        if check and result.returncode != 0:
            self.fail(f"packager failed: {result.stdout}\n{result.stderr}")
        return result

    def _package(self, out: str = "dist", extra: list[str] | None = None) -> Path:
        arguments = [
            "package",
            "--platform", "windows",
            "--bin-dir", str(self.bin_dir),
            "--out-dir", str(self.temp / out),
            "--version", "1.2.3",
            "--arch", "x64",
        ]
        arguments += extra or []
        self._run(*arguments)
        return self.temp / out / f"{ROOT}.zip"

    @staticmethod
    def _tampered(source: Path, name: str, *,
                  add: dict[str, bytes] | None = None,
                  drop: tuple[str, ...] = ()) -> Path:
        """Copy a ZIP, optionally injecting or removing entries."""
        target = source.with_name(name)
        with zipfile.ZipFile(source) as original, zipfile.ZipFile(target, "w",
                                                                   zipfile.ZIP_DEFLATED) as edited:
            for info in original.infolist():
                if info.filename not in drop:
                    edited.writestr(info, original.read(info))
            for entry, payload in (add or {}).items():
                edited.writestr(entry, payload)
        return target

    # -- layout ------------------------------------------------------------

    def test_zip_layout_defaults_and_metadata(self) -> None:
        archive = self._package()
        self.assertEqual(archive.name, f"{ROOT}.zip")
        with zipfile.ZipFile(archive) as bundle:
            names = set(bundle.namelist())
            for name in (
                f"{ROOT}/whale_game.exe",
                f"{ROOT}/whale_editor.exe",
                f"{ROOT}/whale.bat",
                f"{ROOT}/assets/demo/scene.json",
                f"{ROOT}/shaders/pbr.vert.spv",
                f"{ROOT}/cooked/manifest.whalebin",
                f"{ROOT}/LICENSE",
                f"{ROOT}/THIRD_PARTY_NOTICES.txt",
                f"{ROOT}/artifact.json",
            ):
                self.assertIn(name, names, name)
            self.assertNotIn(f"{ROOT}/cooked/.whalecook-state", names)

            expected_time = time.gmtime(int(EPOCH))[:6]
            self.assertTrue(all(info.date_time == expected_time for info in bundle.infolist()))
            self.assertTrue(all(info.compress_type == zipfile.ZIP_DEFLATED
                                for info in bundle.infolist() if not info.is_dir()))

            metadata = json.loads(bundle.read(f"{ROOT}/artifact.json"))
            self.assertEqual(metadata["platform"], "windows")
            self.assertEqual(metadata["version"], "1.2.3")
            self.assertEqual(metadata["arch"], "x64")
            self.assertEqual(metadata["executables"], ["whale_game", "whale_editor"])
            self.assertEqual(metadata["data_layout"], "beside-exe")

            launcher = bundle.read(f"{ROOT}/whale.bat").decode("ascii")
            self.assertIn("%~dp0", launcher)
            self.assertIn("whale_editor.exe", launcher)

        sums = (archive.parent / "SHA256SUMS").read_text(encoding="utf-8")
        self.assertEqual(
            sums.strip(),
            f"{hashlib.sha256(archive.read_bytes()).hexdigest()}  {archive.name}",
        )

    def test_archive_is_deterministic(self) -> None:
        first = self._package("dist-a").read_bytes()
        second = self._package("dist-b").read_bytes()
        self.assertEqual(hashlib.sha256(first).hexdigest(), hashlib.sha256(second).hexdigest())

    def test_package_verify_flag_succeeds(self) -> None:
        archive = self._package(extra=["--verify"])
        self.assertTrue(archive.is_file())

    def test_game_only_artifact_has_no_launcher(self) -> None:
        archive = self._package(extra=["--executables", "whale_game"])
        with zipfile.ZipFile(archive) as bundle:
            names = set(bundle.namelist())
        self.assertIn(f"{ROOT}/whale_game.exe", names)
        self.assertNotIn(f"{ROOT}/whale_editor.exe", names)
        self.assertNotIn(f"{ROOT}/whale.bat", names)
        result = self._run("verify", "--platform", "windows", "--artifact", str(archive),
                           "--executables", "whale_game")
        self.assertEqual(result.returncode, 0, result.stderr)

    # -- verify ------------------------------------------------------------

    def test_verify_accepts_windows_artifact_with_default_executables(self) -> None:
        archive = self._package()
        result = self._run("verify", "--platform", "windows", "--artifact", str(archive))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("verified", result.stdout)

    def test_verify_rejects_pdb(self) -> None:
        archive = self._package()
        bad = self._tampered(archive, "with-pdb.zip",
                             add={f"{ROOT}/whale_editor.pdb": b"debug info"})
        result = self._run("verify", "--platform", "windows", "--artifact", str(bad),
                           check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("forbidden debug artefact", result.stderr)
        self.assertIn("whale_editor.pdb", result.stderr)

    def test_verify_rejects_build_test_and_driver_files(self) -> None:
        archive = self._package()
        bad = self._tampered(archive, "with-dev-files.zip", add={
            f"{ROOT}/build/CMakeCache.txt": b"CMAKE_BUILD_TYPE=Release",
            f"{ROOT}/whale_tests_old_6732.exe": b"MZtest",
            f"{ROOT}/vulkan-1.dll": b"DLL",
        })
        result = self._run("verify", "--platform", "windows", "--artifact", str(bad),
                           check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("forbidden build artefact", result.stderr)
        self.assertIn("forbidden test binary", result.stderr)
        self.assertIn("vulkan-1.dll must not ship", result.stderr)

    def test_verify_rejects_missing_launcher(self) -> None:
        archive = self._package()
        bad = self._tampered(archive, "no-launcher.zip", drop=(f"{ROOT}/whale.bat",))
        result = self._run("verify", "--platform", "windows", "--artifact", str(bad),
                           check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("missing required entry", result.stderr)
        self.assertIn("whale.bat", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
