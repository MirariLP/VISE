use crate::http_client;
use crate::models::{ManagerReleaseInfo, ViseError, ViseResult, APP_VERSION};
use crate::updater::{
    compare_versions, download_checksums_for_asset, fetch_release_json, is_zip_symlink,
    parse_semver, safe_asset_filename, validate_archive_entry_name, validate_release_url,
    MAX_ARCHIVE_ENTRIES, MAX_UNCOMPRESSED_BYTES, SHA256SUMS_NAME,
};
use once_cell::sync::Lazy;
use regex::Regex;
use std::cmp::Ordering;
use std::collections::HashSet;
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use zip::ZipArchive;

pub const MANAGER_EXE_NAME: &str = "VISE-Manager.exe";
pub const MAX_MANAGER_BYTES: u64 = 128 * 1024 * 1024;

static MANAGER_ASSET_RE: Lazy<Regex> = Lazy::new(|| {
    Regex::new(r"^VISE-Manager-(\d+(?:\.\d+){1,3}(?:-[0-9A-Za-z.]+)?)-windows-x64\.zip$")
        .expect("valid MANAGER_ASSET_RE")
});

/// Parse a GitHub or VISE Hub release JSON payload for a `VISE-Manager-*.zip` asset.
/// Returns `Ok(None)` when the release does not publish a Manager asset (e.g. older tags).
pub fn parse_manager_release_json(
    data: &serde_json::Value,
) -> ViseResult<Option<ManagerReleaseInfo>> {
    parse_manager_release_json_with_mirror(data, None)
}

fn parse_manager_release_json_with_mirror(
    data: &serde_json::Value,
    mirror_url: Option<&str>,
) -> ViseResult<Option<ManagerReleaseInfo>> {
    let obj = data
        .as_object()
        .ok_or_else(|| ViseError::update("Release response was not a JSON object"))?;

    let tag = obj
        .get("tag_name")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .ok_or_else(|| ViseError::update("Release is missing tag_name"))?
        .to_string();

    let version = tag
        .strip_prefix('v')
        .or_else(|| tag.strip_prefix('V'))
        .unwrap_or(&tag)
        .trim()
        .to_string();
    if version.is_empty() || parse_semver(&version).is_none() {
        return Err(ViseError::update(format!(
            "Release tag_name does not contain a valid version: {:?}",
            tag
        )));
    }

    let Some(assets) = obj.get("assets").and_then(|v| v.as_array()) else {
        return Ok(None);
    };

    let mut selected: Option<&serde_json::Map<String, serde_json::Value>> = None;
    let mut checksums: Option<&serde_json::Map<String, serde_json::Value>> = None;

    for asset in assets {
        let Some(aobj) = asset.as_object() else {
            continue;
        };
        let Some(name) = aobj.get("name").and_then(|v| v.as_str()).map(str::trim) else {
            continue;
        };
        if name.is_empty() {
            continue;
        }
        if name == SHA256SUMS_NAME {
            checksums = Some(aobj);
        } else if selected.is_none() && MANAGER_ASSET_RE.is_match(name) {
            selected = Some(aobj);
        }
    }

    let Some(selected) = selected else {
        return Ok(None);
    };

    let asset_name = selected
        .get("name")
        .and_then(|v| v.as_str())
        .unwrap_or("")
        .trim()
        .to_string();
    let asset_url = selected
        .get("browser_download_url")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .ok_or_else(|| {
            ViseError::update(format!(
                "Manager asset {:?} has no browser_download_url",
                asset_name
            ))
        })?
        .to_string();
    let asset_size = selected.get("size").and_then(|v| v.as_u64()).unwrap_or(0);

    let sha256_url = checksums
        .and_then(|c| c.get("browser_download_url"))
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(ToOwned::to_owned);

    if let Some(mirror) = mirror_url {
        validate_release_url(&asset_url, Some(mirror))?;
        if let Some(ref sums) = sha256_url {
            validate_release_url(sums, Some(mirror))?;
        }
    }

    Ok(Some(ManagerReleaseInfo {
        tag,
        version,
        html_url: obj
            .get("html_url")
            .and_then(|v| v.as_str())
            .unwrap_or("")
            .to_string(),
        published_at: obj
            .get("published_at")
            .and_then(|v| v.as_str())
            .unwrap_or("")
            .to_string(),
        asset_name,
        asset_url,
        asset_size,
        sha256_url,
    }))
}

/// Return `true` when `release` is strictly newer than `current_version`.
pub fn is_manager_update_available(current_version: &str, release: &ManagerReleaseInfo) -> bool {
    if parse_semver(current_version).is_none() || parse_semver(&release.version).is_none() {
        return false;
    }
    compare_versions(&release.version, current_version) == Ordering::Greater
}

/// Check GitHub `/releases/latest` (with `<hub_url>/api/v1/releases/latest` fallback)
/// for a newer `VISE-Manager-<ver>-windows-x64.zip` release.
/// Returns `Ok(Some(info))` ONLY when `compare_versions(&info.version, APP_VERSION) == Ordering::Greater`.
pub fn fetch_latest_manager_release(
    hub_url: Option<&str>,
) -> ViseResult<Option<ManagerReleaseInfo>> {
    let (data, mirror_used) = fetch_release_json(hub_url)?;
    let Some(info) = parse_manager_release_json_with_mirror(&data, mirror_used.as_deref())? else {
        return Ok(None);
    };
    if is_manager_update_available(APP_VERSION, &info) {
        Ok(Some(info))
    } else {
        Ok(None)
    }
}

/// Extract a verified VISE Manager ZIP safely into `stage_dir`, stripping a single
/// top-level wrapper folder when present and verifying `VISE-Manager.exe` exists inside.
pub fn extract_manager_zip(zip_path: &Path, stage_dir: &Path) -> ViseResult<()> {
    let file = File::open(zip_path)
        .map_err(|e| ViseError::update(format!("Downloaded manager archive is unreadable: {}", e)))?;
    let mut archive = ZipArchive::new(file)
        .map_err(|e| ViseError::update(format!("Downloaded manager archive is invalid: {}", e)))?;

    if archive.len() > MAX_ARCHIVE_ENTRIES {
        return Err(ViseError::update(format!(
            "Manager archive exceeds maximum allowed entry count ({}).",
            MAX_ARCHIVE_ENTRIES
        )));
    }

    struct FileEntry {
        index: usize,
        name: String,
        parts: Vec<String>,
    }

    let mut file_entries = Vec::new();
    for i in 0..archive.len() {
        let entry = archive.by_index(i).map_err(|e| {
            ViseError::update(format!("Failed to read manager archive entry {}: {}", i, e))
        })?;
        let name = entry.name().to_string();
        let parts = validate_archive_entry_name(&name)?;
        if entry.is_symlink() || is_zip_symlink(entry.unix_mode()) {
            return Err(ViseError::update(format!(
                "unsafe archive entry (symlink): {:?}",
                name
            )));
        }
        if entry.is_dir() || name.ends_with('/') {
            continue;
        }
        file_entries.push(FileEntry {
            index: i,
            name,
            parts,
        });
    }

    if file_entries.is_empty() {
        return Err(ViseError::update("Downloaded manager archive is empty."));
    }

    // Strip a single common top-level directory (e.g. `VISE-Manager/`) when all entries share it.
    let tops: HashSet<&str> = file_entries
        .iter()
        .filter_map(|e| e.parts.first().map(String::as_str))
        .collect();
    let strip_prefix: usize = if tops.len() == 1 && file_entries.iter().all(|e| e.parts.len() > 1) {
        1
    } else {
        0
    };

    if stage_dir.exists() {
        fs::remove_dir_all(stage_dir)?;
    }
    fs::create_dir_all(stage_dir)?;

    let extract_res: ViseResult<()> = (|| {
        let mut seen: HashSet<String> = HashSet::new();
        let mut has_exe = false;
        let mut total_bytes: u64 = 0;

        for fe in &file_entries {
            let logical = &fe.parts[strip_prefix..];
            if logical.is_empty() {
                return Err(ViseError::update(format!(
                    "unsafe archive entry: {:?}",
                    fe.name
                )));
            }
            let rel = logical.join("/");
            if !seen.insert(rel.to_ascii_lowercase()) {
                return Err(ViseError::update(format!(
                    "Duplicate entry in manager archive: {:?}",
                    rel
                )));
            }
            if logical.len() == 1 && logical[0].eq_ignore_ascii_case(MANAGER_EXE_NAME) {
                has_exe = true;
            }

            let mut dest = stage_dir.to_path_buf();
            for seg in logical {
                dest.push(seg);
            }
            if let Some(parent) = dest.parent() {
                fs::create_dir_all(parent)?;
            }

            let mut zip_entry = archive.by_index(fe.index).map_err(|e| {
                ViseError::update(format!(
                    "Failed to read manager archive entry {:?}: {}",
                    fe.name, e
                ))
            })?;
            let mut out = File::create(&dest)?;
            let mut buf = [0u8; 64 * 1024];
            loop {
                let n = zip_entry.read(&mut buf).map_err(|e| {
                    ViseError::update(format!(
                        "Failed to read manager archive entry {:?}: {}",
                        fe.name, e
                    ))
                })?;
                if n == 0 {
                    break;
                }
                total_bytes = total_bytes.saturating_add(n as u64);
                if total_bytes > MAX_UNCOMPRESSED_BYTES {
                    return Err(ViseError::update(format!(
                        "Manager archive exceeds {} byte uncompressed safety limit.",
                        MAX_UNCOMPRESSED_BYTES
                    )));
                }
                out.write_all(&buf[..n])?;
            }
            out.flush()?;
        }

        if !has_exe {
            return Err(ViseError::update(format!(
                "Manager archive does not contain {}.",
                MANAGER_EXE_NAME
            )));
        }
        Ok(())
    })();

    if extract_res.is_err() {
        let _ = fs::remove_dir_all(stage_dir);
    }
    extract_res
}

/// Download, SHA-256 verify against `SHA256SUMS.txt`, and extract the VISE Manager update
/// into `work_dir/self-update/stage-<version>/`. Verifies `VISE-Manager.exe` is present.
pub fn stage_manager_update(
    release: &ManagerReleaseInfo,
    work_dir: &Path,
) -> ViseResult<PathBuf> {
    let sums_url = release
        .sha256_url
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .ok_or_else(|| {
            ViseError::update(format!(
                "Release {} is missing {}; refusing unverified self-update.",
                release.tag, SHA256SUMS_NAME
            ))
        })?;

    validate_release_url(&release.asset_url, None)?;
    validate_release_url(sums_url, None)?;

    let expected_sha256 = download_checksums_for_asset(sums_url, &release.asset_name)?;

    let update_root = work_dir.join("self-update");
    fs::create_dir_all(&update_root)?;

    let fallback_name = format!("VISE-Manager-{}-windows-x64.zip", release.version);
    let zip_name = safe_asset_filename(&release.asset_name, &fallback_name);
    let zip_path = update_root.join(&zip_name);

    http_client::download_to_file_verified(
        &release.asset_url,
        &zip_path,
        Some(&expected_sha256),
        MAX_MANAGER_BYTES,
        120,
    )
    .map_err(|e| ViseError::update(format!("Manager update download/verify failed: {}", e)))?;

    let safe_ver = release
        .version
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '_') {
                c
            } else {
                '_'
            }
        })
        .collect::<String>();
    let stage_dir = update_root.join(format!("stage-{}", safe_ver));
    extract_manager_zip(&zip_path, &stage_dir)?;
    Ok(stage_dir)
}

fn validate_cmd_path(path: &Path) -> ViseResult<String> {
    let raw = path.to_string_lossy().into_owned();
    let cleaned = raw
        .strip_prefix(r"\\?\UNC\")
        .map(|r| format!(r"\\{}", r))
        .or_else(|| raw.strip_prefix(r"\\?\").map(ToOwned::to_owned))
        .unwrap_or(raw);
    if cleaned.is_empty()
        || cleaned.contains('\r')
        || cleaned.contains('\n')
        || cleaned.contains('"')
        || cleaned.contains('\0')
    {
        return Err(ViseError::update(format!(
            "Unsafe path for self-update helper script: {:?}",
            cleaned
        )));
    }
    Ok(cleaned)
}

/// Write the Windows `.cmd` helper script that waits for `pid` to exit, removes
/// any stale legacy `_internal/` folder if upgrading from an older layout, copies
/// staged files into `install_dir`, relaunches `VISE-Manager.exe`, and cleans up.
pub fn write_apply_script(
    script_path: &Path,
    pid: u32,
    staged_dir: &Path,
    install_dir: &Path,
) -> ViseResult<PathBuf> {
    let stage_str = validate_cmd_path(staged_dir)?;
    let install_str = validate_cmd_path(install_dir)?;
    let exe_str = validate_cmd_path(&install_dir.join(MANAGER_EXE_NAME))?;

    let lines = [
        "@echo off",
        "setlocal EnableExtensions",
        &format!("set \"TARGET_PID={}\"", pid),
        &format!("set \"STAGE_DIR={}\"", stage_str),
        &format!("set \"INSTALL_DIR={}\"", install_str),
        &format!("set \"APP_EXE={}\"", exe_str),
        "set /a TRIES=0",
        ":wait_exit",
        "tasklist /FI \"PID eq %TARGET_PID%\" 2>nul | find \"%TARGET_PID%\" >nul",
        "if not errorlevel 1 (",
        "    set /a TRIES+=1",
        "    if %TRIES% GEQ 60 goto apply_now",
        "    ping -n 2 127.0.0.1 >nul",
        "    goto wait_exit",
        ")",
        ":apply_now",
        "if not exist \"%STAGE_DIR%\\_internal\" if exist \"%INSTALL_DIR%\\_internal\" (",
        "    rmdir /S /Q \"%INSTALL_DIR%\\_internal\" >nul 2>&1",
        ")",
        "robocopy \"%STAGE_DIR%\" \"%INSTALL_DIR%\" /E /R:5 /W:1 /NFL /NDL /NJH /NJS /NP >nul",
        "if errorlevel 8 exit /b 1",
        "rmdir /S /Q \"%STAGE_DIR%\" >nul 2>&1",
        "start \"\" \"%APP_EXE%\"",
        "del \"%~f0\" >nul 2>&1",
        "exit /b 0",
        "",
    ];
    let script = lines.join("\r\n");

    if let Some(parent) = script_path.parent() {
        fs::create_dir_all(parent)?;
    }
    let mut f = File::create(script_path)?;
    f.write_all(script.as_bytes())?;
    f.sync_all()?;
    Ok(script_path.to_path_buf())
}

/// Write and spawn the detached Windows self-update helper `.cmd` script for `staged_dir`,
/// which swaps the running `VISE-Manager.exe` after this process exits and relaunches it.
pub fn launch_self_update_helper(staged_dir: &Path) -> ViseResult<()> {
    let staged = fs::canonicalize(staged_dir).unwrap_or_else(|_| staged_dir.to_path_buf());
    if !staged.is_dir() {
        return Err(ViseError::update(format!(
            "Staged self-update directory does not exist: {}",
            staged.display()
        )));
    }
    if !staged.join(MANAGER_EXE_NAME).is_file() {
        return Err(ViseError::update(format!(
            "Staged self-update directory is missing {}.",
            MANAGER_EXE_NAME
        )));
    }

    let current_exe = std::env::current_exe().map_err(|e| {
        ViseError::update(format!("Failed to resolve current executable path: {}", e))
    })?;
    let install_dir = current_exe.parent().ok_or_else(|| {
        ViseError::update("Failed to determine VISE Manager installation directory.")
    })?;

    let helper_dir = staged
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(std::env::temp_dir);
    let script_path = helper_dir.join("apply-update.cmd");

    write_apply_script(&script_path, std::process::id(), &staged, install_dir)?;

    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        use std::process::{Command, Stdio};

        const DETACHED_PROCESS: u32 = 0x0000_0008;
        const CREATE_NEW_PROCESS_GROUP: u32 = 0x0000_0200;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;

        let script_str = validate_cmd_path(&script_path)?;
        Command::new("cmd.exe")
            .args(["/c", &script_str])
            .current_dir(&helper_dir)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .creation_flags(DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW)
            .spawn()
            .map_err(|e| {
                ViseError::update(format!("Failed to launch self-update helper script: {}", e))
            })?;
        Ok(())
    }

    #[cfg(not(windows))]
    {
        let _ = script_path;
        Err(ViseError::update(
            "Self-update relaunch is only supported on Windows.",
        ))
    }
}

// ---------------------------------------------------------------------------
// Unit tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::updater::find_asset_checksum;
    use sha2::{Digest, Sha256};
    use std::io::Cursor;
    use tempfile::TempDir;
    use zip::write::SimpleFileOptions;
    use zip::ZipWriter;

    fn make_zip(dir: &Path, name: &str, entries: &[(&str, &[u8])]) -> PathBuf {
        let mut buf = Cursor::new(Vec::new());
        {
            let mut zw = ZipWriter::new(&mut buf);
            let opts = SimpleFileOptions::default();
            for (rel, data) in entries {
                zw.start_file(*rel, opts).unwrap();
                zw.write_all(data).unwrap();
            }
            zw.finish().unwrap();
        }
        let path = dir.join(name);
        fs::write(&path, buf.into_inner()).unwrap();
        path
    }

    #[test]
    fn parse_manager_release_and_version_check() {
        // Older release without VISE-Manager asset returns Ok(None).
        let older = serde_json::json!({
            "tag_name": "v0.9.10",
            "assets": [{
                "name": "VISE-Runner-Bundle-0.9.10-windows-x64.zip",
                "browser_download_url": "https://github.com/letilav0/VISE/releases/download/v0.9.10/bundle.zip",
                "size": 100
            }]
        });
        assert!(parse_manager_release_json(&older).unwrap().is_none());

        let v120 = serde_json::json!({
            "tag_name": "v1.2.0",
            "html_url": "https://github.com/letilav0/VISE/releases/tag/v1.2.0",
            "published_at": "2026-12-26T00:00:00Z",
            "assets": [
                {
                    "name": "SHA256SUMS.txt",
                    "browser_download_url": "https://github.com/letilav0/VISE/releases/download/v1.2.0/SHA256SUMS.txt"
                },
                {
                    "name": "VISE-Manager-1.2.0-windows-x64.zip",
                    "browser_download_url": "https://github.com/letilav0/VISE/releases/download/v1.2.0/VISE-Manager-1.2.0-windows-x64.zip",
                    "size": 42000
                }
            ]
        });
        let info = parse_manager_release_json(&v120).unwrap().unwrap();
        assert_eq!(info.version, "1.2.0");
        assert_eq!(info.asset_name, "VISE-Manager-1.2.0-windows-x64.zip");
        assert!(info.sha256_url.as_deref().unwrap().ends_with("SHA256SUMS.txt"));

        assert!(is_manager_update_available("1.0.1", &info));
        assert!(!is_manager_update_available("1.2.0", &info));
        assert!(!is_manager_update_available("1.3.0", &info));
    }

    #[test]
    fn extract_manager_zip_strips_wrapper_and_validates_security() {
        let tmp = TempDir::new().unwrap();

        // Valid wrapped archive
        let zip_path = make_zip(
            tmp.path(),
            "VISE-Manager-1.2.0-windows-x64.zip",
            &[
                ("VISE-Manager/VISE-Manager.exe", b"MZ new exe"),
                ("VISE-Manager/README.txt", b"notes"),
            ],
        );
        let stage = tmp.path().join("stage-1.2.0");
        extract_manager_zip(&zip_path, &stage).unwrap();
        assert_eq!(fs::read(stage.join(MANAGER_EXE_NAME)).unwrap(), b"MZ new exe");
        assert_eq!(fs::read(stage.join("README.txt")).unwrap(), b"notes");

        // SHA-256 verification lookup matches zip digest
        let digest = hex::encode(Sha256::digest(fs::read(&zip_path).unwrap()));
        let sums = format!("{}  VISE-Manager-1.2.0-windows-x64.zip\n", digest);
        assert_eq!(
            find_asset_checksum("VISE-Manager-1.2.0-windows-x64.zip", sums.as_bytes()).unwrap(),
            digest
        );

        // Traversal rejected
        let evil = make_zip(tmp.path(), "evil.zip", &[("../escape.exe", b"bad")]);
        let err = extract_manager_zip(&evil, &tmp.path().join("stage-evil")).unwrap_err();
        assert!(err.message.to_ascii_lowercase().contains("traversal"));

        // Missing VISE-Manager.exe rejected
        let no_exe = make_zip(tmp.path(), "noexe.zip", &[("VISE-Manager/readme.txt", b"hi")]);
        let err2 = extract_manager_zip(&no_exe, &tmp.path().join("stage-noexe")).unwrap_err();
        assert!(err2.message.contains(MANAGER_EXE_NAME));

        // Symlink rejected
        let sym_zip = tmp.path().join("sym.zip");
        {
            let f = File::create(&sym_zip).unwrap();
            let mut zw = ZipWriter::new(f);
            zw.add_symlink("VISE-Manager/link", "target", SimpleFileOptions::default())
                .unwrap();
            zw.finish().unwrap();
        }
        let err3 = extract_manager_zip(&sym_zip, &tmp.path().join("stage-sym")).unwrap_err();
        assert!(err3.message.to_ascii_lowercase().contains("symlink"));
    }

    #[test]
    fn stage_manager_update_refuses_missing_checksums() {
        let tmp = TempDir::new().unwrap();
        let release = ManagerReleaseInfo {
            tag: "v1.2.0".to_string(),
            version: "1.2.0".to_string(),
            asset_name: "VISE-Manager-1.2.0-windows-x64.zip".to_string(),
            asset_url: "https://github.com/letilav0/VISE/releases/download/v1.2.0/VISE-Manager-1.2.0-windows-x64.zip".to_string(),
            sha256_url: None,
            ..Default::default()
        };
        let err = stage_manager_update(&release, tmp.path()).unwrap_err();
        assert!(err.message.contains(SHA256SUMS_NAME));
    }

    #[test]
    fn write_apply_script_handles_pid_robocopy_and_legacy_internal_cleanup() {
        let tmp = TempDir::new().unwrap();
        let stage = tmp.path().join("self-update").join("stage-1.2.0");
        let install = tmp.path().join("app");
        let script = tmp.path().join("self-update").join("apply-update.cmd");

        write_apply_script(&script, 4321, &stage, &install).unwrap();
        let text = fs::read_to_string(&script).unwrap();
        assert!(text.contains("TARGET_PID=4321"));
        assert!(text.contains("robocopy"));
        assert!(text.contains("_internal"));
        assert!(text.contains("start \"\" \"%APP_EXE%\""));
        assert!(text.contains("del \"%~f0\""));
    }
}
