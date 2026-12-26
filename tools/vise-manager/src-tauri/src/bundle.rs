//! Sanitized diagnostic support bundle export (`vise.report_bundle.v1`).
//!
//! Builds an atomically replaced ZIP archive containing:
//! - `report.json` (OS, app, bundle metadata, log summary, plugin/script/asset/preset counts)
//! - redacted `vise.log` (or a short placeholder note if missing)
//! - redacted `vise.ini` (if present — secret values and user paths stripped)
//! - redacted `vise-bundle.json` (if present)
//! - redacted `mods/.vise_presets.json` (if present)
//!
//! Never includes `.asi`/`.dll` binaries, save files, or unredacted user paths.

use crate::ini_edit::IniDocument;
use crate::log_tail::{json_secret_key_re, parse_log_line, summarize_log};
use crate::models::{
    APP_NAME, PRESET_MANIFEST_SCHEMA, REPORT_BUNDLE_SCHEMA, ViseError, ViseResult,
};
use chrono::{DateTime, Local, Utc};
use serde_json::{json, Map, Value};
use std::collections::{HashMap, HashSet};
use std::fs::{self, File};
use std::io::Write;
use std::path::{Path, PathBuf};
use zip::write::SimpleFileOptions;
use zip::{CompressionMethod, ZipWriter};

pub use crate::log_tail::{redact_sensitive_text, sanitize_text};

pub const DEFAULT_REPORT_SCHEMA: &str = REPORT_BUNDLE_SCHEMA;
const BOM: char = '\u{feff}';
const REDACTED: &str = "REDACTED";

/// Sanitize a single log line (same rules as [`sanitize_text`]).
pub fn sanitize_line(line: &str, home: Option<&Path>, extra_secrets: &[&str]) -> String {
    sanitize_text(line, home, extra_secrets)
}

/// Return the default support bundle ZIP filename for `runner_dir`.
pub fn default_report_name(runner_dir: &Path) -> String {
    default_report_name_at(runner_dir, Local::now())
}

/// Deterministic filename helper taking an explicit timestamp.
pub fn default_report_name_at<Tz: chrono::TimeZone>(
    runner_dir: &Path,
    now: DateTime<Tz>,
) -> String
where
    Tz::Offset: std::fmt::Display,
{
    let stamp = now.format("%Y%m%d-%H%M%S");
    let name = runner_dir
        .file_name()
        .and_then(|n| n.to_str())
        .filter(|s| !s.is_empty())
        .unwrap_or("runner");
    format!("vise-report-{}-{}.zip", name, stamp)
}

fn sanitize_json_value(value: &Value) -> Value {
    match value {
        Value::String(s) => Value::String(redact_sensitive_text(s)),
        Value::Array(items) => Value::Array(items.iter().map(sanitize_json_value).collect()),
        Value::Object(map) => {
            let mut out = Map::with_capacity(map.len());
            for (key, item) in map {
                if json_secret_key_re().is_match(key) {
                    if let Value::String(s) = item {
                        if !s.is_empty() {
                            out.insert(key.clone(), Value::String(REDACTED.to_string()));
                            continue;
                        }
                    }
                }
                out.insert(key.clone(), sanitize_json_value(item));
            }
            Value::Object(out)
        }
        other => other.clone(),
    }
}

fn read_sanitized_json_file(path: &Path) -> Option<(Value, String)> {
    if !path.is_file() {
        return None;
    }
    let bytes = fs::read(path).ok()?;
    let raw_text = String::from_utf8_lossy(&bytes).into_owned();
    let trimmed = raw_text.trim_start_matches(BOM);

    let parsed = serde_json::from_str::<Value>(trimmed).ok();
    let mut sanitized = redact_sensitive_text(&raw_text);

    if let Some(ref val) = parsed {
        let sanitized_valid =
            serde_json::from_str::<Value>(sanitized.trim_start_matches(BOM)).is_ok();
        if !sanitized_valid {
            let clean_val = sanitize_json_value(val);
            if let Ok(pretty) = serde_json::to_string_pretty(&clean_val) {
                sanitized = format!("{}\n", pretty);
            }
        }
        let sanitized_val = sanitize_json_value(val);
        Some((sanitized_val, sanitized))
    } else {
        Some((json!({}), sanitized))
    }
}

fn redact_ini_text(raw_ini: &str) -> String {
    let mut doc = IniDocument::parse(raw_ini);
    let _ = doc.redact_keys(|_section, key| json_secret_key_re().is_match(key), REDACTED);
    redact_sensitive_text(&doc.render())
}

fn scan_inventory_names(dir: &Path, suffix: &str) -> Vec<String> {
    let entries = match fs::read_dir(dir) {
        Ok(rd) => rd,
        Err(_) => return Vec::new(),
    };
    let mut names = Vec::new();
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_file() {
            if let Some(name) = path.file_name().and_then(|n| n.to_str()) {
                if name.to_ascii_lowercase().ends_with(suffix) {
                    names.push(name.to_string());
                }
            }
        }
    }
    names.sort_by_key(|n| n.to_ascii_lowercase());
    names
}

fn scan_folder_pair(runner_dir: &Path, folder: &str, suffix: &str) -> (Vec<String>, Vec<String>) {
    let active_dir = runner_dir.join(folder);
    let disabled_dir = active_dir.join(".disabled");
    (
        scan_inventory_names(&active_dir, suffix),
        scan_inventory_names(&disabled_dir, suffix),
    )
}

fn count_files_recursive(dir: &Path, suffix: Option<&str>, depth: usize) -> usize {
    if depth > 8 || !dir.is_dir() {
        return 0;
    }
    let entries = match fs::read_dir(dir) {
        Ok(rd) => rd,
        Err(_) => return 0,
    };
    let mut count = 0usize;
    for entry in entries.flatten() {
        let name = entry.file_name();
        let name_str = name.to_string_lossy();
        if name_str.starts_with('.') {
            continue;
        }
        let Ok(file_type) = entry.file_type() else {
            continue;
        };
        if file_type.is_symlink() {
            continue;
        }
        let path = entry.path();
        if file_type.is_dir() {
            count += count_files_recursive(&path, suffix, depth + 1);
        } else if file_type.is_file() {
            match suffix {
                Some(ext) => {
                    if name_str.to_ascii_lowercase().ends_with(ext) {
                        count += 1;
                    }
                }
                None => count += 1,
            }
        }
    }
    count
}

fn count_packages(runner_dir: &Path) -> usize {
    let pkg_root = runner_dir.join("packages");
    let entries = match fs::read_dir(&pkg_root) {
        Ok(rd) => rd,
        Err(_) => return 0,
    };
    let mut count = 0usize;
    for entry in entries.flatten() {
        let name = entry.file_name();
        if name.to_string_lossy().starts_with('.') {
            continue;
        }
        if entry.file_type().map(|t| t.is_dir()).unwrap_or(false) {
            count += 1;
        }
    }
    count
}

fn collect_preset_manifests(dir: &Path, depth: usize, out: &mut Vec<PathBuf>) {
    if depth > 8 || !dir.is_dir() {
        return;
    }
    let entries = match fs::read_dir(dir) {
        Ok(rd) => rd,
        Err(_) => return,
    };
    let mut children: Vec<PathBuf> = Vec::new();
    for entry in entries.flatten() {
        let name = entry.file_name();
        let name_str = name.to_string_lossy();
        let Ok(ft) = entry.file_type() else {
            continue;
        };
        if ft.is_symlink() {
            continue;
        }
        if ft.is_dir() {
            if !name_str.starts_with('.') {
                children.push(entry.path());
            }
        } else if ft.is_file() && name_str.eq_ignore_ascii_case("preset.json") {
            out.push(entry.path());
        }
    }
    children.sort_by_key(|p| p.to_string_lossy().to_ascii_lowercase());
    for child in children {
        collect_preset_manifests(&child, depth + 1, out);
    }
}

fn scan_presets_summary(runner_dir: &Path) -> Vec<Value> {
    let mods_root = runner_dir.join("mods");
    let patches_root = mods_root.join("patches");
    if !patches_root.is_dir() {
        return Vec::new();
    }

    let mut state_enabled: HashMap<String, bool> = HashMap::new();
    let state_path = mods_root.join(".vise_presets.json");
    if let Ok(bytes) = fs::read(&state_path) {
        let text = String::from_utf8_lossy(&bytes);
        if let Ok(Value::Object(root)) = serde_json::from_str::<Value>(text.trim_start_matches(BOM)) {
            if let Some(Value::Object(map)) = root.get("enabled") {
                for (k, v) in map {
                    if let Some(b) = v.as_bool() {
                        state_enabled.insert(k.clone(), b);
                    }
                }
            }
        }
    }

    let mut manifests = Vec::new();
    collect_preset_manifests(&patches_root, 0, &mut manifests);
    manifests.sort_by_key(|p| p.to_string_lossy().to_ascii_lowercase());

    let mut seen: HashSet<String> = HashSet::new();
    let mut entries = Vec::new();
    for manifest_path in manifests {
        let Ok(bytes) = fs::read(&manifest_path) else {
            continue;
        };
        let text = String::from_utf8_lossy(&bytes);
        let Ok(Value::Object(data)) = serde_json::from_str::<Value>(text.trim_start_matches(BOM))
        else {
            continue;
        };
        if data.get("schema").and_then(Value::as_str) != Some(PRESET_MANIFEST_SCHEMA) {
            continue;
        }
        let Some(preset_id) = data
            .get("id")
            .and_then(Value::as_str)
            .map(str::trim)
            .filter(|s| !s.is_empty())
        else {
            continue;
        };
        if !seen.insert(preset_id.to_string()) {
            continue;
        }
        let default_enabled = data
            .get("default_enabled")
            .and_then(Value::as_bool)
            .unwrap_or(true);
        let enabled = state_enabled
            .get(preset_id)
            .copied()
            .unwrap_or(default_enabled);
        let title = data
            .get("title")
            .and_then(Value::as_str)
            .filter(|s| !s.is_empty())
            .unwrap_or(preset_id);
        let group = data.get("group").and_then(Value::as_str).unwrap_or("");

        entries.push(json!({
            "id": preset_id,
            "title": redact_sensitive_text(title),
            "enabled": enabled,
            "group": redact_sensitive_text(group),
        }));
    }
    entries
}

fn temp_sibling_path(path: &Path) -> PathBuf {
    let mut os = path.as_os_str().to_os_string();
    os.push(".tmp");
    PathBuf::from(os)
}

/// Export a clean, redacted diagnostic support ZIP bundle.
///
/// Returns `{ "path": ..., "size": ..., "files": [...] }`.
pub fn export_support_bundle(
    runner_dir: &Path,
    dest_zip: &Path,
    app_version: &str,
    runner_label: &str,
) -> ViseResult<Value> {
    if !runner_dir.is_dir() {
        return Err(ViseError::log_err(format!(
            "runner directory not found: {}",
            runner_dir.display()
        )));
    }

    // 1. Read and redact vise.log (or write a placeholder note if missing).
    let log_path = runner_dir.join("vise.log");
    let (sanitized_log, log_summary) = match fs::read(&log_path) {
        Ok(bytes) => {
            let log_text = String::from_utf8_lossy(&bytes).into_owned();
            let parsed_lines: Vec<_> = log_text
                .lines()
                .enumerate()
                .map(|(idx, line)| parse_log_line(line, idx + 1))
                .collect();
            let summary = summarize_log(&parsed_lines);
            (redact_sensitive_text(&log_text), summary)
        }
        Err(_) => (
            format!(
                "{}: vise.log was not found in the runner directory.\n",
                APP_NAME
            ),
            summarize_log(&[]),
        ),
    };

    // 2. Read and redact vise.ini if present.
    let ini_path = runner_dir.join("vise.ini");
    let sanitized_ini = if ini_path.is_file() {
        fs::read(&ini_path)
            .ok()
            .map(|b| redact_ini_text(&String::from_utf8_lossy(&b)))
    } else {
        None
    };

    // 3. Read and redact vise-bundle.json if present.
    let manifest_path = runner_dir.join("vise-bundle.json");
    let (bundled_manifest, sanitized_manifest) = match read_sanitized_json_file(&manifest_path) {
        Some((val, text)) => (val, Some(text)),
        None => (json!({}), None),
    };

    // 4. Read and redact mods/.vise_presets.json if present.
    let presets_state_path = runner_dir.join("mods").join(".vise_presets.json");
    let sanitized_presets_state =
        read_sanitized_json_file(&presets_state_path).map(|(_, text)| text);

    // 5. Collect safe metadata inventories (never binary contents or saves).
    let (active_plugins, disabled_plugins) = scan_folder_pair(runner_dir, "plugins", ".asi");
    let (active_scripts, disabled_scripts) = scan_folder_pair(runner_dir, "scripts", ".luau");
    let presets = scan_presets_summary(runner_dir);

    let mods_root = runner_dir.join("mods");
    let models_count = count_files_recursive(&mods_root.join("models"), None, 0);
    let textures_count = count_files_recursive(&mods_root.join("textures"), None, 0);
    let anims_count = count_files_recursive(&mods_root.join("anims"), None, 0);
    let stream_count = count_files_recursive(&mods_root.join("stream"), None, 0);
    let overrides_count = count_files_recursive(&mods_root.join("overrides"), None, 0);
    let patches_count = count_files_recursive(&mods_root.join("patches"), Some(".vpatch.json"), 0);
    let packages_count = count_packages(runner_dir);
    let total_assets = models_count
        + textures_count
        + anims_count
        + stream_count
        + overrides_count
        + patches_count
        + packages_count;

    let mut files: Vec<String> = vec!["vise.log".to_string()];
    if sanitized_ini.is_some() {
        files.push("vise.ini".to_string());
    }
    if sanitized_manifest.is_some() {
        files.push("vise-bundle.json".to_string());
    }
    if sanitized_presets_state.is_some() {
        files.push("mods/.vise_presets.json".to_string());
    }
    files.push("report.json".to_string());

    let resolved_runner = runner_dir
        .canonicalize()
        .unwrap_or_else(|_| runner_dir.to_path_buf());
    let resolved_display = resolved_runner.to_string_lossy();
    let cleaned_runner_display = resolved_display
        .strip_prefix(r"\\?\")
        .unwrap_or(&resolved_display);

    let report = json!({
        "schema": DEFAULT_REPORT_SCHEMA,
        "generated_at": Utc::now().format("%Y-%m-%dT%H:%M:%SZ").to_string(),
        "app_name": APP_NAME,
        "app_version": app_version,
        "runner_label": redact_sensitive_text(runner_label),
        "runner_dir": redact_sensitive_text(cleaned_runner_display),
        "os": {
            "os": std::env::consts::OS,
            "arch": std::env::consts::ARCH,
            "family": std::env::consts::FAMILY,
        },
        "log_summary": log_summary,
        "bundled_manifest": bundled_manifest,
        "active_plugins": active_plugins,
        "disabled_plugins": disabled_plugins,
        "active_scripts": active_scripts,
        "disabled_scripts": disabled_scripts,
        "presets": presets,
        "counts": {
            "active_plugins": active_plugins.len(),
            "disabled_plugins": disabled_plugins.len(),
            "active_scripts": active_scripts.len(),
            "disabled_scripts": disabled_scripts.len(),
            "presets": presets.len(),
            "assets": {
                "models": models_count,
                "textures": textures_count,
                "anims": anims_count,
                "stream": stream_count,
                "overrides": overrides_count,
                "patches": patches_count,
                "packages": packages_count,
                "total": total_assets,
            },
        },
        "files": files,
    });
    let report_text = format!(
        "{}\n",
        serde_json::to_string_pretty(&report)
            .map_err(|e| ViseError::log_err(format!("Could not serialize report.json: {}", e)))?
    );

    // 6. Write ZIP atomically via sibling .tmp + rename.
    let tmp_path = temp_sibling_path(dest_zip);
    if let Some(parent) = dest_zip.parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)?;
        }
    }
    if tmp_path.exists() {
        let _ = fs::remove_file(&tmp_path);
    }

    let write_res = (|| -> ViseResult<()> {
        let file = File::create(&tmp_path)?;
        let mut archive = ZipWriter::new(file);
        let options = SimpleFileOptions::default().compression_method(CompressionMethod::Deflated);

        let mut add_entry = |name: &str, content: &str| -> ViseResult<()> {
            archive
                .start_file(name, options)
                .map_err(|e| ViseError::log_err(format!("ZIP write error ({}): {}", name, e)))?;
            archive.write_all(content.as_bytes())?;
            Ok(())
        };

        add_entry("vise.log", &sanitized_log)?;
        if let Some(ref ini_text) = sanitized_ini {
            add_entry("vise.ini", ini_text)?;
        }
        if let Some(ref manifest_text) = sanitized_manifest {
            add_entry("vise-bundle.json", manifest_text)?;
        }
        if let Some(ref presets_state_text) = sanitized_presets_state {
            add_entry("mods/.vise_presets.json", presets_state_text)?;
        }
        add_entry("report.json", &report_text)?;

        let mut finished = archive
            .finish()
            .map_err(|e| ViseError::log_err(format!("ZIP finalize error: {}", e)))?;
        finished.flush()?;
        finished.sync_all()?;
        drop(finished);

        fs::rename(&tmp_path, dest_zip)?;
        Ok(())
    })();

    if let Err(err) = write_res {
        let _ = fs::remove_file(&tmp_path);
        return Err(err);
    }

    let size = fs::metadata(dest_zip).map(|m| m.len()).unwrap_or(0);
    Ok(json!({
        "path": dest_zip.to_string_lossy().to_string(),
        "size": size,
        "files": files,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use chrono::TimeZone;
    use std::io::Read;
    use tempfile::TempDir;
    use zip::ZipArchive;

    fn read_zip_entries(path: &Path) -> HashMap<String, String> {
        let file = File::open(path).unwrap();
        let mut archive = ZipArchive::new(file).unwrap();
        let mut map = HashMap::new();
        for i in 0..archive.len() {
            let mut entry = archive.by_index(i).unwrap();
            let mut buf = String::new();
            entry.read_to_string(&mut buf).unwrap();
            map.insert(entry.name().to_string(), buf);
        }
        map
    }

    #[test]
    fn default_report_name_format() {
        let dt = Utc.with_ymd_and_hms(2026, 1, 2, 3, 4, 5).unwrap();
        assert_eq!(
            default_report_name_at(Path::new(r"C:\some\runner"), dt),
            "vise-report-runner-20260102-030405.zip"
        );
    }

    #[test]
    fn export_support_bundle_redacts_secrets_and_excludes_binaries_and_saves() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path().join("myrunner");
        fs::create_dir_all(runner.join("plugins").join(".disabled")).unwrap();
        fs::create_dir_all(runner.join("scripts").join(".disabled")).unwrap();
        fs::create_dir_all(runner.join("mods").join("patches").join("demo")).unwrap();
        fs::create_dir_all(runner.join("mods").join("textures")).unwrap();
        fs::create_dir_all(runner.join("saves")).unwrap();

        fs::write(
            runner.join("vise.log"),
            concat!(
                "[INFO] VISE 1.0.0 starting\n",
                "[DEBUG] config loaded from C:\\Users\\Aryan\\AppData\\Local\\VISE\\vise.ini\n",
                "[ERROR] [vise-luau] Authorization: Bearer topsecret123\n",
                "[WARN] [vise-vfs] token = \"ab#cd;ef\"\n",
            ),
        )
        .unwrap();
        fs::write(
            runner.join("vise.ini"),
            concat!(
                "[vise]\n",
                "tick_hz = 60\n",
                "custom_dir = C:\\Users\\Aryan\\Games\\GTAVI\n",
                "[dev_bridge]\n",
                "token = old spaced secret\n",
                "token = \"super-secret-ini-token\" # keep comment\n",
                "password = my spaced secret # trailing\n",
            ),
        )
        .unwrap();
        fs::write(
            runner.join("vise-bundle.json"),
            r#"{"schema":"vise.bundle_manifest.v1","version":"1.0.0","note":"Authorization: Bearer leak999"}"#,
        )
        .unwrap();
        fs::write(
            runner.join("mods").join(".vise_presets.json"),
            r#"{"schema":"vise.xml_preset_state.v1","enabled":{"demo":true}}"#,
        )
        .unwrap();
        fs::write(
            runner.join("mods").join("patches").join("demo").join("preset.json"),
            r#"{"schema":"vise.xml_preset.v1","id":"demo","title":"Demo Preset","group":"gfx","patches":["a.vpatch.json"]}"#,
        )
        .unwrap();
        fs::write(
            runner.join("mods").join("patches").join("demo").join("a.vpatch.json"),
            "{}",
        )
        .unwrap();
        fs::write(runner.join("mods").join("textures").join("skin.dgtex"), b"DGTX").unwrap();
        fs::write(runner.join("plugins").join("vise-menu.asi"), b"MZ-BINARY").unwrap();
        fs::write(runner.join("plugins").join(".disabled").join("old.asi"), b"MZ-OLD").unwrap();
        fs::write(runner.join("scripts").join("hello.luau"), "print('hi')\n").unwrap();
        fs::write(runner.join("scripts").join(".disabled").join("off.luau"), "print('off')\n").unwrap();
        fs::write(runner.join("saves").join("slot1.sav"), b"PRIVATE-SAVE-DATA").unwrap();

        let dest = dir.path().join("out").join("support.zip");
        let meta = export_support_bundle(&runner, &dest, "1.0.1", "Bogdy 1.0.2.1").unwrap();
        assert!(dest.is_file());
        assert!(!temp_sibling_path(&dest).exists());
        assert!(meta["size"].as_u64().unwrap() > 0);
        assert_eq!(
            meta["files"],
            json!([
                "vise.log",
                "vise.ini",
                "vise-bundle.json",
                "mods/.vise_presets.json",
                "report.json"
            ])
        );

        let entries = read_zip_entries(&dest);
        assert_eq!(entries.len(), 5);
        assert!(!entries.keys().any(|k| k.ends_with(".asi") || k.contains("saves")));

        for (name, content) in &entries {
            for secret in [
                "Aryan",
                "topsecret123",
                "ab#cd;ef",
                "old spaced secret",
                "super-secret-ini-token",
                "my spaced secret",
                "leak999",
                "PRIVATE-SAVE-DATA",
                "MZ-BINARY",
            ] {
                assert!(
                    !content.contains(secret),
                    "secret {secret:?} leaked into {name}:\n{content}"
                );
            }
        }

        // vise-bundle.json must remain valid JSON even after Authorization redaction.
        let bundle_json: Value = serde_json::from_str(&entries["vise-bundle.json"]).unwrap();
        assert_eq!(bundle_json["note"], "Authorization: REDACTED");

        // vise.ini kept non-secret settings and redacted secrets + paths.
        assert!(entries["vise.ini"].contains("tick_hz = 60"));
        assert!(entries["vise.ini"].contains("token = REDACTED # keep comment"));
        assert!(entries["vise.ini"].contains("password = REDACTED # trailing"));
        assert!(entries["vise.ini"].contains("%USERPROFILE%\\Games\\GTAVI"));

        // report.json checks.
        let report: Value = serde_json::from_str(&entries["report.json"]).unwrap();
        assert_eq!(report["schema"], REPORT_BUNDLE_SCHEMA);
        assert_eq!(report["app_version"], "1.0.1");
        assert_eq!(report["runner_label"], "Bogdy 1.0.2.1");
        assert_eq!(report["log_summary"]["total"], 4);
        assert_eq!(report["log_summary"]["errors"], 1);
        assert_eq!(report["log_summary"]["warnings"], 1);
        assert_eq!(report["active_plugins"], json!(["vise-menu.asi"]));
        assert_eq!(report["disabled_plugins"], json!(["old.asi"]));
        assert_eq!(report["active_scripts"], json!(["hello.luau"]));
        assert_eq!(report["disabled_scripts"], json!(["off.luau"]));
        assert_eq!(report["counts"]["assets"]["textures"], 1);
        assert_eq!(report["counts"]["assets"]["patches"], 1);
        assert_eq!(report["presets"][0]["id"], "demo");
        assert_eq!(report["presets"][0]["enabled"], true);
    }

    #[test]
    fn export_handles_missing_optional_files_and_missing_runner() {
        let dir = TempDir::new().unwrap();
        let missing_runner = dir.path().join("does-not-exist");
        let dest = dir.path().join("nope.zip");
        assert!(export_support_bundle(&missing_runner, &dest, "1.0.1", "Test").is_err());
        assert!(!dest.exists());

        let empty_runner = dir.path().join("empty_runner");
        fs::create_dir_all(&empty_runner).unwrap();
        let dest2 = dir.path().join("minimal.zip");
        let meta = export_support_bundle(&empty_runner, &dest2, "1.0.1", "Minimal").unwrap();
        assert_eq!(meta["files"], json!(["vise.log", "report.json"]));

        let entries = read_zip_entries(&dest2);
        assert!(entries["vise.log"].contains("not found"));
        let report: Value = serde_json::from_str(&entries["report.json"]).unwrap();
        assert_eq!(report["log_summary"]["total"], 0);
        assert_eq!(report["bundled_manifest"], json!({}));
    }
}
