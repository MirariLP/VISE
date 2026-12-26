use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fmt;
use std::path::PathBuf;

pub const APP_NAME: &str = "VISE Manager";
pub const APP_VERSION: &str = env!("CARGO_PKG_VERSION");

pub const BUNDLE_MANIFEST_SCHEMA: &str = "vise.bundle_manifest.v1";
pub const LEGACY_BUNDLE_MANIFEST_SCHEMAS: &[&str] = &["vise.runner_bundle.v1"];
pub const PRESET_MANIFEST_SCHEMA: &str = "vise.xml_preset.v1";
pub const PRESET_STATE_SCHEMA: &str = "vise.xml_preset_state.v1";
pub const XML_PATCH_SCHEMA: &str = "vise.xml_patch.v1";
pub const MOD_PACKAGE_SCHEMA: &str = "vise.mod.v1";
pub const REPORT_BUNDLE_SCHEMA: &str = "vise.report_bundle.v1";

pub const CORE_PLUGIN_NAMES: &[&str] = &[
    "vise-menu.asi",
    "vise-luau.asi",
    "vise-vfs.asi",
    "vise-textures.asi",
    "vise-mnk.asi",
    "vise-console.asi",
];

pub fn is_accepted_bundle_schema(schema: &str) -> bool {
    schema == BUNDLE_MANIFEST_SCHEMA || LEGACY_BUNDLE_MANIFEST_SCHEMAS.contains(&schema)
}

pub fn is_core_plugin_name(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    CORE_PLUGIN_NAMES.iter().any(|&c| c == lower)
}

pub type EnvMap = BTreeMap<String, String>;

#[derive(Debug, Clone)]
pub struct ViseError {
    pub kind: &'static str,
    pub message: String,
}

impl ViseError {
    pub fn new(kind: &'static str, msg: impl Into<String>) -> Self {
        Self {
            kind,
            message: msg.into(),
        }
    }
    pub fn runner(msg: impl Into<String>) -> Self {
        Self::new("runner", msg)
    }
    pub fn update(msg: impl Into<String>) -> Self {
        Self::new("update", msg)
    }
    pub fn ini(msg: impl Into<String>) -> Self {
        Self::new("ini", msg)
    }
    pub fn mod_err(msg: impl Into<String>) -> Self {
        Self::new("mod", msg)
    }
    pub fn preset(msg: impl Into<String>) -> Self {
        Self::new("preset", msg)
    }
    pub fn log_err(msg: impl Into<String>) -> Self {
        Self::new("log", msg)
    }
    pub fn hub(msg: impl Into<String>) -> Self {
        Self::new("hub", msg)
    }
}

impl fmt::Display for ViseError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.message)
    }
}

impl std::error::Error for ViseError {}

impl From<std::io::Error> for ViseError {
    fn from(e: std::io::Error) -> Self {
        Self::new("io", e.to_string())
    }
}

impl From<serde_json::Error> for ViseError {
    fn from(e: serde_json::Error) -> Self {
        Self::new("json", e.to_string())
    }
}

impl From<String> for ViseError {
    fn from(s: String) -> Self {
        Self::new("error", s)
    }
}

pub type ViseResult<T> = Result<T, ViseError>;

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct RunnerInstall {
    pub id: String,
    pub launcher: String,
    pub label: String,
    pub runner_dir: PathBuf,
    pub launcher_dir: Option<PathBuf>,
    pub runner_exe: Option<PathBuf>,
    pub detected_by: String,
    pub source_path: Option<PathBuf>,
    pub is_custom: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct LaunchTarget {
    pub path: PathBuf,
    pub cwd: PathBuf,
    pub kind: String, // "cmd" | "ps1" | "exe"
    pub args: Vec<String>,
    pub needs_console: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct InstalledBundle {
    pub version: Option<String>,
    pub abi: Option<String>,
    pub target_build: Option<String>,
    pub platform: Option<String>,
    pub manifest: serde_json::Value,
    pub enabled: bool,
    pub has_ini: bool,
    pub has_log: bool,
    pub plugin_count: usize,
    pub disabled_plugin_count: usize,
    pub script_count: usize,
    pub disabled_script_count: usize,
    pub error: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ReleaseInfo {
    pub tag: String,
    pub version: String,
    pub name: String,
    pub html_url: String,
    pub published_at: String,
    pub notes: String,
    pub asset_name: String,
    pub asset_url: String,
    pub asset_size: u64,
    pub prerelease: bool,
    pub sha256_url: Option<String>,
    #[serde(default)]
    pub kelvaroq_asset_name: Option<String>,
    #[serde(default)]
    pub kelvaroq_asset_url: Option<String>,
    #[serde(default)]
    pub kelvaroq_asset_size: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ManagerReleaseInfo {
    pub tag: String,
    pub version: String,
    pub html_url: String,
    pub published_at: String,
    pub asset_name: String,
    pub asset_url: String,
    pub asset_size: u64,
    pub sha256_url: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UpdatePlan {
    pub install_id: String,
    pub runner_dir: PathBuf,
    pub current_version: Option<String>,
    pub latest_version: String,
    pub needs_update: bool,
    pub release: ReleaseInfo,
    pub reason: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct UpdateResult {
    pub ok: bool,
    pub updated: bool,
    pub from_version: Option<String>,
    pub to_version: Option<String>,
    pub backup_dir: Option<PathBuf>,
    pub downloaded_asset: Option<PathBuf>,
    pub files_written: Vec<String>,
    pub files_preserved: Vec<String>,
    pub migrated_mods: Vec<String>,
    pub parked_conflicts: Vec<String>,
    pub existing_summary: ExistingModsSummary,
    pub error: Option<String>,
    pub log: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ExistingModsSummary {
    pub user_plugins: usize,
    pub scripts: usize,
    pub models: usize,
    pub textures: usize,
    pub anims: usize,
    pub stream: usize,
    pub packages: usize,
    pub overrides: usize,
    pub grouped_loose_assets: usize,
    pub patches: usize,
    pub legacy_mods_asi: usize,
    pub total: usize,
    pub grouped_total: usize,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct IniEntry {
    pub section: String,
    pub key: String,
    pub value: String,
    pub raw_value: String,
    pub line_no: usize,
    pub raw: String,
    pub inline_comment: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct PluginItem {
    pub name: String,
    pub path: PathBuf,
    pub enabled: bool,
    pub size: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ScriptItem {
    pub name: String,
    pub path: PathBuf,
    pub enabled: bool,
    pub relative: String,
    pub size: u64,
    pub is_module: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct AssetItem {
    pub name: String,
    pub category: String,
    pub path: PathBuf,
    pub relative: String,
    pub enabled: bool,
    pub size: u64,
    pub detail: String,
    pub toggleable: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct PresetInfo {
    pub id: String,
    pub title: String,
    pub description: String,
    pub group: String,
    pub conflicts_with: Vec<String>,
    pub default_enabled: bool,
    pub enabled: bool,
    pub preset_dir: PathBuf,
    pub relative_dir: String,
    pub patches: Vec<String>,
    pub missing_patches: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct PresetConflict {
    pub target: String,
    pub path: String,
    pub field: String,
    pub mod_a: String,
    pub mod_b: String,
    pub detail: String,
    pub source_a: String,
    pub source_b: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct LogLine {
    pub number: usize,
    pub raw: String,
    pub level: String,
    pub plugin: String,
    pub message: String,
}

pub fn format_size(size: u64) -> String {
    if size < 1024 {
        format!("{} B", size)
    } else if size < 1024 * 1024 {
        format!("{:.1} KB", (size as f64) / 1024.0)
    } else {
        format!("{:.1} MB", (size as f64) / (1024.0 * 1024.0))
    }
}

pub fn env_value(env: Option<&EnvMap>, key: &str) -> Option<String> {
    if let Some(map) = env {
        if let Some(v) = map.get(key) {
            let trimmed = v.trim();
            if !trimmed.is_empty() {
                return Some(trimmed.to_string());
            }
        }
        for (k, v) in map {
            if k.eq_ignore_ascii_case(key) {
                let trimmed = v.trim();
                if !trimmed.is_empty() {
                    return Some(trimmed.to_string());
                }
            }
        }
        return None;
    }
    std::env::var(key)
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
}
