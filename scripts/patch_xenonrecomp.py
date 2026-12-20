"""Patches the XenonRecomp submodule with the XDroid360 games' one recompiler patch script:
recomp/scripts/patch_recompiler.py of the public DAORecomp fork, at a pinned commit (the same
script builds the launcher's libxenonrecomp.so, so SoD's code is recompiled exactly as on the
phone). It includes the Mass Effect VMX and guest memory barrier fixes, the timebase hook in
ppc_context.h, the Xenon disassembler dialect and absolute config paths.

Use the local XDroid360 recomp submodule when it contains the exact patch, including in a
shallow checkout. The GitHub fallback uses the original commit and the same SHA-256 check.
Idempotent: patch_recompiler.py keeps each file's
pristine original next to it (.orig) and re-patches from that.

usage: python scripts/patch_xenonrecomp.py [<XenonRecomp checkout>]   (default: ./XenonRecomp)
"""
import hashlib
import importlib.util
import os
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REPO = "udarmolota/Dragon-Age-Origins-Recomp-Android"
COMMIT = "b7bd9be312a2160b03592b5b0177047629c36d45"
SCRIPT = "scripts/patch_recompiler.py"
SHA256 = "73c9c1bb955d76cd709f0bf510e73694be404a821f6a1ff57d342d2ac7ec9e10"
XENONRECOMP_COMMIT = "ddd128bcca99fe8bfbb99bea583c972351fa6ace"


def fetch():
    """Reuse the pinned patch even in a shallow checkout of a newer renderer."""
    local = ROOT / "build" / "deps" / "XDroid360"
    default = local if (local / "recomp").is_dir() else ROOT.parent.parent / "DAO"
    recomp = Path(os.environ.get("XDROID360_ROOT", default)) / "recomp"
    if (recomp / ".git").exists():
        for revision in (COMMIT, "HEAD"):
            r = subprocess.run(["git", "-C", str(recomp), "show", f"{revision}:{SCRIPT}"], capture_output=True)
            if r.returncode == 0 and hashlib.sha256(r.stdout).hexdigest() == SHA256:
                return r.stdout
    url = f"https://raw.githubusercontent.com/{REPO}/{COMMIT}/{SCRIPT}"
    with urllib.request.urlopen(url, timeout=60) as response:
        return response.read()


def main():
    checkout = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "XenonRecomp"
    head = subprocess.run(["git", "-C", str(checkout), "rev-parse", "HEAD"], capture_output=True, text=True)
    if head.returncode != 0 or head.stdout.strip() != XENONRECOMP_COMMIT:
        sys.exit(f"{checkout} isn't XenonRecomp at {XENONRECOMP_COMMIT} (git submodule update --init --recursive)")
    data = fetch()
    if hashlib.sha256(data).hexdigest() != SHA256:
        sys.exit(f"{SCRIPT} at {COMMIT} doesn't match its pinned sha256")
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "patch_recompiler.py"
        path.write_bytes(data)
        spec = importlib.util.spec_from_file_location("patch_recompiler", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.patch(str(checkout / "XenonRecomp" / "recompiler.cpp"))
    print(f"XenonRecomp patched with {REPO}@{COMMIT[:7]}:{SCRIPT}")


if __name__ == "__main__":
    main()
