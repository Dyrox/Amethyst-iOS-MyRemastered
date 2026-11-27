#!/usr/bin/env python3
"""Ad-hoc sign the assembled iOS payload, after all Mach-O edits."""
from pathlib import Path
import plistlib
import subprocess
import sys

def sign(path, *flags):
    subprocess.run(["codesign", "--force", "--sign", "-", "--timestamp=none", *flags, str(path)], check=True)

def main():
    app = Path(sys.argv[1]).resolve()
    entitlements = Path(sys.argv[2]).resolve()
    with (app / "Info.plist").open("rb") as f:
        executable = app / plistlib.load(f)["CFBundleExecutable"]
    frameworks = sorted(app.rglob("*.framework"), key=lambda p: -len(p.parts))
    for p in app.rglob("*"):
        if p.is_symlink() or not p.is_file() or p == executable:
            continue
        with p.open("rb") as f:
            header = f.read(8)
        if header[:4] in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe") or (
            header[:4] == b"\xca\xfe\xba\xbe" and 0 < int.from_bytes(header[4:], "big") < 32
        ):
            sign(p)
    for framework in frameworks:
        sign(framework)
    sign(app, "--entitlements", str(entitlements), "--generate-entitlement-der")
    subprocess.run(["codesign", "--verify", "--deep", "--strict", str(app)], check=True)

if __name__ == "__main__":
    main()
