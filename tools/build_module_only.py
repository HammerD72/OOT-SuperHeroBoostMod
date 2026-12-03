"""Rebuild only the compiled module (subsdk9 + ours.ips) of each variant and drop it into app/payload.

make_release.py rebuilds the whole payload (button textures, romfs options ...), which needs the full game dump.
A code-only change (core/, features/) needs none of that: this script stages the published payload first
(tools/ci_payload.py downloads it when app/payload is missing) and then replaces just the modules.

    python tools/build_module_only.py                 # standalone (emulators) + relink
    python tools/build_module_only.py relink          # one variant

Needs what build_core.py needs: the LLVM tools (SHB_LLVM) and the game's original `main` (SHB_STOCK_MAIN).
"""
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from make_release import BUILD_ID, VARIANT_ARGS, VARIANTS  # noqa: E402

PAYLOAD = ROOT / "app" / "payload"


def main() -> int:
    names = sys.argv[1:] or list(VARIANTS)
    for n in names:
        if n not in VARIANTS:
            raise SystemExit(f"unknown variant {n!r} (one of {', '.join(VARIANTS)})")
    if not (PAYLOAD / "button_romfs").exists():
        subprocess.run([sys.executable, str(ROOT / "tools" / "ci_payload.py")], check=True, cwd=ROOT)
    man_path = PAYLOAD / "manifest.json"
    man = json.loads(man_path.read_text()) if man_path.exists() else {"build_id": BUILD_ID, "variants": {}}
    man.setdefault("variants", {})
    for name in names:
        base = VARIANTS[name]
        # same arguments as make_release.py, so the module matches a release build
        subprocess.run([sys.executable, str(ROOT / "tools" / "build_core.py"), *VARIANT_ARGS[name],
                        "--base", base], check=True, cwd=ROOT)
        src = ROOT / "build" / "native" / "exefs"
        d = PAYLOAD / name
        d.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src / "subsdk9", d / "subsdk9")
        shutil.copy2(src / f"{BUILD_ID}.ips", d / "ours.ips")
        man["variants"][name] = {"base": base, "sha256": hashlib.sha256((d / "subsdk9").read_bytes()).hexdigest()}
        print(f"staged {d / 'subsdk9'}")
    man_path.write_text(json.dumps(man, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
