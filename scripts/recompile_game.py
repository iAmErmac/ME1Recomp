"""Generate Android/PC PPC sources from a supported local Mass Effect executable."""

import argparse
import hashlib
import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INPUT_HASH = ROOT / "android/profile/inputs/default.xex.sha256"
CONFIG = ROOT / "config/ME1.toml"
SWITCH_TABLE = CONFIG.with_name("ME1_switch_tables.toml")
GENERATED_FILES = (
    "ppc_config.h",
    "ppc_context.h",
    "ppc_recomp_shared.h",
    "ppc_func_mapping.cpp",
)


def write_config(directory, executable, output):
    text = CONFIG.read_text(encoding="utf-8")
    # The patched recompiler resolves absolute paths without adding the config directory.
    for key, path in (("file_path", executable), ("out_directory_path", output)):
        value = json.dumps(path.as_posix(), ensure_ascii=False)
        text, count = re.subn(rf"^{key}\s*=[^\n]*", lambda _: f"{key} = {value}", text, flags=re.M)
        if count != 1:
            raise ValueError(f"{CONFIG.name} must define {key} once")
    shutil.copyfile(SWITCH_TABLE, directory / SWITCH_TABLE.name)
    config = directory / CONFIG.name
    config.write_text(text, encoding="utf-8", newline="\n")
    return config


def generate(game_root, recompiler, context, output):
    executable = game_root.resolve() / "default.xex"
    if not executable.is_file():
        raise ValueError(f"Expected default.xex in the extracted game directory: {game_root}")
    expected = INPUT_HASH.read_text(encoding="ascii").strip()
    with executable.open("rb") as game:
        actual = hashlib.file_digest(game, "sha256").hexdigest()
    if actual != expected:
        raise ValueError(f"Unsupported default.xex SHA-256 {actual}. Expected {expected}.")

    recompiler, context = recompiler.resolve(), context.resolve()
    for path in (recompiler, context):
        if not path.is_file():
            raise ValueError(f"Required host build file missing: {path}")

    output = output.parent.resolve() / output.name
    if output.exists() or output.is_symlink():
        raise ValueError(f"Output already exists: {output}. Choose a new directory.")
    if output.is_relative_to(ROOT):
        ignored = subprocess.run(
            ["git", "-C", str(ROOT), "check-ignore", "--quiet", "--", str(output)],
            check=False,
        )
        if ignored.returncode != 0:
            raise ValueError("Output inside the checkout must be ignored by Git")
    output.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix=".me1-codegen-", dir=output.parent) as temporary:
        directory = Path(temporary)
        generated = directory / "ppc"
        generated.mkdir()
        config = write_config(directory, executable, generated)
        subprocess.run([str(recompiler), str(config), str(context)], cwd=directory, check=True)
        missing = [
            name for name in GENERATED_FILES
            if not (generated / name).is_file() or (generated / name).stat().st_size == 0
        ]
        if not any(generated.glob("ppc_recomp.*.cpp")):
            missing.append("ppc_recomp.*.cpp")
        if missing:
            raise ValueError("XenonRecomp did not produce: " + ", ".join(missing))
        generated.rename(output)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game-dir", required=True, type=Path, help="Extracted game directory")
    parser.add_argument("--recompiler", required=True, type=Path, help="Patched host XenonRecomp executable")
    parser.add_argument("--context", required=True, type=Path, help="Matching patched ppc_context.h")
    parser.add_argument("--output", type=Path, default=ROOT / "build/ppc", help="New output directory (default: build/ppc)")
    args = parser.parse_args()
    try:
        output = generate(args.game_dir, args.recompiler, args.context, args.output)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"error: {error}\n")
    print(f"Generated PPC sources in {output}")


if __name__ == "__main__":
    main()
