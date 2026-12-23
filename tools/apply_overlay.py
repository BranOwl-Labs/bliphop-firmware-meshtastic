#!/usr/bin/env python3
"""
Cross-platform installer that applies BlipHop's C99 bliphop_core library,
Meshtastic overlay sources, OEM boot logo prefs, and upstream_hooks.patch
into a meshtastic/firmware checkout.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import shutil
import subprocess
import sys


def merge_user_prefs(oem_prefs_path: pathlib.Path, target_user_prefs: pathlib.Path) -> None:
    if not oem_prefs_path.is_file() or not target_user_prefs.is_file():
        return
    oem_prefs = json.loads(oem_prefs_path.read_text(encoding="utf-8"))
    jsonc = target_user_prefs.read_text(encoding="utf-8")
    for key, val in oem_prefs.items():
        escaped = str(val).replace("\\", "\\\\").replace('"', '\\"')
        line = f'  "{key}": "{escaped}",'
        pattern = re.compile(
            rf'^[ \t]*(?://[ \t]*)?"{re.escape(key)}"[ \t]*:[^\r\n]*',
            re.MULTILINE,
        )
        if pattern.search(jsonc):
            jsonc = pattern.sub(lambda _: line, jsonc, count=1)
        else:
            jsonc = re.sub(r"\r?\n\}\s*$", f",\n{line}\n}}\n", jsonc, count=1)
    target_user_prefs.write_text(jsonc, encoding="utf-8", newline="\n")


def apply_hooks_patch(meshtastic_dir: pathlib.Path, patch_path: pathlib.Path) -> None:
    if not patch_path.is_file():
        raise FileNotFoundError(f"Missing upstream patch file: {patch_path}")

    # Idempotent check: if the patch is already applied, skip cleanly.
    rev_check = subprocess.run(
        ["git", "-C", str(meshtastic_dir), "apply", "--reverse", "--check", str(patch_path)],
        capture_output=True,
        text=True,
    )
    if rev_check.returncode == 0:
        print("upstream_hooks.patch already applied — skipping.")
        return

    apply_res = subprocess.run(
        ["git", "-C", str(meshtastic_dir), "apply", "--whitespace=nowarn", str(patch_path)],
        capture_output=True,
        text=True,
    )
    if apply_res.returncode != 0:
        raise RuntimeError(
            f"Failed to apply {patch_path} to {meshtastic_dir}:\n{apply_res.stderr or apply_res.stdout}"
        )
    print("Applied upstream_hooks.patch cleanly.")


def main() -> int:
    parser = argparse.ArgumentParser(description="Apply BlipHop overlay into a meshtastic/firmware checkout.")
    parser.add_argument("meshtastic_dir", type=pathlib.Path, help="Path to meshtastic/firmware checkout")
    parser.add_argument(
        "--skip-patch",
        action="store_true",
        help="Skip applying meshtastic_overlay/upstream_hooks.patch",
    )
    args = parser.parse_args()

    repo_root = pathlib.Path(__file__).resolve().parent.parent
    core_src = repo_root / "lib" / "bliphop_core"
    overlay_src = repo_root / "meshtastic_overlay"
    meshtastic_dir = args.meshtastic_dir.resolve()

    if not (meshtastic_dir / "platformio.ini").is_file():
        print(f"ERROR: {meshtastic_dir} does not look like a meshtastic/firmware checkout.", file=sys.stderr)
        return 1

    # 1. Sync lib/bliphop_core (remove legacy lib/pictomesh_core if present)
    old_core_dst = meshtastic_dir / "lib" / "pictomesh_core"
    if old_core_dst.exists():
        shutil.rmtree(old_core_dst)

    core_dst = meshtastic_dir / "lib" / "bliphop_core"
    if core_dst.exists():
        shutil.rmtree(core_dst)
    core_dst.mkdir(parents=True, exist_ok=True)
    shutil.copytree(core_src / "include", core_dst / "include")
    shutil.copytree(core_src / "src", core_dst / "src")
    shutil.copy2(core_src / "library.json", core_dst / "library.json")

    # 2. Copy overlay C/C++ sources into src/
    shutil.copytree(overlay_src / "src", meshtastic_dir / "src", dirs_exist_ok=True)

    # 3. Merge OEM boot logo userPrefs
    merge_user_prefs(overlay_src / "userPrefs.pictomesh.json", meshtastic_dir / "userPrefs.jsonc")

    # 4. Apply upstream wiring hooks patch (unless skipped)
    if not args.skip_patch:
        apply_hooks_patch(meshtastic_dir, overlay_src / "upstream_hooks.patch")

    print(f"Installed bliphop_core + Meshtastic overlay into {meshtastic_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
