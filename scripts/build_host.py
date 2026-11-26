"""Build the pinned XenonRecomp host executable without game data.

The checked-out XenonRecomp submodule is never patched in place. A local Git clone is
staged below ``build/xenonrecomp/source`` and its already-initialized dependency
submodules are copied from local Git archives before the two existing patches run.

Usage: python -I scripts/build_host.py [--generator "Visual Studio 17 2022"]
"""

from __future__ import annotations

import argparse
import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile


ROOT = Path(__file__).resolve().parent.parent
XENON_SOURCE = ROOT / "XenonRecomp"
BUILD_ROOT = ROOT / "build" / "xenonrecomp"
STAGED_SOURCE = BUILD_ROOT / "source"
CMAKE_BUILD = BUILD_ROOT / "cmake"
XENON_COMMIT = "ddd128bcca99fe8bfbb99bea583c972351fa6ace"
CONFIGURATION = "Release"


def command_text(args: list[object]) -> str:
    return " ".join(str(arg) for arg in args)


def run(
    args: list[object], *, cwd: Path | None = None, env: dict[str, str] | None = None
) -> subprocess.CompletedProcess[str]:
    print(">", command_text(args))
    return subprocess.run([str(arg) for arg in args], cwd=cwd, check=True, text=True, env=env)


def output(args: list[object], *, cwd: Path | None = None) -> str:
    return subprocess.check_output([str(arg) for arg in args], cwd=cwd, text=True).strip()


def raw_output(args: list[object], *, cwd: Path | None = None) -> str:
    return subprocess.check_output([str(arg) for arg in args], cwd=cwd, text=True)


def fail(message: str) -> None:
    raise SystemExit(f"error: {message}")


def require_ignored_build_tree() -> None:
    check = subprocess.run(
        ["git", "-C", str(ROOT), "check-ignore", "--no-index", "-q", "build/xenonrecomp"],
        check=False,
    )
    if check.returncode != 0:
        fail("build/xenonrecomp is not ignored by the primary repository")


def check_clean_checkout() -> list[tuple[str, str]]:
    if output(["git", "-C", str(XENON_SOURCE), "rev-parse", "HEAD"]) != XENON_COMMIT:
        fail(f"{XENON_SOURCE} is not XenonRecomp at {XENON_COMMIT}")
    if output(["git", "-C", str(XENON_SOURCE), "status", "--porcelain"]):
        fail(f"{XENON_SOURCE} has local changes; refusing to patch it")

    modules: list[tuple[str, str]] = []
    status = raw_output(["git", "-C", str(XENON_SOURCE), "submodule", "status", "--recursive"])
    for line in status.splitlines():
        if not line:
            continue
        marker = line[0]
        fields = line[1:].strip().split()
        if marker in "-+U" or len(fields) < 2:
            fail(f"XenonRecomp dependency is not initialized at its pinned revision: {line}")
        commit, path = fields[0], fields[1]
        module = XENON_SOURCE / path
        if output(["git", "-C", str(module), "rev-parse", "HEAD"]) != commit:
            fail(f"{module} is not at submodule revision {commit}")
        if output(["git", "-C", str(module), "status", "--porcelain"]):
            fail(f"{module} has local changes; refusing to archive it")
        modules.append((commit, path))
    return modules


def archive_module(commit: str, relative_path: str, destination: Path) -> None:
    module = XENON_SOURCE / relative_path
    archive = subprocess.check_output(
        ["git", "-C", str(module), "archive", "--format=tar", commit]
    )
    destination.mkdir(parents=True, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:") as tar:
        tar.extractall(destination, filter="data")


def stage_source(modules: list[tuple[str, str]]) -> None:
    if STAGED_SOURCE.exists():
        if not STAGED_SOURCE.is_dir() or not (STAGED_SOURCE / ".git").exists():
            fail(f"{STAGED_SOURCE} is a partial or unowned staging tree; remove it manually")
        if output(["git", "-C", str(STAGED_SOURCE), "rev-parse", "HEAD"]) != XENON_COMMIT:
            fail(f"{STAGED_SOURCE} is not the pinned XenonRecomp staging tree; remove it manually")
        for _, relative_path in modules:
            dependency = STAGED_SOURCE / relative_path
            if not dependency.is_dir() or not any(dependency.iterdir()):
                fail(f"{dependency} is incomplete; remove the staging tree manually")
        print(f"reusing staged source: {STAGED_SOURCE}")
        return
    STAGED_SOURCE.parent.mkdir(parents=True, exist_ok=True)

    run(["git", "clone", "--local", "--no-checkout", str(XENON_SOURCE), str(STAGED_SOURCE)])
    run(["git", "-C", str(STAGED_SOURCE), "checkout", "--detach", XENON_COMMIT])
    for commit, relative_path in modules:
        destination = STAGED_SOURCE / relative_path
        if destination.exists():
            if not destination.is_dir() or any(destination.iterdir()):
                fail(f"{destination} is a partial or unowned dependency tree; remove it manually")
        archive_module(commit, relative_path, destination)


def patch_source() -> None:
    patch_dir = ROOT / "scripts"
    run([sys.executable, "-I", patch_dir / "patch_xenonrecomp.py", STAGED_SOURCE])
    run([sys.executable, "-I", patch_dir / "patch_xenonrecomp_me1.py", STAGED_SOURCE])


def find_tool_from_sdk(tool_name: str, relative: str) -> Path | None:
    candidates: list[Path] = []
    for variable in ("ANDROID_NDK_HOME", "ANDROID_NDK_ROOT"):
        value = os.environ.get(variable)
        if value:
            candidates.append(Path(value) / relative)
    for variable in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        value = os.environ.get(variable)
        if value:
            candidates.extend(sorted(Path(value).glob(f"ndk/*/{relative}"), reverse=True))
            candidates.extend(sorted(Path(value).glob(f"cmake/*/{tool_name}"), reverse=True))
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def find_clang_cl() -> Path:
    configured = os.environ.get("ME1_HOST_CLANG_CL")
    if configured and Path(configured).is_file():
        return Path(configured)
    on_path = shutil.which("clang-cl")
    if on_path:
        return Path(on_path)
    found = find_tool_from_sdk(
        "clang-cl.exe", "toolchains/llvm/prebuilt/windows-x86_64/bin/clang-cl.exe"
    )
    if found:
        return found
    fail("clang-cl not found; set ME1_HOST_CLANG_CL or install/use an Android NDK or LLVM")


def find_ninja() -> Path:
    configured = os.environ.get("ME1_HOST_NINJA")
    if configured and Path(configured).is_file():
        return Path(configured)
    on_path = shutil.which("ninja")
    if on_path:
        return Path(on_path)
    for variable in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        value = os.environ.get(variable)
        if value:
            for candidate in sorted(Path(value).glob("cmake/*/bin/ninja.exe"), reverse=True):
                if candidate.is_file():
                    return candidate
    fail("ninja not found; set ME1_HOST_NINJA or install Ninja/CMake")


def find_vsdevcmd() -> Path | None:
    configured = os.environ.get("ME1_HOST_VSDEVCMD")
    if configured and Path(configured).is_file():
        return Path(configured)
    vswhere_candidates = []
    for variable in ("ProgramFiles(x86)", "ProgramFiles"):
        value = os.environ.get(variable)
        if value:
            vswhere_candidates.append(Path(value) / "Microsoft Visual Studio/Installer/vswhere.exe")
    for vswhere in vswhere_candidates:
        if not vswhere.is_file():
            continue
        installation = subprocess.check_output(
            [str(vswhere), "-latest", "-products", "*", "-requires",
             "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
            text=True,
        ).strip()
        if installation:
            candidate = Path(installation) / "Common7/Tools/VsDevCmd.bat"
            if candidate.is_file():
                return candidate
    return None


def load_vs_environment() -> dict[str, str]:
    environment = os.environ.copy()
    if shutil.which("link.exe") and os.environ.get("INCLUDE") and os.environ.get("LIB"):
        return environment
    batch = find_vsdevcmd()
    if batch is None:
        fail("Visual Studio C++ tools not found; set ME1_HOST_VSDEVCMD or load VsDevCmd first")
    command = f'call "{batch}" -arch=x64 -host_arch=x64 >nul && set'
    cmd_environment = subprocess.check_output(f"cmd.exe /d /c {command}", text=True)
    for line in cmd_environment.splitlines():
        if "=" in line and not line.startswith("="):
            name, value = line.split("=", 1)
            if name.startswith("GIT_CONFIG_"):
                continue
            environment[name] = value
    for name in list(environment):
        if name.startswith("GIT_CONFIG_"):
            environment.pop(name)
    return environment


def configure_and_build(generator: str, jobs: int | None) -> Path:
    if CMAKE_BUILD.exists():
        if not CMAKE_BUILD.is_dir() or not (CMAKE_BUILD / "CMakeCache.txt").is_file():
            fail(f"{CMAKE_BUILD} is a partial or unowned CMake tree; remove it manually")
        print(f"reusing CMake tree: {CMAKE_BUILD}")
    CMAKE_BUILD.parent.mkdir(parents=True, exist_ok=True)

    build_environment = None
    configure = ["cmake", "-S", STAGED_SOURCE, "-B", CMAKE_BUILD, "-G", generator]
    if "Ninja" in generator and os.name == "nt":
        clang_cl = find_clang_cl()
        ninja = find_ninja()
        build_environment = load_vs_environment()
        print(f"compiler: {clang_cl}")
        print(f"build tool: {ninja}")
        configure.extend([
            "-DCMAKE_MAKE_PROGRAM=" + str(ninja),
            "-DCMAKE_C_COMPILER=" + str(clang_cl),
            "-DCMAKE_CXX_COMPILER=" + str(clang_cl),
            "-DCMAKE_C_COMPILER_TARGET=x86_64-pc-windows-msvc",
            "-DCMAKE_CXX_COMPILER_TARGET=x86_64-pc-windows-msvc",
            "-DCMAKE_BUILD_TYPE=" + CONFIGURATION,
        ])
    elif "Visual Studio" in generator:
        configure.extend(["-A", "x64"])
    run(configure, env=build_environment)

    build = ["cmake", "--build", CMAKE_BUILD, "--config", CONFIGURATION, "--target", "XenonRecomp"]
    if jobs is not None:
        build.extend(["--parallel", jobs])
    else:
        build.append("--parallel")
    run(build, env=build_environment)

    candidates = sorted(CMAKE_BUILD.rglob("XenonRecomp.exe"))
    if not candidates:
        fail(f"CMake completed but no XenonRecomp.exe was found below {CMAKE_BUILD}")
    return candidates[0]


def check_executable(executable: Path) -> None:
    data = executable.read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        fail(f"{executable} is not a PE executable")
    pe_offset = int.from_bytes(data[0x3C:0x40], "little")
    if data[pe_offset : pe_offset + 4] != b"PE\0\0":
        fail(f"{executable} has no PE signature")
    machine = int.from_bytes(data[pe_offset + 4 : pe_offset + 6], "little")
    if machine != 0x8664:
        fail(f"{executable} has unexpected PE machine 0x{machine:04X}")
    print(f"architecture: x86-64 (PE machine 0x{machine:04X})")

    probe = subprocess.run([str(executable)], capture_output=True, text=True, check=False)
    usage = probe.stdout + probe.stderr
    if probe.returncode != 0 or "Usage: XenonRecomp" not in usage:
        fail(f"{executable} did not show usage with no arguments (exit {probe.returncode})")
    print("usage: no-argument probe returned the XenonRecomp usage text")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    default_generator = "Ninja"
    parser.add_argument("--generator", default=default_generator, help="CMake generator")
    parser.add_argument("--jobs", type=int, help="parallel build jobs (default: CMake default)")
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    if not XENON_SOURCE.is_dir():
        fail(f"missing XenonRecomp submodule: {XENON_SOURCE}")
    require_ignored_build_tree()
    modules = check_clean_checkout()
    free = shutil.disk_usage(ROOT).free / (1024**3)
    print(f"build tree: {BUILD_ROOT} (free space: {free:.1f} GiB)")
    stage_source(modules)
    patch_source()
    executable = configure_and_build(args.generator, args.jobs)
    check_executable(executable)
    if output(["git", "-C", str(XENON_SOURCE), "status", "--porcelain"]):
        fail(f"{XENON_SOURCE} changed unexpectedly")
    print(f"ok: {executable}")


if __name__ == "__main__":
    main()
