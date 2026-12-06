//! The install itself: patch the prebuilt module, copy the button art and the optional romfs files into the
//! emulator's mod folder.
//!
//! No compiler involved. The folder is named `zz-Super-Hero-Boost` on purpose: the loaders let the last mod win
//! each file, and ours must win while a costume pack still keeps its own files.

use crate::config::patch_config;
use crate::error::{Error, Result, read, write};
use crate::find::{self, MARKER, MOD_NAME, TITLE_ID};
use crate::settings::Settings;
use std::fs;
use std::path::{Path, PathBuf};

/// Build id the IPS patch of the supported update applies to.
pub const BUILD_ID: &str = "E0F3CCFAF50065AE4EA01EB5AEB13B1A45DA3348";

#[derive(Debug, Clone)]
pub struct InstallRequest {
    /// the emulator folder (or its `user` / title folder)
    pub emu: PathBuf,
    pub settings: Settings,
    pub name: String,
    /// `app/payload` of the repository, or the payload next to the program
    pub payload: PathBuf,
}

impl InstallRequest {
    pub fn new(emu: impl Into<PathBuf>, settings: Settings, payload: impl Into<PathBuf>) -> Self {
        InstallRequest {
            emu: emu.into(),
            settings,
            name: MOD_NAME.to_string(),
            payload: payload.into(),
        }
    }
}

#[derive(Debug, Clone)]
pub struct InstallResult {
    pub target: PathBuf,
    pub variant: String,
    /// Things the user should know, already phrased (conflicts, optional files that were not built...).
    pub notes: Vec<String>,
}

pub fn install(req: &InstallRequest) -> Result<InstallResult> {
    let s = &req.settings;
    let mods = find::find_mods_dir(&req.emu).ok_or_else(|| Error::NoModsDir(req.emu.clone()))?;
    let pay = req.payload.join("standalone");
    if !pay.join("subsdk9").is_file() {
        return Err(Error::PayloadMissing(pay.join("subsdk9")));
    }

    fs::create_dir_all(&mods).map_err(|e| Error::io(&mods, e))?;
    // Older versions used other folder names (00-Super-Hero-Boost...): ours go away, other mods stay.
    for old in find::our_mod_folders(&mods) {
        if old.file_name().and_then(|n| n.to_str()) != Some(req.name.as_str()) {
            fs::remove_dir_all(&old).map_err(|e| Error::io(&old, e))?;
        }
    }

    let target = mods.join(&req.name);
    if target.exists() {
        if !target.join(MARKER).exists() {
            return Err(Error::NotOurs(target));
        }
        fs::remove_dir_all(&target).map_err(|e| Error::io(&target, e))?;
    }
    fs::create_dir_all(&target).map_err(|e| Error::io(&target, e))?;
    write(&target.join(MARKER), marker_json(req).as_bytes())?;
    let mut notes = write_mod(&target, s, &req.payload, &req.emu)?;
    if s.bm_layout == crate::settings::BmLayout::Gamecube
        && let Some(note) = crate::gamecube::disable_legacy_atlas(&mods)?
    {
        notes.push(note);
    }
    // Conflicts: other mods that patch the executable too.
    let skip = [req.name.as_str()];
    let conflicts = find::other_exefs_mods(&mods, &skip);
    if !conflicts.is_empty() {
        notes.push(format!(
            "other mods patch the executable too: {}",
            conflicts.join(", ")
        ));
    }
    Ok(InstallResult {
        target,
        variant: "standalone".to_string(),
        notes,
    })
}

fn write_mod(
    target: &Path,
    settings: &Settings,
    payload: &Path,
    game_root: &Path,
) -> Result<Vec<String>> {
    let pay = payload.join("standalone");
    let module = patch_config(&read(&pay.join("subsdk9"))?, settings)?;
    let patch = read(&pay.join("ours.ips"))?;
    let exefs = target.join("exefs");
    fs::create_dir_all(&exefs).map_err(|e| Error::io(&exefs, e))?;
    write(&exefs.join("subsdk9"), &module)?;
    write(&exefs.join(format!("{BUILD_ID}.ips")), &patch)?;
    crate::romfs::populate(
        &target.join("romfs"),
        settings,
        payload,
        game_root,
        crate::romfs::Variant::Emulator,
    )
}

/// Export the current settings as a Longshot 4 launcher import, with code and data in one archive.
pub fn export_longshot(
    output: &Path,
    settings: &Settings,
    payload: &Path,
    game_root: &Path,
) -> Result<Vec<String>> {
    let staging = tempfile::tempdir().map_err(|e| Error::io(std::env::temp_dir(), e))?;
    let notes = write_mod(staging.path(), settings, payload, game_root)?;
    let parent = output
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    let mut file = tempfile::NamedTempFile::new_in(parent).map_err(|e| Error::io(parent, e))?;
    let mut zip = zip::ZipWriter::new(file.as_file_mut());
    write_zip_tree(&mut zip, staging.path(), staging.path())?;
    zip.finish()
        .map_err(|e| Error::codec(format!("mod ZIP: {e}")))?;
    file.as_file()
        .sync_all()
        .map_err(|e| Error::io(output, e))?;
    file.persist(output)
        .map_err(|e| Error::io(output, e.error))?;
    Ok(notes)
}

fn write_zip_tree(zip: &mut zip::ZipWriter<&mut fs::File>, root: &Path, dir: &Path) -> Result<()> {
    for entry in fs::read_dir(dir).map_err(|e| Error::io(dir, e))? {
        let path = entry.map_err(|e| Error::io(dir, e))?.path();
        if path.is_dir() {
            write_zip_tree(zip, root, &path)?;
        } else {
            let name = path.strip_prefix(root).expect("staged mod file");
            let name = name.to_string_lossy().replace('\\', "/");
            zip.start_file(name, zip::write::SimpleFileOptions::default())
                .map_err(|e| Error::codec(format!("mod ZIP: {e}")))?;
            let mut input = fs::File::open(&path).map_err(|e| Error::io(&path, e))?;
            std::io::copy(&mut input, zip).map_err(|e| Error::io(&path, e))?;
        }
    }
    Ok(())
}

/// The marker file: what we installed and with which settings, so the app can tell its own folders apart.
fn marker_json(req: &InstallRequest) -> String {
    let mut value = serde_json::to_value(&req.settings).unwrap_or_default();
    if let Some(obj) = value.as_object_mut() {
        obj.insert(
            "variant".to_string(),
            serde_json::Value::String("standalone".to_string()),
        );
        obj.insert(
            "name".to_string(),
            serde_json::Value::String(req.name.clone()),
        );
        obj.insert(
            "payload".to_string(),
            serde_json::Value::String("standalone".to_string()),
        );
    }
    serde_json::to_string_pretty(&value).unwrap_or_else(|_| "{}".to_string())
}

/// Remove every folder this app installed.
pub fn uninstall(emu: &Path) -> Result<bool> {
    let mods = find::find_mods_dir(emu).ok_or_else(|| Error::NoModsDir(emu.to_path_buf()))?;
    let mut gone = false;
    for folder in find::our_mod_folders(&mods) {
        fs::remove_dir_all(&folder).map_err(|e| Error::io(&folder, e))?;
        gone = true;
    }
    Ok(gone)
}

/// Copy a directory tree over another one (files are replaced, extra files are kept).
pub fn copy_tree(src: &Path, dst: &Path) -> Result<()> {
    fs::create_dir_all(dst).map_err(|e| Error::io(dst, e))?;
    let entries = fs::read_dir(src).map_err(|e| Error::io(src, e))?;
    for entry in entries {
        let entry = entry.map_err(|e| Error::io(src, e))?;
        let path = entry.path();
        let to = dst.join(entry.file_name());
        if path.is_dir() {
            copy_tree(&path, &to)?;
        } else {
            fs::copy(&path, &to).map_err(|e| Error::io(&to, e))?;
        }
    }
    Ok(())
}

/// What a reader of the emulator folder needs to know before installing into it.
#[derive(Debug, Clone)]
pub struct EmulatorInfo {
    pub mods: Option<PathBuf>,
    pub exe: Option<PathBuf>,
    pub installed: Option<PathBuf>,
}

pub fn inspect(emu: &Path) -> EmulatorInfo {
    let mods = find::find_mods_dir(emu);
    let installed = mods.as_ref().and_then(|m| {
        find::our_mod_folders(m)
            .into_iter()
            .find(|p| p.file_name().and_then(|n| n.to_str()) == Some(MOD_NAME))
    });
    EmulatorInfo {
        mods,
        exe: find::emulator_exe(emu),
        installed,
    }
}

/// The title id of the game, for messages.
pub fn title_id() -> &'static str {
    TITLE_ID
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_dir(tag: &str) -> PathBuf {
        let p = std::env::temp_dir().join(format!("shb-rs-install-{}-{}", std::process::id(), tag));
        let _ = fs::remove_dir_all(&p);
        fs::create_dir_all(&p).unwrap();
        p
    }

    /// A payload with a fake module (a real config block) and one file per optional folder.
    fn payload(root: &Path, block_size: usize) {
        let standalone = root.join("standalone");
        fs::create_dir_all(&standalone).unwrap();
        let mut module = vec![0x11u8; 0x800];
        module[0x400..0x408].copy_from_slice(crate::config::MAGIC);
        module[0x408..0x40C].copy_from_slice(&1u32.to_le_bytes());
        module[0x40C..0x410].copy_from_slice(&(block_size as u32).to_le_bytes());
        fs::write(standalone.join("subsdk9"), &module).unwrap();
        fs::write(standalone.join("ours.ips"), b"IPS32EEOF").unwrap();
        for (dir, rel) in [
            ("button_romfs/switch", "Layouts/a.bntx"),
            ("button_romfs/common", "Fonts/f.bfarc"),
            ("romfs_opts/no_heart_drop", "GameData/x.bin"),
        ] {
            let p = root.join(dir).join(rel);
            fs::create_dir_all(p.parent().unwrap()).unwrap();
            fs::write(p, b"x").unwrap();
        }
    }

    #[test]
    fn install_writes_the_mod_folder() {
        let root = temp_dir("ok");
        let emu = root.join("emu");
        fs::create_dir_all(emu.join("user")).unwrap();
        let pay = root.join("payload");
        payload(&pay, 0x61);

        let settings = Settings {
            no_heart_drop: true,
            hud_ctrl_scale: 110,
            ..Settings::default()
        };
        let req = InstallRequest::new(&emu, settings.clone(), &pay);
        let res = install(&req).unwrap();

        let mods = emu.join(format!("user/load/{TITLE_ID}"));
        assert_eq!(res.target, mods.join(MOD_NAME));
        assert_eq!(res.variant, "standalone");
        assert!(res.target.join(MARKER).is_file());
        assert!(res.target.join("exefs/subsdk9").is_file());
        assert!(res.target.join(format!("exefs/{BUILD_ID}.ips")).is_file());
        assert!(
            res.target.join("romfs/Layouts/a.bntx").is_file(),
            "button art"
        );
        assert!(
            res.target.join("romfs/Fonts/f.bfarc").is_file(),
            "shared UI budget"
        );
        assert!(
            res.target.join("romfs/GameData/x.bin").is_file(),
            "no heart drops"
        );

        // The installed module carries the settings.
        let module = fs::read(res.target.join("exefs/subsdk9")).unwrap();
        let cfg = crate::config::read_config(&module).unwrap();
        assert_eq!(cfg.enemy_hp, settings.enemy_hp);
        let block = module
            .windows(8)
            .position(|w| w == crate::config::MAGIC)
            .unwrap();
        assert_eq!(module[block + crate::config::off::HUD_CTRL_SCALE], 110);
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn longshot_export_replaces_settings_and_overlays() {
        let root = tempfile::tempdir().unwrap();
        let pay = root.path().join("payload");
        payload(&pay, 0x61);
        let output = root.path().join("zz-Super-Hero-Boost.zip");
        let game = root.path().join("untouched-game");
        let mut settings = Settings {
            no_heart_drop: true,
            hud_ctrl_scale: 110,
            ..Settings::default()
        };
        for (scale, drops) in [(110, true), (90, false)] {
            settings.hud_ctrl_scale = scale;
            settings.no_heart_drop = drops;
            export_longshot(&output, &settings, &pay, &game).unwrap();
            let mut zip = zip::ZipArchive::new(fs::File::open(&output).unwrap()).unwrap();
            assert_eq!(zip.by_name("romfs/GameData/x.bin").is_ok(), drops);
            assert!(zip.by_name(&format!("exefs/{BUILD_ID}.ips")).is_ok());
            let mut module = Vec::new();
            std::io::Read::read_to_end(&mut zip.by_name("exefs/subsdk9").unwrap(), &mut module)
                .unwrap();
            let block = module
                .windows(8)
                .position(|b| b == crate::config::MAGIC)
                .unwrap();
            assert_eq!(module[block + crate::config::off::HUD_CTRL_SCALE], scale);
        }
        let previous = fs::read(&output).unwrap();
        fs::remove_file(pay.join("standalone/ours.ips")).unwrap();
        assert!(export_longshot(&output, &settings, &pay, &game).is_err());
        assert_eq!(fs::read(output).unwrap(), previous);
        assert!(!game.exists());
    }

    #[test]
    fn a_second_install_replaces_ours_and_uninstall_removes_it() {
        let root = temp_dir("twice");
        let emu = root.join("emu");
        fs::create_dir_all(emu.join("user")).unwrap();
        let pay = root.join("payload");
        payload(&pay, 0x61);
        let req = InstallRequest::new(&emu, Settings::default(), &pay);
        install(&req).unwrap();
        install(&req).unwrap();
        assert!(uninstall(&emu).unwrap());
        assert!(!uninstall(&emu).unwrap(), "nothing left to remove");
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn a_foreign_folder_with_our_name_is_not_deleted() {
        let root = temp_dir("foreign");
        let emu = root.join("emu");
        let mods = emu.join(format!("user/load/{TITLE_ID}"));
        fs::create_dir_all(mods.join(MOD_NAME)).unwrap();
        let pay = root.join("payload");
        payload(&pay, 0x61);
        let err = install(&InstallRequest::new(&emu, Settings::default(), &pay)).unwrap_err();
        assert!(matches!(err, Error::NotOurs(_)));
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn a_missing_payload_is_reported() {
        let root = temp_dir("nopayload");
        let emu = root.join("emu");
        fs::create_dir_all(emu.join("user")).unwrap();
        let err = install(&InstallRequest::new(
            &emu,
            Settings::default(),
            root.join("payload"),
        ))
        .unwrap_err();
        assert!(matches!(err, Error::PayloadMissing(_)));
        let _ = fs::remove_dir_all(root);
    }

    #[test]
    fn an_old_module_only_gets_the_fields_it_has() {
        let root = temp_dir("old");
        let emu = root.join("emu");
        fs::create_dir_all(emu.join("user")).unwrap();
        let pay = root.join("payload");
        payload(&pay, 0x48);
        let res = install(&InstallRequest::new(&emu, Settings::default(), &pay)).unwrap();
        assert!(res.target.join("exefs/subsdk9").is_file());
        let _ = fs::remove_dir_all(root);
    }
}
