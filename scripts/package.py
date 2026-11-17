#!/usr/bin/env python3
"""Build shippable Linux, macOS, and Windows artifacts for whale.

The packager is deliberately dependency-free (Python standard library only) and
runs on every host. CI uses it on Linux/macOS/Windows; developers can run it on
any host to validate the staging layout, archive modes, and deterministic
timestamps without the target SDK.

Subcommands
-----------
  package   Stage a build tree and write a deterministic archive plus SHA256SUMS.
  verify    Validate an existing artifact (layout, modes, plist, no dev files).

Examples
--------
  python scripts/package.py package --platform linux --bin-dir build/linux-x64/bin \
      --out-dir dist --version 0.1.0 --arch x86_64 --executables whale_game,whale_editor
  python scripts/package.py package --platform macos --bin-dir build/macos-universal/bin \
      --out-dir dist --version 0.1.0 --arch universal --executables whale_game,whale_editor
  python scripts/package.py package --platform windows --bin-dir build/windows-x64-release/bin \
      --out-dir dist --version 0.1.0 --arch x64 --executables whale_game,whale_editor
  python scripts/package.py verify --platform linux --artifact dist/whale-0.1.0-linux-x86_64.tar.gz
  python scripts/package.py verify --platform windows --artifact dist/whale-0.1.0-windows-x64.zip
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import os
import plistlib
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import time
import zipfile
from dataclasses import dataclass
from pathlib import Path
from typing import Sequence

SCHEMA = 1
DEFAULT_EPOCH = 315532800  # 1980-01-01T00:00:00Z, the earliest ZIP timestamp.
LAUNCHER_NAME = "whale.sh"
WINDOWS_LAUNCHER_NAME = "whale.bat"
FORBIDDEN_SEGMENTS = {
    ".git",
    ".whale",
    ".whalecook-state",
    "_deps",
    "build",
    "CMakeCache.txt",
    "CMakeFiles",
    "compile_commands.json",
    "whale_tests",
    "whale_crash_helper",
}
FORBIDDEN_SUFFIXES = {".pdb", ".ilk", ".obj", ".lib", ".exp"}
# Windows-only hardening: the release bin dir accumulates renamed test exes
# (wt3_1120.exe, whale_tests_old_*.exe). They are never staged by name, but a
# verify pass must still reject them if a hand-built ZIP contains them.
WINDOWS_TEST_BINARY = re.compile(r"^(?:whale_tests|wt)[_0-9A-Za-z]*$", re.IGNORECASE)
REQUIRED_DATA = (
    "assets/demo/scene.json",
    "shaders/pbr.vert.spv",
    "LICENSE",
    "THIRD_PARTY_NOTICES.txt",
)
VERSION_PATTERN = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+([-.+][0-9A-Za-z.+-]+)?$")

LAUNCHER = """#!/bin/sh
# whale launcher for portable tarballs and Steam.
#
# Steam: set the launch option to  ./whale.sh %command%
# The Steam Linux Runtime provides its own libraries and container; this script
# only resolves its own directory and forwards every argument unchanged.
set -e
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$here/whale_game" "$@"
"""

# Windows counterpart of whale.sh: an OPTIONAL convenience launcher. It resolves
# its own directory (%~dp0) and forwards every argument to the editor. CRLF is
# explicit so the bytes inside the deterministic ZIP do not depend on the host.
WINDOWS_LAUNCHER = (
    "@echo off\r\n"
    "rem whale launcher for the portable Windows ZIP (optional convenience).\r\n"
    "rem Like whale.sh on Linux: resolve our own directory, forward all args.\r\n"
    "setlocal\r\n"
    'set "HERE=%~dp0"\r\n'
    '"%HERE%whale_editor.exe" %*\r\n'
    "exit /b %ERRORLEVEL%\r\n"
)


class PackagingError(RuntimeError):
    pass


@dataclass(frozen=True)
class Layout:
    platform: str
    name: str
    version: str
    arch: str

    @property
    def artifact_stem(self) -> str:
        return f"{self.name}-{self.version}-{self.platform}-{self.arch}"

    @property
    def archive_name(self) -> str:
        suffix = ".tar.gz" if self.platform == "linux" else ".zip"
        return f"{self.artifact_stem}{suffix}"


def source_date_epoch() -> int:
    raw = os.environ.get("SOURCE_DATE_EPOCH", "").strip()
    if not raw:
        return DEFAULT_EPOCH
    if not raw.isdigit():
        raise PackagingError(f"SOURCE_DATE_EPOCH must be an integer, got {raw!r}")
    return int(raw)


def git_commit() -> str:
    commit = os.environ.get("GITHUB_SHA", "").strip()
    return commit or "unknown"


def log(message: str) -> None:
    print(f"[package] {message}", flush=True)


def executable_candidates(bin_dir: Path, name: str) -> list[Path]:
    candidates = [bin_dir / name]
    if os.name == "nt":
        candidates.append(bin_dir / f"{name}.exe")
    return candidates


def find_executable(bin_dir: Path, name: str) -> Path:
    for candidate in executable_candidates(bin_dir, name):
        if candidate.is_file():
            return candidate
    raise PackagingError(f"executable {name!r} not found in {bin_dir}")


def windows_executable_name(name: str) -> str:
    """Normalize a --executables entry to the name it has inside the ZIP."""
    return name if name.lower().endswith(".exe") else f"{name}.exe"


def find_windows_executable(bin_dir: Path, name: str) -> Path:
    """Resolve a Windows binary on any host (the self-test runs on Linux too)."""
    candidates = [bin_dir / name]
    if not name.lower().endswith(".exe"):
        candidates.append(bin_dir / f"{name}.exe")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise PackagingError(f"executable {name!r} not found in {bin_dir}")


def ships_windows_editor(executables: Sequence[str]) -> bool:
    """The whale.bat launcher is only useful (and required) with the editor."""
    return any(windows_executable_name(name).lower() == "whale_editor.exe"
               for name in executables)


def copy_tree(source: Path, destination: Path) -> None:
    if not source.is_dir():
        raise PackagingError(f"required directory not found: {source}")
    shutil.copytree(source, destination, dirs_exist_ok=True)


def copy_optional(source: Path, destination: Path) -> bool:
    if not source.is_dir():
        return False
    copy_tree(source, destination)
    return True


def write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")


def bundle_identifier(prefix: str, name: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9.-]", "-", name)
    return f"{prefix}.{cleaned}"


def numeric_bundle_version(version: str) -> str:
    # CFBundleVersion is 1-3 period-separated integers; drop a prerelease or
    # build suffix ("1.2.3-rc1" -> "1.2.3") instead of concatenating digits.
    match = re.match(r"^[0-9]+(?:\.[0-9]+)*", version)
    return match.group(0) if match else "0"


def build_info(layout: Layout, executables: Sequence[str], epoch: int,
               frameworks: Sequence[str] = (), vulkan_icd: str | None = None) -> dict:
    return {
        "schema": SCHEMA,
        "name": layout.name,
        "version": layout.version,
        "platform": layout.platform,
        "arch": layout.arch,
        "executables": list(executables),
        "source_date_epoch": epoch,
        "git_commit": git_commit(),
        "cooked_manifest": "cooked/manifest.whalebin",
        "data_layout": "bundle-resources" if layout.platform == "macos" else "beside-exe",
        "frameworks": list(frameworks),
        "vulkan_icd": vulkan_icd,
    }


def build_info_plist(layout: Layout, executable: str, identifier_prefix: str) -> bytes:
    info = {
        "CFBundleDevelopmentRegion": "en",
        "CFBundleDisplayName": layout.name,
        "CFBundleExecutable": executable,
        "CFBundleIdentifier": bundle_identifier(identifier_prefix, layout.name),
        "CFBundleInfoDictionaryVersion": "6.0",
        "CFBundleName": layout.name,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": layout.version,
        "CFBundleSignature": "????",
        "CFBundleSupportedPlatforms": ["MacOSX"],
        "CFBundleVersion": numeric_bundle_version(layout.version),
        "LSApplicationCategoryType": "public.app-category.games",
        "LSMinimumSystemVersion": "13.0",
        "NSHighResolutionCapable": True,
        "NSSupportsAutomaticGraphicsSwitching": True,
    }
    return plistlib.dumps(info, fmt=plistlib.FMT_XML, sort_keys=True)


def prune_debug_files(root: Path) -> None:
    """Remove artefacts that must never ship (debug info, editor caches)."""
    for path in list(root.rglob("*")):
        if path.is_file() and path.suffix.lower() in FORBIDDEN_SUFFIXES:
            path.unlink()


def strip_binaries(paths: Sequence[Path], platform: str, enabled: bool) -> None:
    if not enabled:
        return
    tool = shutil.which("strip")
    if tool is None:
        raise PackagingError("--strip was requested but no strip tool is on PATH")
    flag = "--strip-unneeded" if platform == "linux" else "-x"
    for path in paths:
        subprocess.run([tool, flag, str(path)], check=True)
        log(f"stripped {path.name}")


def embed_frameworks(contents: Path, frameworks: Sequence[Path],
                     icd: Path | None) -> tuple[list[str], str | None]:
    """Copy dylibs into Contents/Frameworks and rewrite a Vulkan ICD json.

    The ICD's `library_path` is made relative to the json inside the bundle so
    MoltenVK is found without an environment variable when VK_ICD_FILENAMES
    points at the bundled file.
    """
    frameworks_dir = contents / "Frameworks"
    names: list[str] = []
    for source in frameworks:
        if not source.is_file():
            raise PackagingError(f"--framework is not a file: {source}")
        shutil.copyfile(source, frameworks_dir / source.name)
        names.append(source.name)

    icd_relative: str | None = None
    if icd is not None:
        if not icd.is_file():
            raise PackagingError(f"--vulkan-icd is not a file: {icd}")
        try:
            data = json.loads(icd.read_text(encoding="utf-8"))
        except (json.JSONDecodeError, UnicodeDecodeError) as error:
            raise PackagingError(f"invalid Vulkan ICD json {icd}: {error}") from error
        library = data.get("ICD", {}).get("library_path", "")
        library_name = Path(str(library)).name
        if library_name not in names:
            raise PackagingError(
                f"Vulkan ICD references {library_name!r}; pass that dylib with --framework")
        target_dir = contents / "Resources" / "vulkan" / "icd.d"
        target_dir.mkdir(parents=True, exist_ok=True)
        data["ICD"]["library_path"] = os.path.relpath(frameworks_dir / library_name,
                                                      target_dir).replace(os.sep, "/")
        write_text(target_dir / icd.name, json.dumps(data, indent=2, sort_keys=True) + "\n")
        icd_relative = f"vulkan/icd.d/{icd.name}"
    return names, icd_relative


def stage_common_data(layout: Layout, bin_dir: Path, destination: Path) -> None:
    """Copy runtime data shared by both platforms into `destination`."""
    copy_tree(bin_dir / "assets", destination / "assets")
    copy_tree(bin_dir / "shaders", destination / "shaders")
    if copy_optional(bin_dir / "cooked", destination / "cooked"):
        state = destination / "cooked" / ".whalecook-state"
        if state.is_dir():
            shutil.rmtree(state)
        elif state.exists():
            state.unlink()
    if copy_optional(bin_dir / "runtime", destination / "runtime"):
        # A shipped runtime is self-contained; trimming is the bundler's job.
        pass
    repo_root = Path(__file__).resolve().parent.parent
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.txt"):
        source = repo_root / name
        if not source.is_file():
            raise PackagingError(f"missing repository file: {source}")
        shutil.copyfile(source, destination / name)
    prune_debug_files(destination)


def stage_linux(layout: Layout, bin_dir: Path, out_dir: Path, executables: Sequence[str],
                epoch: int, strip: bool = False) -> Path:
    stage = out_dir / "stage" / layout.artifact_stem
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)
    copied: list[Path] = []
    for name in executables:
        source = find_executable(bin_dir, name)
        target = stage / name
        shutil.copyfile(source, target)
        copied.append(target)
    strip_binaries(copied, layout.platform, strip)
    stage_common_data(layout, bin_dir, stage)
    write_text(stage / LAUNCHER_NAME, LAUNCHER)
    write_text(stage / "artifact.json",
               json.dumps(build_info(layout, executables, epoch), indent=2, sort_keys=True) + "\n")
    return stage


def stage_windows(layout: Layout, bin_dir: Path, out_dir: Path, executables: Sequence[str],
                  epoch: int) -> Path:
    """Stage a versioned portable Windows distribution.

    Provenance: the layout mirrors a normal versioned engine/game distribution
    (one versioned root directory, binaries beside loose assets/shaders, a
    launcher, and legal notices). It is an independent re-derivation of that
    packaging pattern; no third-party engine code or assets are copied.
    """
    stage = out_dir / "stage" / layout.artifact_stem
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)
    for name in executables:
        source = find_windows_executable(bin_dir, name)
        target = stage / windows_executable_name(name)
        shutil.copyfile(source, target)
    stage_common_data(layout, bin_dir, stage)
    if ships_windows_editor(executables):
        (stage / WINDOWS_LAUNCHER_NAME).write_bytes(WINDOWS_LAUNCHER.encode("ascii"))
    write_text(stage / "artifact.json",
               json.dumps(build_info(layout, executables, epoch), indent=2, sort_keys=True) + "\n")
    return stage


def stage_macos(layout: Layout, bin_dir: Path, out_dir: Path, executables: Sequence[str],
                epoch: int, identifier_prefix: str, frameworks: Sequence[Path] = (),
                vulkan_icd: Path | None = None, strip: bool = False) -> Path:
    bundle = out_dir / "stage" / f"{layout.name}.app"
    if bundle.exists():
        shutil.rmtree(bundle)
    contents = bundle / "Contents"
    macos = contents / "MacOS"
    resources = contents / "Resources"
    macos.mkdir(parents=True)
    resources.mkdir(parents=True)
    (contents / "Frameworks").mkdir()

    copied: list[Path] = []
    for name in executables:
        source = find_executable(bin_dir, name)
        target = macos / name
        shutil.copyfile(source, target)
        copied.append(target)
    strip_binaries(copied, layout.platform, strip)
    stage_common_data(layout, bin_dir, resources)
    framework_names, icd_relative = embed_frameworks(contents, frameworks, vulkan_icd)
    write_text(resources / "artifact.json",
               json.dumps(build_info(layout, executables, epoch, framework_names, icd_relative),
                          indent=2, sort_keys=True) + "\n")
    (contents / "Info.plist").write_bytes(build_info_plist(layout, executables[0], identifier_prefix))
    (contents / "PkgInfo").write_bytes(b"APPL????")
    return bundle


def executable_names(stage: Path, layout: Layout, executables: Sequence[str]) -> set[str]:
    """Return names that keep the executable bit (bundle binaries get it by location)."""
    if layout.platform == "windows":
        return {windows_executable_name(name) for name in executables}
    names = set(executables)
    if layout.platform == "linux":
        names.add(LAUNCHER_NAME)
    return names


def collect_entries(root: Path) -> list[Path]:
    entries = [root]
    for path in sorted(root.rglob("*"), key=lambda item: item.relative_to(root).as_posix()):
        entries.append(path)
    return entries


def normalized_mode(path: Path, relative: Path, executables: set[str]) -> int:
    if path.is_dir():
        return 0o755
    first = relative.parts[0] if relative.parts else ""
    bundle_binary = len(relative.parts) >= 4 and relative.parts[-2] == "MacOS"
    if relative.name in executables or first in executables or bundle_binary or relative.suffix == ".sh":
        return 0o755
    return 0o644


def write_tar_gz(stage: Path, top_name: str, output: Path, epoch: int, executables: set[str]) -> None:
    entries = collect_entries(stage)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("wb") as raw:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=epoch, compresslevel=9) as gz:
            with tarfile.open(fileobj=gz, mode="w", format=tarfile.GNU_FORMAT) as archive:
                for path in entries:
                    relative = path.relative_to(stage)
                    arcname = top_name if not relative.parts else f"{top_name}/{relative.as_posix()}"
                    info = archive.gettarinfo(str(path), arcname=arcname)
                    info.mtime = epoch
                    info.uid = 0
                    info.gid = 0
                    info.uname = ""
                    info.gname = ""
                    info.mode = normalized_mode(path, relative, executables)
                    if path.is_dir():
                        archive.addfile(info)
                    else:
                        with path.open("rb") as handle:
                            archive.addfile(info, handle)


def zip_timestamp(epoch: int) -> tuple[int, int, int, int, int, int]:
    return time.gmtime(max(epoch, DEFAULT_EPOCH))[:6]


def write_zip(stage: Path, prefix: str, output: Path, epoch: int, executables: set[str]) -> None:
    output.parent.mkdir(parents=True, exist_ok=True)
    timestamp = zip_timestamp(epoch)
    with zipfile.ZipFile(output, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for path in collect_entries(stage):
            relative = path.relative_to(stage)
            arcname = prefix + relative.as_posix() if relative.parts else prefix.rstrip("/")
            if path.is_dir():
                arcname = arcname.rstrip("/") + "/"
            info = zipfile.ZipInfo(arcname, date_time=timestamp)
            info.create_system = 3  # Unix, so external_attr carries the mode.
            mode = normalized_mode(path, relative, executables)
            kind = stat.S_IFDIR if path.is_dir() else stat.S_IFREG
            info.external_attr = (mode | kind) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            if path.is_dir():
                archive.writestr(info, b"")
            else:
                archive.writestr(info, path.read_bytes())


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def write_sums(out_dir: Path, archives: Sequence[Path]) -> Path:
    sums = out_dir / "SHA256SUMS"
    lines = [f"{sha256(path)}  {path.name}" for path in sorted(archives, key=lambda item: item.name)]
    write_text(sums, "\n".join(lines) + "\n")
    return sums


def parse_executables(raw: str | None, platform: str = "linux") -> list[str]:
    """Split --executables; only Windows changes the implicit default.

    Linux and macOS keep the historical default of whale_game alone, so their
    archives are byte-for-byte unchanged. A portable Windows release ships the
    editor as well by default.
    """
    if raw is None:
        raw = "whale_game,whale_editor" if platform == "windows" else "whale_game"
    executables = [item.strip() for item in raw.split(",") if item.strip()]
    if not executables:
        raise PackagingError("--executables must name at least one binary")
    return executables


def make_layout(args: argparse.Namespace) -> Layout:
    if not VERSION_PATTERN.match(args.version):
        raise PackagingError(f"version {args.version!r} is not MAJOR.MINOR.PATCH")
    return Layout(platform=args.platform, name=args.name, version=args.version, arch=args.arch)


def stage_artifact(args: argparse.Namespace, layout: Layout, out_dir: Path, epoch: int,
                   executables: Sequence[str]) -> Path:
    bin_dir = Path(args.bin_dir).resolve()
    if not bin_dir.is_dir():
        raise PackagingError(f"--bin-dir is not a directory: {bin_dir}")
    frameworks = [Path(item).resolve() for item in getattr(args, "framework", [])]
    icd = Path(args.vulkan_icd).resolve() if getattr(args, "vulkan_icd", None) else None
    if layout.platform != "macos" and (frameworks or icd is not None):
        raise PackagingError("--framework/--vulkan-icd are macOS-only options")
    if layout.platform == "linux":
        return stage_linux(layout, bin_dir, out_dir, executables, epoch, getattr(args, "strip", False))
    if layout.platform == "windows":
        return stage_windows(layout, bin_dir, out_dir, executables, epoch)
    return stage_macos(layout, bin_dir, out_dir, executables, epoch, args.identifier_prefix,
                       frameworks, icd, getattr(args, "strip", False))


def archive_artifact(layout: Layout, stage: Path, out_dir: Path, epoch: int,
                     executables: Sequence[str]) -> Path:
    if not stage.is_dir():
        raise PackagingError(f"stage directory not found: {stage}")
    out_dir.mkdir(parents=True, exist_ok=True)
    archive_path = out_dir / layout.archive_name
    names = executable_names(stage, layout, executables)
    if layout.platform == "linux":
        write_tar_gz(stage, layout.artifact_stem, archive_path, epoch, names)
    elif layout.platform == "windows":
        write_zip(stage, f"{layout.artifact_stem}/", archive_path, epoch, names)
    else:
        write_zip(stage, f"{layout.name}.app/", archive_path, epoch, names)
    return archive_path


def stage(args: argparse.Namespace) -> int:
    layout = make_layout(args)
    out_dir = Path(args.out_dir).resolve()
    epoch = source_date_epoch()
    executables = parse_executables(args.executables, layout.platform)
    out_dir.mkdir(parents=True, exist_ok=True)
    path = stage_artifact(args, layout, out_dir, epoch, executables)
    # A bare path on stdout lets signing scripts consume it without parsing logs.
    print(path)
    return 0


def archive(args: argparse.Namespace) -> int:
    layout = make_layout(args)
    out_dir = Path(args.out_dir).resolve()
    epoch = source_date_epoch()
    executables = parse_executables(args.executables, layout.platform)
    path = archive_artifact(layout, Path(args.stage).resolve(), out_dir, epoch, executables)
    sums = write_sums(out_dir, [path])
    log(f"archive: {path} ({path.stat().st_size} bytes)")
    log(f"sha256:  {sha256(path)}")
    log(f"sums:    {sums}")
    if args.verify:
        validate(layout.platform, path, executables, args.forbid_substring)
    return 0


def package(args: argparse.Namespace) -> int:
    layout = make_layout(args)
    out_dir = Path(args.out_dir).resolve()
    epoch = source_date_epoch()
    executables = parse_executables(args.executables, layout.platform)
    out_dir.mkdir(parents=True, exist_ok=True)
    stage_path = stage_artifact(args, layout, out_dir, epoch, executables)
    archive_path = archive_artifact(layout, stage_path, out_dir, epoch, executables)
    sums = write_sums(out_dir, [archive_path])
    log(f"archive: {archive_path} ({archive_path.stat().st_size} bytes)")
    log(f"sha256:  {sha256(archive_path)}")
    log(f"sums:    {sums}")
    if not args.keep_stage:
        shutil.rmtree(out_dir / "stage", ignore_errors=True)
    if args.verify:
        validate(layout.platform, archive_path, executables, args.forbid_substring)
    return 0


# ---------------------------------------------------------------------------
# Verification
# ---------------------------------------------------------------------------


@dataclass
class ArchiveEntry:
    name: str
    mode: int
    is_dir: bool
    data: bytes  # extracted payload; empty for directories


def tar_entries(path: Path) -> list[ArchiveEntry]:
    entries: list[ArchiveEntry] = []
    with tarfile.open(path, "r:gz") as archive:
        for member in archive.getmembers():
            data = archive.extractfile(member) if member.isfile() else None
            payload = data.read() if data is not None else b""
            entries.append(ArchiveEntry(member.name, member.mode, member.isdir(), payload))
    return entries


def zip_entries(path: Path) -> list[ArchiveEntry]:
    entries: list[ArchiveEntry] = []
    with zipfile.ZipFile(path) as archive:
        for info in archive.infolist():
            mode = (info.external_attr >> 16) & 0o7777
            payload = b"" if info.is_dir() else archive.read(info)
            entries.append(ArchiveEntry(info.filename, mode, info.is_dir(), payload))
    return entries


def load_entries(platform: str, artifact: Path) -> list[ArchiveEntry]:
    if not artifact.is_file():
        raise PackagingError(f"artifact not found: {artifact}")
    return tar_entries(artifact) if platform == "linux" else zip_entries(artifact)


def check_names(entries: Sequence[ArchiveEntry]) -> list[str]:
    errors: list[str] = []
    for entry in entries:
        name = entry.name
        if name.startswith("/") or name.startswith("\\") or re.match(r"^[A-Za-z]:", name):
            errors.append(f"absolute path in archive: {name}")
        if ".." in Path(name).parts:
            errors.append(f"parent traversal in archive: {name}")
        if "\\" in name:
            errors.append(f"backslash path separator in archive: {name}")
    names = [entry.name for entry in entries]
    if len(names) != len(set(names)):
        errors.append("duplicate entries in archive")
    return errors


def check_forbidden(entries: Sequence[ArchiveEntry]) -> list[str]:
    errors: list[str] = []
    for entry in entries:
        parts = set(Path(entry.name.rstrip("/")).parts)
        if parts & FORBIDDEN_SEGMENTS:
            errors.append(f"forbidden build artefact in archive: {entry.name}")
        if Path(entry.name.rstrip("/")).suffix.lower() in FORBIDDEN_SUFFIXES:
            errors.append(f"forbidden debug artefact in archive: {entry.name}")
    return errors


def find_entry(entries: Sequence[ArchiveEntry], name: str) -> ArchiveEntry | None:
    for entry in entries:
        if entry.name == name:
            return entry
    return None


def check_linux(entries: Sequence[ArchiveEntry], executables: Sequence[str]) -> list[str]:
    errors: list[str] = []
    names = {entry.name for entry in entries}
    roots = {name.split("/", 1)[0] for name in names if name}
    if len(roots) != 1:
        errors.append(f"expected one top-level directory, found {sorted(roots)}")
        return errors
    root = next(iter(roots))
    required = [f"{root}/{executable}" for executable in executables]
    required += [f"{root}/{item}" for item in REQUIRED_DATA]
    required.append(f"{root}/{LAUNCHER_NAME}")
    required.append(f"{root}/artifact.json")
    for name in required:
        if name not in names:
            errors.append(f"missing required entry: {name}")

    for executable in list(executables) + [LAUNCHER_NAME]:
        entry = find_entry(entries, f"{root}/{executable}")
        if entry is not None and not entry.mode & 0o111:
            errors.append(f"entry is not executable (mode {entry.mode:o}): {entry.name}")

    info = find_entry(entries, f"{root}/artifact.json")
    if info is not None:
        try:
            data = json.loads(info.data.decode("utf-8"))
        except (json.JSONDecodeError, UnicodeDecodeError) as error:
            errors.append(f"artifact.json is not valid JSON: {error}")
            return errors
        for key in ("schema", "name", "version", "platform", "arch"):
            if key not in data:
                errors.append(f"artifact.json is missing {key}")
        if data.get("platform") != "linux":
            errors.append(f"artifact.json platform is {data.get('platform')!r}, expected 'linux'")
    return errors


def check_macos(entries: Sequence[ArchiveEntry], executables: Sequence[str]) -> list[str]:
    errors: list[str] = []
    names = {entry.name for entry in entries}
    roots = {name.split("/", 1)[0] for name in names if name}
    if len(roots) != 1 or not next(iter(roots)).endswith(".app"):
        errors.append(f"expected one .app bundle at the archive root, found {sorted(roots)}")
        return errors
    bundle = next(iter(roots))
    contents = f"{bundle}/Contents"
    required = [
        f"{contents}/Info.plist",
        f"{contents}/PkgInfo",
        f"{contents}/MacOS/{executables[0]}",
        f"{contents}/Resources/artifact.json",
    ]
    required += [f"{contents}/Resources/{item}" for item in REQUIRED_DATA]
    for name in required:
        if name not in names:
            errors.append(f"missing required entry: {name}")

    for executable in executables:
        entry = find_entry(entries, f"{contents}/MacOS/{executable}")
        if entry is not None and not entry.mode & 0o111:
            errors.append(f"bundle binary is not executable (mode {entry.mode:o}): {entry.name}")

    plist_entry = find_entry(entries, f"{contents}/Info.plist")
    if plist_entry is not None:
        try:
            plist = plistlib.loads(plist_entry.data)
        except Exception as error:  # plistlib raises several parser types
            errors.append(f"Info.plist is not a valid property list: {error}")
            return errors
        expected = {
            "CFBundlePackageType": "APPL",
            "CFBundleExecutable": executables[0],
            "LSMinimumSystemVersion": "13.0",
            "NSHighResolutionCapable": True,
        }
        for key, value in expected.items():
            if plist.get(key) != value:
                errors.append(f"Info.plist {key} is {plist.get(key)!r}, expected {value!r}")
        identifier = plist.get("CFBundleIdentifier", "")
        if not re.match(r"^[A-Za-z0-9.-]+$", identifier or ""):
            errors.append(f"Info.plist CFBundleIdentifier is invalid: {identifier!r}")
        short_version = plist.get("CFBundleShortVersionString", "")
        if not VERSION_PATTERN.match(short_version or ""):
            errors.append(f"Info.plist CFBundleShortVersionString is invalid: {short_version!r}")
    return errors


def check_windows(entries: Sequence[ArchiveEntry], executables: Sequence[str]) -> list[str]:
    """Validate the portable Windows ZIP layout (shared checks live in validate())."""
    errors: list[str] = []
    names = {entry.name for entry in entries}
    roots = {name.split("/", 1)[0] for name in names if name}
    if len(roots) != 1:
        errors.append(f"expected one top-level directory, found {sorted(roots)}")
        return errors
    root = next(iter(roots))
    required = [f"{root}/{windows_executable_name(name)}" for name in executables]
    required += [f"{root}/{item}" for item in REQUIRED_DATA]
    required.append(f"{root}/artifact.json")
    if ships_windows_editor(executables):
        required.append(f"{root}/{WINDOWS_LAUNCHER_NAME}")
    for name in required:
        if name not in names:
            errors.append(f"missing required entry: {name}")

    for entry in entries:
        name = entry.name.rstrip("/")
        stem = Path(name).stem
        if WINDOWS_TEST_BINARY.match(stem):
            errors.append(f"forbidden test binary in archive: {entry.name}")
        if Path(name).name.lower() == "vulkan-1.dll":
            errors.append(f"vulkan-1.dll must not ship (it comes from the GPU driver): {entry.name}")

    info = find_entry(entries, f"{root}/artifact.json")
    if info is not None:
        try:
            data = json.loads(info.data.decode("utf-8"))
        except (json.JSONDecodeError, UnicodeDecodeError) as error:
            errors.append(f"artifact.json is not valid JSON: {error}")
            return errors
        for key in ("schema", "name", "version", "platform", "arch"):
            if key not in data:
                errors.append(f"artifact.json is missing {key}")
        if data.get("platform") != "windows":
            errors.append(f"artifact.json platform is {data.get('platform')!r}, expected 'windows'")
    return errors


def check_forbidden_substrings(entries: Sequence[ArchiveEntry], needles: Sequence[str]) -> list[str]:
    errors: list[str] = []
    encoded = [(needle, needle.encode("utf-8")) for needle in needles if needle]
    for entry in entries:
        if entry.is_dir:
            continue
        for needle, raw in encoded:
            if raw in entry.data:
                errors.append(f"developer path {needle!r} leaked into {entry.name}")
    return errors


def validate(platform: str, artifact: Path, executables: Sequence[str],
             forbidden_substrings: Sequence[str]) -> None:
    entries = load_entries(platform, artifact)
    errors = check_names(entries)
    errors += check_forbidden(entries)
    errors += check_forbidden_substrings(entries, forbidden_substrings)
    if platform == "linux":
        errors += check_linux(entries, executables)
    elif platform == "macos":
        errors += check_macos(entries, executables)
    elif platform == "windows":
        errors += check_windows(entries, executables)
    else:
        raise PackagingError(f"unsupported platform: {platform}")
    if errors:
        for error in errors:
            print(f"[verify] error: {error}", file=sys.stderr)
        raise PackagingError(f"{len(errors)} verification error(s) in {artifact.name}")
    log(f"verified {artifact.name} ({len(entries)} entries)")


def verify(args: argparse.Namespace) -> int:
    executables = parse_executables(args.executables, args.platform)
    validate(args.platform, Path(args.artifact), executables, args.forbid_substring)
    return 0


def add_layout_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--platform", required=True, choices=("linux", "macos", "windows"))
    parser.add_argument("--out-dir", required=True, help="destination for archives and SHA256SUMS")
    parser.add_argument("--name", default="whale")
    parser.add_argument("--version", default="0.1.0")
    parser.add_argument("--arch", default=None, help="x86_64, arm64, universal, or x64 (Windows)")
    parser.add_argument("--executables", default=None,
                        help="comma-separated binaries copied into the artifact "
                             "(default: whale_game, plus whale_editor on Windows)")
    parser.add_argument("--forbid-substring", action="append", default=[],
                        help="fail verification if this byte sequence appears in any archived file")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    subparsers = parser.add_subparsers(dest="command", required=True)

    package_parser = subparsers.add_parser("package", help="stage, archive, and optionally verify")
    add_layout_arguments(package_parser)
    package_parser.add_argument("--bin-dir", required=True,
                                help="directory containing the built binaries")
    package_parser.add_argument("--identifier-prefix", default="com.whale",
                                help="CFBundleIdentifier prefix (macOS)")
    package_parser.add_argument("--framework", action="append", default=[],
                                help="dylib to embed in Contents/Frameworks (macOS, repeatable)")
    package_parser.add_argument("--vulkan-icd", default=None,
                                help="Vulkan ICD json whose library_path is rewritten (macOS)")
    package_parser.add_argument("--keep-stage", action="store_true", help="keep the staged tree")
    package_parser.add_argument("--strip", action="store_true",
                                help="strip staged binaries (strip --strip-unneeded / strip -x)")
    package_parser.add_argument("--verify", action="store_true",
                                help="verify the archive after writing")
    package_parser.set_defaults(func=package)

    stage_parser = subparsers.add_parser("stage", help="stage a tree without archiving (for signing)")
    add_layout_arguments(stage_parser)
    stage_parser.add_argument("--bin-dir", required=True)
    stage_parser.add_argument("--identifier-prefix", default="com.whale")
    stage_parser.add_argument("--framework", action="append", default=[])
    stage_parser.add_argument("--vulkan-icd", default=None)
    stage_parser.add_argument("--strip", action="store_true",
                              help="strip staged binaries before signing")
    stage_parser.set_defaults(func=stage)

    archive_parser = subparsers.add_parser("archive", help="archive an existing stage tree")
    add_layout_arguments(archive_parser)
    archive_parser.add_argument("--stage", required=True, help="stage directory from `stage`")
    archive_parser.add_argument("--verify", action="store_true")
    archive_parser.set_defaults(func=archive)

    verify_parser = subparsers.add_parser("verify", help="validate an existing archive")
    verify_parser.add_argument("--platform", required=True, choices=("linux", "macos", "windows"))
    verify_parser.add_argument("--artifact", required=True)
    verify_parser.add_argument("--executables", default=None)
    verify_parser.add_argument("--forbid-substring", action="append", default=[])
    verify_parser.set_defaults(func=verify)
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if hasattr(args, "arch") and args.arch is None:
        if args.platform == "macos":
            args.arch = "universal"
        elif args.platform == "windows":
            args.arch = "x64"
        else:
            args.arch = "x86_64"
    try:
        return args.func(args)
    except PackagingError as error:
        print(f"[package] error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
