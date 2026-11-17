#!/usr/bin/env python3
"""Tests for scripts/package.py.

The tests build a synthetic bin tree, so they run on every host (including the
Windows developer machines) and do not need a Vulkan SDK, a Mac, or a full
engine build. CI runs them through CTest as `whale_packaging`.
"""

from __future__ import annotations

import hashlib
import io
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
PACKAGER = REPO_ROOT / "scripts" / "package.py"
EPOCH = "1700000000"


class PackagerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = Path(tempfile.mkdtemp(prefix="whale-packaging-"))
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.bin_dir = self.temp / "bin"
        self.bin_dir.mkdir()
        for name in ("whale_game", "whale_editor"):
            self._write(self.bin_dir / name, b"#!/bin/sh\nexit 0\n", executable=True)
        self._write(self.bin_dir / "assets" / "demo" / "scene.json", b"{}\n")
        self._write(self.bin_dir / "shaders" / "pbr.vert.spv", b"SPV")
        self._write(self.bin_dir / "cooked" / "manifest.whalebin", b"MANIFEST")
        self._write(self.bin_dir / "cooked" / ".whalecook-state", b"should not ship")

    @staticmethod
    def _write(path: Path, data: bytes, executable: bool = False) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        if executable:
            path.chmod(0o755)

    def _run(self, *arguments: str, check: bool = True,
             env: dict[str, str] | None = None) -> subprocess.CompletedProcess:
        environment = os.environ.copy()
        environment["SOURCE_DATE_EPOCH"] = EPOCH
        environment.pop("GITHUB_SHA", None)
        if env:
            environment.update(env)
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

    def _package(self, platform: str, out: str = "dist", extra: list[str] | None = None) -> Path:
        arguments = [
            "package",
            "--platform", platform,
            "--bin-dir", str(self.bin_dir),
            "--out-dir", str(self.temp / out),
            "--version", "1.2.3",
            "--arch", "universal" if platform == "macos" else "x86_64",
            "--executables", "whale_game,whale_editor",
        ]
        arguments += extra or []
        self._run(*arguments)
        suffix = ".tar.gz" if platform == "linux" else ".zip"
        return self.temp / out / f"whale-1.2.3-{platform}-{'universal' if platform == 'macos' else 'x86_64'}{suffix}"

    # -- Linux ------------------------------------------------------------

    def test_linux_layout_and_modes(self) -> None:
        archive = self._package("linux")
        self.assertTrue(archive.is_file())
        with tarfile.open(archive, "r:gz") as tar:
            members = {member.name: member for member in tar.getmembers()}
            root = "whale-1.2.3-linux-x86_64"
            for name in (
                f"{root}/whale_game",
                f"{root}/whale_editor",
                f"{root}/whale.sh",
                f"{root}/assets/demo/scene.json",
                f"{root}/shaders/pbr.vert.spv",
                f"{root}/cooked/manifest.whalebin",
                f"{root}/LICENSE",
                f"{root}/THIRD_PARTY_NOTICES.txt",
                f"{root}/artifact.json",
            ):
                self.assertIn(name, members, name)
            self.assertNotIn(f"{root}/cooked/.whalecook-state", members)
            self.assertTrue(members[f"{root}/whale_game"].mode & 0o111)
            self.assertTrue(members[f"{root}/whale.sh"].mode & 0o111)
            self.assertFalse(members[f"{root}/LICENSE"].mode & 0o111)
            self.assertTrue(all(member.mtime == int(EPOCH) for member in members.values()))

    def test_linux_is_deterministic(self) -> None:
        first = self._package("linux", out="dist-a").read_bytes()
        second = self._package("linux", out="dist-b").read_bytes()
        self.assertEqual(hashlib.sha256(first).hexdigest(), hashlib.sha256(second).hexdigest())

    def test_linux_sums_file(self) -> None:
        archive = self._package("linux")
        sums = (archive.parent / "SHA256SUMS").read_text(encoding="utf-8")
        self.assertEqual(sums.strip(), f"{hashlib.sha256(archive.read_bytes()).hexdigest()}  {archive.name}")

    # -- macOS ------------------------------------------------------------

    def test_macos_bundle_layout_and_info_plist(self) -> None:
        archive = self._package("macos")
        with zipfile.ZipFile(archive) as bundle:
            names = set(bundle.namelist())
            for name in (
                "whale.app/Contents/Info.plist",
                "whale.app/Contents/PkgInfo",
                "whale.app/Contents/MacOS/whale_game",
                "whale.app/Contents/Resources/assets/demo/scene.json",
                "whale.app/Contents/Resources/shaders/pbr.vert.spv",
                "whale.app/Contents/Resources/LICENSE",
                "whale.app/Contents/Resources/artifact.json",
            ):
                self.assertIn(name, names, name)
            self.assertNotIn("whale.app/Contents/Resources/cooked/.whalecook-state", names)
            info = bundle.getinfo("whale.app/Contents/MacOS/whale_game")
            self.assertTrue((info.external_attr >> 16) & 0o111)

            plist = plistlib.loads(bundle.read("whale.app/Contents/Info.plist"))
            self.assertEqual(plist["CFBundleExecutable"], "whale_game")
            self.assertEqual(plist["CFBundlePackageType"], "APPL")
            self.assertEqual(plist["CFBundleShortVersionString"], "1.2.3")
            self.assertEqual(plist["LSMinimumSystemVersion"], "13.0")
            self.assertTrue(plist["NSHighResolutionCapable"])
            self.assertEqual(plist["CFBundleIdentifier"], "com.whale.whale")
            self.assertEqual(plist["CFBundleVersion"], "1.2.3")
            self.assertEqual(bundle.read("whale.app/Contents/PkgInfo"), b"APPL????")

    def test_macos_bundle_is_deterministic(self) -> None:
        first = self._package("macos", out="dist-a").read_bytes()
        second = self._package("macos", out="dist-b").read_bytes()
        self.assertEqual(hashlib.sha256(first).hexdigest(), hashlib.sha256(second).hexdigest())

    # -- verify -----------------------------------------------------------

    def test_verify_accepts_both_platforms(self) -> None:
        for platform in ("linux", "macos"):
            archive = self._package(platform)
            self._run("verify", "--platform", platform, "--artifact", str(archive),
                      "--executables", "whale_game,whale_editor")

    def test_verify_rejects_developer_paths(self) -> None:
        self._write(self.bin_dir / "assets" / "leak.txt", b"C:/Users/dev/whale/build/bin")
        archive = self._package("linux")
        result = self._run("verify", "--platform", "linux", "--artifact", str(archive),
                           "--executables", "whale_game,whale_editor",
                           "--forbid-substring", "C:/Users/dev/whale", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("leaked", result.stderr)

    def test_verify_rejects_tampered_zip(self) -> None:
        archive = self._package("macos")
        tampered = archive.with_name("tampered.zip")
        with zipfile.ZipFile(archive) as source, zipfile.ZipFile(tampered, "w") as target:
            for info in source.infolist():
                if info.filename == "whale.app/Contents/Info.plist":
                    continue
                target.writestr(info, source.read(info))
        result = self._run("verify", "--platform", "macos", "--artifact", str(tampered),
                           "--executables", "whale_game", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Info.plist", result.stderr)

    def test_macos_stage_archive_split_embeds_frameworks(self) -> None:
        framework = self.temp / "libMoltenVK.dylib"
        framework.write_bytes(b"MACHO")
        icd = self.temp / "MoltenVK_icd.json"
        icd.write_text(
            '{"file_format_version": "1.0.0", '
            '"ICD": {"library_path": "/opt/homebrew/lib/libMoltenVK.dylib", "api_version": "1.2.0"}}',
            encoding="utf-8",
        )
        staged = self._run(
            "stage", "--platform", "macos", "--bin-dir", str(self.bin_dir),
            "--out-dir", str(self.temp / "dist"), "--version", "1.2.3", "--arch", "universal",
            "--executables", "whale_game,whale_editor", "--framework", str(framework),
            "--vulkan-icd", str(icd),
        )
        bundle = Path(staged.stdout.strip().splitlines()[-1])
        self.assertTrue((bundle / "Contents" / "Frameworks" / "libMoltenVK.dylib").is_file())
        bundled_icd = bundle / "Contents" / "Resources" / "vulkan" / "icd.d" / "MoltenVK_icd.json"
        self.assertTrue(bundled_icd.is_file())
        library = json.loads(bundled_icd.read_text(encoding="utf-8"))["ICD"]["library_path"]
        self.assertTrue(library.startswith("../../../Frameworks/"))
        self.assertEqual((bundled_icd.parent / library).resolve(),
                         (bundle / "Contents" / "Frameworks" / "libMoltenVK.dylib").resolve())

        self._run(
            "archive", "--platform", "macos", "--stage", str(bundle),
            "--out-dir", str(self.temp / "dist"), "--version", "1.2.3", "--arch", "universal",
            "--executables", "whale_game,whale_editor", "--verify",
        )
        archive = self.temp / "dist" / "whale-1.2.3-macos-universal.zip"
        self.assertTrue(archive.is_file())

    def test_verify_rejects_traversal(self) -> None:
        evil = self.temp / "evil.tar.gz"
        with tarfile.open(evil, "w:gz") as archive:
            info = tarfile.TarInfo("../escape.txt")
            info.size = 0
            archive.addfile(info, io.BytesIO())
        result = self._run("verify", "--platform", "linux", "--artifact", str(evil), check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("traversal", result.stderr)

    def test_rejects_invalid_version(self) -> None:
        result = self._run("package", "--platform", "linux", "--bin-dir", str(self.bin_dir),
                           "--out-dir", str(self.temp / "bad"), "--version", "latest", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MAJOR.MINOR.PATCH", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
