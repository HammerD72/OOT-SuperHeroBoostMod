# Longshot nightly-1022 and later (code mods)

Longshot nightly-1022 builds a profile mod's code into the game: a mod with a `mod.toml` that asks for the `exefs`
permission may ship IPS patches and code modules (`exefs/subsdk0`..`subsdk9`). The old route (patching
`.longshot_exefs/main` and running `nx2/make_game.py --update`) no longer exists, and mods in the emulator layout
(no `mod.toml`) are left out.

## Install

1. Unzip the release and add the folder to your launcher profile:
   ```
   <launcher data>\versions\<version>\Longshot.exe mod add "<unzipped>\Super Hero Boost"
   ```
   (or copy it to `<launcher data>\profiles\<profile>\mods\` yourself).
2. Press Play. Longshot asks you to trust the mod's code (the `exefs` permission); accept, and the game is built
   again with it (about a minute).
3. `Longshot.exe mod build-state` should list `super-hero-boost` as built; the game folder's `exefs_patches.txt`
   shows the IPS as `code` and `exefs_modules.txt` the module as `built`.

## What is different from the emulator build

- **Module base `main+0x6000000`.** On 1022 the game's `sdk` sits at `main+0x4F80000` (the old SHB base) and a
  mod's module is placed after the game's modules (image end 0x86020000). Build it with `--link-base 0x6000000`.
  Re-check the image end (`work\longshot-builder\work\<build>\image\image.json`) after a Longshot update.
- **One hook site left stock: `main+0x33C9AB4`** (equip slot 3 / quick select's "item to the box on release"). It is
  Longshot's own `items.shortcutConfirm` hook site, and the builder refuses a mod's whole patch file when one record
  overwrites code its hook sites use. Built with `--skip-site 0x33C9AB4`.
- The module carries the factory configuration (stamina and songbook on). The settings app does not know Longshot's
  profile layout yet; romfs options (button textures, enemy options) are not in this package.

## Building it

```
set SHB_LLVM=<an llvm-mingw bin with clang, ld.lld, llvm-objcopy, llvm-nm, llvm-size>
set SHB_STOCK_MAIN=<the game's main: Longshot unpacks it to work\longshot-builder\work\<build>\exefs\main>
pip install lz4 zbic
python tools/build_core.py --features controls,manual_shield,stamina,songbook,button_mapping,quick_select,ingame_menu ^
    --slots --link-base 0x6000000 --skip-site 0x33C9AB4
```

The output is `build/native/exefs/subsdk9` and `build/native/exefs/E0F3CCFAF50065AE4EA01EB5AEB13B1A45DA3348.ips`; put
both in the mod's `exefs/` next to a `mod.toml`:

```toml
id = "hammerd72/super-hero-boost"
name = "Super Hero Boost"
version = "0.12.1"
permissions = ["exefs"]
```

Ship it as a folder (a zip of the folder), not an `.lsmod`: Longshot's packages may not carry NSO modules
(`mod check` reports it), while a folder mod in `mods\` may.
