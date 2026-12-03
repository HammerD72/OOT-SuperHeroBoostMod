# Stamina-only HUD (fork option)

A HUD option on top of upstream 0.8.0: **Stamina-only HUD** hides every HUD element the mod adds, except the
stamina ring / bar.

| Hidden | Kept |
|---|---|
| Clock, rupee and collectible plates (all three layouts) | Stamina ring or segmented bar |
| Item buttons B / L / R / ZR / X / Y / A / sword on the HUD | The game's own HUD: hearts, magic meter, minimap, D-pad guide |
| The Jump / Attack / Roll labels | The game's own ZR item box (it comes back while our buttons are hidden) |
| The area heart-piece count on the Minus map | Every feature: the item buttons still fire, and you still assign them from the pause menu's Items tab |

The pause menu's assignment cluster on the Items tab stays, because that's where you assign the buttons.

- App: **HUD** section > *Stamina-only HUD*. CLI: `--hud-stamina-only`.
- Config block: byte 79 `hud_stamina_only` (it was trailing padding, so the block stays 0x50 bytes and older
  apps write 0).
- The code is in `core/hud.c` (`HUD_MIN`, `MAP_HEARTS`).

## Building it for ReLink

The module is compiled code, so this fork needs a module build once. After that, turning the option on or off is
a plain config write and needs no rebuild.

1. Requirements: Python 3.10+ (`pip install zstandard pyinstaller`) and LLVM with `clang`, `ld.lld`,
   `llvm-objcopy`, `llvm-size` and `llvm-nm`. You also need the game's **original** `main` (update v131072,
   from your dump's exefs). The build reads it only to verify the hook sites.
2. Point the tools at them:

   ```powershell
   $env:SHB_LLVM = "C:\path\to\llvm\bin"
   $env:SHB_STOCK_MAIN = "C:\path\to\dump\exefs\main"
   ```

3. Generate the collectible table from your romfs (ReLink unpacks it to `<game>\romfs`). Without it the
   collectible counter stays empty. It needs `byml.py` / `gamedata.py` from
   [oot-remake-devtool](https://github.com/platinumagpie/oot-remake-devtool):

   ```powershell
   $env:SHB_ROMFS = "C:\path\to\ReLink\romfs"
   $env:SHB_DEVTOOL = "C:\path\to\oot-remake-devtool"
   py tools\make_collectibles.py
   ```

4. Build the module. This downloads the published payload (textures, romfs options) once and then replaces only
   the modules:

   ```powershell
   py tools\build_module_only.py
   ```

   The result won't be byte-identical to the published module unless your LLVM is the author's exact version.
   The ReLink-critical checks (no tail calls, no outliner, no jump tables) run on every build.

5. Run the app from source (`py app\main.py`), or build the exe with `py tools\build_app.py`. Select your
   ReLink game, turn on **Stamina-only HUD** and **Install** with the rebuild, just as you would for a new
   upstream version.
