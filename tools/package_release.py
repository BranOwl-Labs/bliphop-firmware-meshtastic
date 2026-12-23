#!/usr/bin/env python3
"""
Packages built Meshtastic nRF52840 firmware outputs into verified BlipHop GitHub Release assets:
  - bliphop-<board>-<version>-ota.zip  (Nordic BLE DFU zip + bliphop_meta.json)
  - bliphop-<board>-<version>.uf2      (USB drag-and-drop image, when present)
  - manifest.json                      (consumed by BlipHop Android FirmwareReleaseClient)
  - SHA256SUMS.txt                     (standard sha256sum checksum list)
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import shutil
import sys
import zipfile


DEFAULT_BOARDS = [
    "heltec-mesh-pocket-5000-inkhud",
    "heltec-mesh-pocket-10000-inkhud",
    "tracker-t1000-e",
    "rak4631",
]


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def pick_newest(directory: pathlib.Path, pattern: str) -> pathlib.Path | None:
    matches = sorted(directory.glob(pattern), key=lambda p: p.stat().st_mtime, reverse=True)
    return matches[0] if matches else None


def verify_and_repack_dfu_zip(
    src_zip: pathlib.Path,
    dst_zip: pathlib.Path,
    board: str,
    version: str,
    upstream_version: str,
    upstream_commit: str,
) -> None:
    with zipfile.ZipFile(src_zip, "r") as zin:
        names = zin.namelist()
        manifest_entry = next(
            (n for n in names if n.lower() == "manifest.json" or n.lower().endswith("/manifest.json")),
            None,
        )
        if not manifest_entry:
            raise ValueError(f"{src_zip} is missing Nordic manifest.json")
        manifest_data = json.loads(zin.read(manifest_entry).decode("utf-8"))
        app = (manifest_data.get("manifest") or {}).get("application") or {}
        bin_file = app.get("bin_file")
        dat_file = app.get("dat_file")
        basenames = {n.rsplit("/", 1)[-1] for n in names}
        if not bin_file or not dat_file or bin_file not in basenames or dat_file not in basenames:
            raise ValueError(f"{src_zip} manifest.json missing valid bin_file/dat_file entries")

        meta = {
            "board": board,
            "version": version,
            "upstream_meshtastic": upstream_version,
            "upstream_commit": upstream_commit,
        }

        with zipfile.ZipFile(dst_zip, "w", compression=zipfile.ZIP_DEFLATED) as zout:
            for item in zin.infolist():
                if item.filename.lower() == "bliphop_meta.json":
                    continue
                zout.writestr(item, zin.read(item.filename))
            zout.writestr("bliphop_meta.json", json.dumps(meta, indent=2) + "\n")


def main() -> int:
    parser = argparse.ArgumentParser(description="Package BlipHop firmware release artifacts.")
    parser.add_argument("--meshtastic-dir", type=pathlib.Path, required=True)
    parser.add_argument("--stage-dir", type=pathlib.Path, default=None, help="Optional pre-staged per-board directory (takes precedence over .pio/build)")
    parser.add_argument("--out-dir", type=pathlib.Path, required=True)
    parser.add_argument("--version", required=True, help="Release version, e.g. 2.7.26-bliphop.1 (leading v stripped)")
    parser.add_argument("--boards", nargs="+", default=DEFAULT_BOARDS)
    parser.add_argument("--notes", default="", help="Optional short release notes string for manifest.json")
    args = parser.parse_args()

    repo_root = pathlib.Path(__file__).resolve().parent.parent
    meshtastic_dir = args.meshtastic_dir.resolve()
    stage_dir = args.stage_dir.resolve() if args.stage_dir else None
    out_dir = args.out_dir.resolve()
    version = args.version.strip().lstrip("v")
    upstream_version = version.split("-", 1)[0]

    commit_file = repo_root / "UPSTREAM_MESHTASTIC_COMMIT"
    upstream_commit = commit_file.read_text(encoding="utf-8").strip() if commit_file.is_file() else ""

    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    manifest_boards: dict[str, dict[str, object]] = {}
    checksum_entries: list[tuple[str, str]] = []

    for board in args.boards:
        staged_board_dir = (stage_dir / board) if stage_dir else None
        if staged_board_dir and staged_board_dir.is_dir():
            build_dir = staged_board_dir
        else:
            build_dir = meshtastic_dir / ".pio" / "build" / board
        if not build_dir.is_dir():
            print(f"ERROR: Build output directory missing for {board}: {build_dir}", file=sys.stderr)
            return 1

        src_zip = pick_newest(build_dir, f"firmware-{board}-*.zip") or pick_newest(build_dir, "firmware-*.zip")
        if src_zip is None:
            print(f"ERROR: No Nordic DFU .zip found in {build_dir}", file=sys.stderr)
            return 1

        ota_name = f"bliphop-{board}-{version}-ota.zip"
        ota_dst = out_dir / ota_name
        verify_and_repack_dfu_zip(
            src_zip=src_zip,
            dst_zip=ota_dst,
            board=board,
            version=version,
            upstream_version=upstream_version,
            upstream_commit=upstream_commit,
        )
        ota_sha = sha256_file(ota_dst)
        ota_size = ota_dst.stat().st_size
        checksum_entries.append((ota_sha, ota_name))

        entry: dict[str, object] = {
            "asset": ota_name,
            "sha256": ota_sha,
            "size": ota_size,
        }

        src_uf2 = pick_newest(build_dir, f"firmware-{board}-*.uf2") or pick_newest(build_dir, "firmware-*.uf2")
        if src_uf2 is not None:
            uf2_name = f"bliphop-{board}-{version}.uf2"
            uf2_dst = out_dir / uf2_name
            shutil.copy2(src_uf2, uf2_dst)
            uf2_sha = sha256_file(uf2_dst)
            checksum_entries.append((uf2_sha, uf2_name))
            entry["uf2_asset"] = uf2_name
            entry["uf2_sha256"] = uf2_sha
            entry["uf2_size"] = uf2_dst.stat().st_size

        manifest_boards[board] = entry
        print(f"Packaged {board}: {ota_name} ({ota_size:,} B, sha256={ota_sha[:12]}...)")

    checksum_entries.sort(key=lambda pair: pair[1])
    sha_lines = [f"{digest}  {name}" for digest, name in checksum_entries]
    (out_dir / "SHA256SUMS.txt").write_text("\n".join(sha_lines) + "\n", encoding="utf-8", newline="\n")

    manifest = {
        "version": version,
        "upstream_meshtastic": upstream_version,
        "upstream_commit": upstream_commit,
        "notes": args.notes,
        "boards": manifest_boards,
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")

    print(f"Release package ready in {out_dir} ({len(manifest_boards)} boards).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
