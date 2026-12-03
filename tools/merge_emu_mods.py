"""Merge the romfs files that Super Hero Boost and other enabled mods both replace (Eden / Fritchii).

On Eden-based emulators the mod whose folder name sorts FIRST wins a file both mods ship, so one of them silently
loses it. Install SHB as "00-Super-Hero-Boost" (its resource size table must win, see docs) and run this after every
(re)install, naming the other enabled mods:

    py tools/merge_emu_mods.py "<emu>/load/0400486024DEC000" --mods "Disable snap-to-target" "young-link-rides-epona"

What it writes into the SHB folder (which wins, so the merged copy is the one the game loads):
  * Banc placement files SHB doubles (enemy_double) that another mod also replaces: the other mod's file with SHB's
    enemy doubling applied to it, so both changes are kept.
  * Actor packs (Pack/*.pack.zs) shipped by two or more of the mods: the original pack plus every entry each mod
    changed (stops if two mods change the same entry differently).
  * The resource size table entries for those files, plus any entry another mod raised in its own table.
  * --frame-shift N (the Edge-to-Edge Ultrawide HUD shift, 660 at 3440x1440): the area-name frame textures with
    their straight line pre-squashed, so the module's runtime stretch of the frame (core/hud.c, location_frame)
    keeps the corner and centre ornaments in shape. Always made from the original textures (safe to re-run).

Needs SHB_ROMFS (the game's original romfs, for the original packs and the zstd dictionaries) and SHB_DEVTOOL.
"""
import argparse
import random
import sys
import zlib
from pathlib import Path

import zstandard

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "app"))
import make_enemy_opts as E  # noqa: E402  (also puts the devtool on sys.path)
import layouts as L  # noqa: E402
import sarc as devsarc  # noqa: E402  (devtool sarc.py: reader/writer)

TABLE = L.REL["table"]
ATLAS = L.REL["atlas"]
FRAME_TEX = ("LocationDeco_00", "LocationDeco_01", "LocationDecoSh_00", "LocationDecoSh_01")
ORN_L, ORN_R = 232, 1180   # columns: the corner ornament ends / the centre ornament starts (straight line between)


def squash_row(r: list, k: float) -> list:
    """Row of a frame quarter (outer edge left, centre right) for a pane stretched by k: ornaments kept, line
    stretched, then the whole row squashed back to its width (box filter)."""
    w = len(r)
    tw = int(round(w * k))
    mid_src, mid_dst = ORN_R - ORN_L, tw - ORN_L - (w - ORN_R)
    t = r[:ORN_L]
    for x in range(mid_dst):
        f = ORN_L + (x + 0.5) * mid_src / mid_dst - 0.5
        i = int(f)
        a = f - i
        t.append(r[i] * (1 - a) + r[min(i + 1, w - 1)] * a)
    t += r[ORN_R:]
    out, step = [], tw / w
    for i in range(w):
        lo, hi = i * step, (i + 1) * step
        acc, j = 0.0, int(lo)
        while j < hi and j < tw:
            acc += t[j] * (min(hi, j + 1) - max(lo, j))
            j += 1
        out.append(min(255, int(acc / step + 0.5)))
    return out


def frame_textures(shb: Path, romfs: Path, shift: float) -> None:
    import bntx_lib as BL
    from bntx_probe import load
    dst = shb / "romfs" / ATLAS
    if not dst.is_file():
        raise SystemExit(f"{dst} is missing (SHB installs it with the button layout); nothing to edit")
    k = (1920.0 + shift) / 1920.0
    van = load(str(romfs / ATLAS))
    b = bytearray(load(str(dst)))
    for n in FRAME_TEX:
        rows, _ = BL.read_gray(van, n)
        BL.write_gray(b, n, [squash_row(list(r), k) for r in rows])
    dst.write_bytes(zstandard.ZstdCompressor(level=6, threads=-1).compress(bytes(b)))
    print(f"  {ATLAS}: area-name frame squashed for a x{k:.4f} stretch")


def dec(raw: bytes, dicts: dict) -> bytes:
    try:
        return zstandard.ZstdDecompressor().decompressobj().decompress(raw)
    except zstandard.ZstdError:
        pass
    for d in dicts.values():
        try:
            return zstandard.ZstdDecompressor(dict_data=zstandard.ZstdCompressionDict(d)).decompress(
                raw, max_output_size=400_000_000)
        except zstandard.ZstdError:
            continue
    raise ValueError("no zstd dictionary fits")


def sarc_align(data: bytes) -> int:
    """Smallest alignment of the file starts in an existing SARC (keep what the game shipped)."""
    doff = int.from_bytes(data[0xC:0x10], "little")
    n = int.from_bytes(data[0x1A:0x1C], "little")
    al = 0x1000
    for i in range(n):
        s = int.from_bytes(data[0x20 + 16 * i + 8:0x20 + 16 * i + 12], "little") + doff
        while al > 4 and s % al:
            al //= 2
    return al


def merge_pack(rel: str, owners: list[Path], romfs: Path, dicts: dict) -> bytes:
    van_raw = dec((romfs / rel).read_bytes(), dicts)
    van = dict(devsarc.sarc_read(van_raw))
    merged, by = dict(van), {}
    for m in owners:
        files = dict(devsarc.sarc_read(dec((m / "romfs" / rel).read_bytes(), dicts)))
        for k, v in files.items():
            if van.get(k) == v:
                continue
            if k in by and merged[k] != v:
                raise SystemExit(f"{rel}: {k} is changed by both {by[k]} and {m.name}; merge it by hand")
            merged[k], by[k] = v, m.name
        for k in van:
            if k not in files:
                merged.pop(k, None)
    for k, who in sorted(by.items()):
        print(f"    {k}  <- {who}")
    return devsarc.sarc_write(sorted(merged.items()), align=sarc_align(van_raw))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("mods_dir", type=Path)
    ap.add_argument("--shb", default="00-Super-Hero-Boost")
    ap.add_argument("--mods", nargs="+", required=True, help="the other ENABLED mods (folder names)")
    ap.add_argument("--frame-shift", type=float, default=0.0,
                    help="Edge-to-Edge Ultrawide HUD shift in layout units (660 at 3440x1440); 0 = leave the frame")
    a = ap.parse_args()
    shb = a.mods_dir / a.shb
    others = [a.mods_dir / m for m in a.mods]
    for d in [shb, *others]:
        if not (d / "romfs").is_dir() and d != shb:
            print(f"  ({d.name}: no romfs, nothing to merge)")
    romfs = E.ROMFS
    dicts = E.load_dicts()
    E.DICTS = dicts
    sizes: dict[str, int] = {}

    # 1. Banc files: the other mod's placement + our enemy doubling
    rng = random.Random(0x5A17B005)
    for f in sorted((shb / "romfs" / "Banc").rglob("*.bcett.byml.zs")):
        rel = f.relative_to(shb / "romfs").as_posix()
        hits = [m for m in others if (m / "romfs" / rel).is_file()]
        if not hits:
            continue
        if len(hits) > 1:
            raise SystemExit(f"{rel}: replaced by {', '.join(m.name for m in hits)} too; merge it by hand")
        E.ROMFS = hits[0] / "romfs"
        changes: list = []
        out = E.duplicate_banc(hits[0] / "romfs" / rel, rng, changes)
        E.ROMFS = romfs
        if out is None:
            raise SystemExit(f"{rel}: could not apply the enemy doubling to {hits[0].name}'s file")
        f.write_bytes(out)
        sizes[rel.removesuffix(".zs")] = changes[0][1]
        print(f"  {rel}: {hits[0].name}'s placement + doubled enemies")

    # 2. Actor packs shipped by two or more of the mods (SHB included)
    owners: dict[str, list[Path]] = {}
    for d in [shb, *others]:
        r = d / "romfs"
        if r.is_dir():
            for p in r.rglob("*.pack.zs"):
                owners.setdefault(p.relative_to(r).as_posix(), []).append(d)
    for rel, ds in sorted(owners.items()):
        if len(ds) < 2:
            continue
        print(f"  {rel}: merging {', '.join(d.name for d in ds)}")
        data = merge_pack(rel, ds, romfs, dicts)
        out = shb / "romfs" / rel
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(zstandard.ZstdCompressor(
            level=19, dict_data=zstandard.ZstdCompressionDict(dicts["pack.zsdic"])).compress(data))
        sizes[rel.removesuffix(".zs")] = len(data)

    # 3. size table: room for every merged file (same margin the enemy options use)
    tp = shb / "romfs" / TABLE
    ver, sbs, crc, names = L._restbl(L._decompress(tp.read_bytes()))
    for name, size in sizes.items():
        need = (size + 0x2000 + 7) & ~7
        if name in names:
            names[name] = max(names[name], need)
        else:
            k = zlib.crc32(name.encode()) & 0xFFFFFFFF
            crc[k] = max(crc.get(k, 0), need)
    # entries the other mods raised in their own size tables (theirs lose to ours, so carry them over)
    _, _, vcrc, vnames = L._restbl(L._decompress((romfs / TABLE).read_bytes()))
    carried = 0
    for m in others:
        mt = m / "romfs" / TABLE
        if not mt.is_file():
            continue
        _, _, mcrc, mnames = L._restbl(L._decompress(mt.read_bytes()))
        for ours, van, theirs in ((crc, vcrc, mcrc), (names, vnames, mnames)):
            for k, v in theirs.items():
                if van.get(k) != v and ours.get(k, 0) < v:
                    ours[k] = v
                    carried += 1
    tp.write_bytes(zstandard.ZstdCompressor(level=19).compress(L._dump_restbl(ver, sbs, crc, names)))
    print(f"  size table: {len(sizes)} entries checked, {carried} raised from the other mods' tables")
    if a.frame_shift > 0:
        frame_textures(shb, romfs, a.frame_shift)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
