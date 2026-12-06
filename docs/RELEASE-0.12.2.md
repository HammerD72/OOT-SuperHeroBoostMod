# SHB-OcarinaTweaks 0.12.2 (Super Hero Boost)

The Windows configurator adds **Export Longshot 4 mod ZIP** on the **Install** page. The archive includes the
configuration patched into the mod module, its ExeFS patch, and the selected RomFS assets.

1. Adjust your settings in SHB-OcarinaTweaks and export the ZIP.
2. In Longshot Launcher, open **Mods → Add mods → Add a file** and select the ZIP.
3. Replace the previous Super Hero Boost entry when updating settings. Review any code permission prompt, then
   launch the game to apply your changes.

For the Switch GameCube controller diagram, use the original extracted RomFS from the supported game update.
The configurator can use a game folder that contains it or an extracted RomFS specified by `SHB_ROMFS`.

The 0.12.2 change is in the Rust configurator. It uses the same game modules as 0.12.1.
