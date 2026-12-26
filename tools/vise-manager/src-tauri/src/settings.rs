use crate::models::{env_value, EnvMap, ViseResult};
use serde::{Deserialize, Serialize};
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

pub const SETTINGS_DIR_NAME: &str = "VISE";
pub const SETTINGS_FILE_NAME: &str = "manager-settings.json";
pub const FALLBACK_DIR_NAME: &str = ".vise-manager";
pub const FALLBACK_FILE_NAME: &str = "settings.json";
pub const DEFAULT_THEME: &str = "vice-dusk";
pub const THEME_NAMES: &[&str] = &["vice-dusk", "midnight"];
pub const DEFAULT_HUB_URL: &str = "https://vise.website";

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ManagerSettings {
    #[serde(default)]
    pub last_runner: String,
    #[serde(default)]
    pub custom_runners: Vec<String>,
    #[serde(default = "default_theme")]
    pub theme: String,
    #[serde(default)]
    pub window_geometry: String,
    #[serde(default)]
    pub export_dir: String,
    #[serde(default = "default_true")]
    pub auto_check_updates: bool,
    #[serde(default = "default_hub_url")]
    pub hub_url: String,
}

fn default_theme() -> String {
    DEFAULT_THEME.to_string()
}

fn default_true() -> bool {
    true
}

fn default_hub_url() -> String {
    DEFAULT_HUB_URL.to_string()
}

impl Default for ManagerSettings {
    fn default() -> Self {
        Self {
            last_runner: String::new(),
            custom_runners: Vec::new(),
            theme: DEFAULT_THEME.to_string(),
            window_geometry: String::new(),
            export_dir: String::new(),
            auto_check_updates: true,
            hub_url: DEFAULT_HUB_URL.to_string(),
        }
    }
}

pub fn normalize_theme(theme: &str) -> String {
    let v = theme.trim().to_ascii_lowercase();
    if THEME_NAMES.contains(&v.as_str()) {
        v
    } else {
        DEFAULT_THEME.to_string()
    }
}

pub fn normalize_hub_url(url: &str) -> String {
    let v = url.trim().trim_end_matches('/');
    if v.starts_with("https://") || v.starts_with("http://") {
        v.to_string()
    } else {
        DEFAULT_HUB_URL.to_string()
    }
}

impl ManagerSettings {
    pub fn sanitize(&mut self) {
        self.theme = normalize_theme(&self.theme);
        self.hub_url = normalize_hub_url(&self.hub_url);
        let mut dedup = Vec::new();
        for item in &self.custom_runners {
            let trimmed = item.trim();
            if !trimmed.is_empty() && !dedup.iter().any(|x: &String| x == trimmed) {
                dedup.push(trimmed.to_string());
            }
        }
        self.custom_runners = dedup;
    }
}

fn fallback_home_dir(env: Option<&EnvMap>) -> PathBuf {
    if let Some(p) = env_value(env, "USERPROFILE").or_else(|| env_value(env, "HOME")) {
        return PathBuf::from(p);
    }
    PathBuf::from(".")
}

pub fn default_settings_path(env: Option<&EnvMap>) -> PathBuf {
    if let Some(local) = env_value(env, "LOCALAPPDATA") {
        return PathBuf::from(local)
            .join(SETTINGS_DIR_NAME)
            .join(SETTINGS_FILE_NAME);
    }
    fallback_home_dir(env)
        .join(FALLBACK_DIR_NAME)
        .join(FALLBACK_FILE_NAME)
}

pub fn updates_work_dir(env: Option<&EnvMap>) -> PathBuf {
    if let Some(local) = env_value(env, "LOCALAPPDATA") {
        return PathBuf::from(local)
            .join(SETTINGS_DIR_NAME)
            .join("manager-updates");
    }
    fallback_home_dir(env)
        .join(FALLBACK_DIR_NAME)
        .join("manager-updates")
}

pub fn load_settings(path: Option<&Path>, env: Option<&EnvMap>) -> ManagerSettings {
    let target = path
        .map(PathBuf::from)
        .unwrap_or_else(|| default_settings_path(env));
    let Ok(raw) = fs::read_to_string(&target) else {
        return ManagerSettings::default();
    };
    let cleaned = raw.trim_start_matches('\u{FEFF}');
    let mut parsed: ManagerSettings = serde_json::from_str(cleaned).unwrap_or_default();
    parsed.sanitize();
    parsed
}

pub fn save_settings(
    settings: &ManagerSettings,
    path: Option<&Path>,
    env: Option<&EnvMap>,
) -> ViseResult<PathBuf> {
    let target = path
        .map(PathBuf::from)
        .unwrap_or_else(|| default_settings_path(env));
    if let Some(parent) = target.parent() {
        fs::create_dir_all(parent)?;
    }
    let mut clean = settings.clone();
    clean.sanitize();
    let payload = format!("{}\n", serde_json::to_string_pretty(&clean)?);
    let tmp = target.with_file_name(format!(
        "{}.tmp",
        target
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or(SETTINGS_FILE_NAME)
    ));
    {
        let mut f = fs::File::create(&tmp)?;
        f.write_all(payload.as_bytes())?;
        f.sync_all()?;
    }
    if let Err(e) = fs::rename(&tmp, &target) {
        let _ = fs::remove_file(&tmp);
        return Err(e.into());
    }
    Ok(target)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_and_isolation() {
        let dir = tempfile::tempdir().unwrap();
        let mut env = EnvMap::new();
        env.insert(
            "LOCALAPPDATA".into(),
            dir.path().to_string_lossy().to_string(),
        );
        let p = default_settings_path(Some(&env));
        assert!(p.starts_with(dir.path()));

        let mut s = ManagerSettings::default();
        s.theme = "MIDNIGHT".into();
        s.hub_url = "https://vise.website/".into();
        s.custom_runners = vec!["F:\\a".into(), "F:\\a".into(), "  ".into()];
        save_settings(&s, None, Some(&env)).unwrap();

        let loaded = load_settings(None, Some(&env));
        assert_eq!(loaded.theme, "midnight");
        assert_eq!(loaded.hub_url, "https://vise.website");
        assert_eq!(loaded.custom_runners, vec!["F:\\a"]);
    }
}
