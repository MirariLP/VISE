use crate::models::{
    env_value, format_size, is_core_plugin_name, EnvMap, InstalledBundle, ManagerReleaseInfo,
    ReleaseInfo, RunnerInstall, APP_NAME, APP_VERSION,
};
use crate::settings::{self, ManagerSettings};
use crate::{bundle, hub, ini_edit, log_tail, mods, presets, protocol, runners, self_update, updater};
use base64::Engine;
use chrono::Local;
use once_cell::sync::Lazy;
use regex::Regex;
use serde_json::{json, Map, Value};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Arc, Mutex};
use tauri::{AppHandle, Emitter, Manager};

const MAX_ACTIVITY_ENTRIES: usize = 250;
const MAX_UPLOAD_BYTES: usize = 256 * 1024 * 1024;

static SELECTED_SUFFIX_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"(?i)\s*\(selected\)\s*$").unwrap());
static MD_LINK_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"\[([^\]]+)\]\(([^)]+)\)").unwrap());
static MD_HTTP_LINK_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"\[([^\]]+)\]\((https?://[^)]+)\)").unwrap());
static MD_BOLD_RE: Lazy<Regex> = Lazy::new(|| Regex::new(r"\*\*([^*]+)\*\*").unwrap());
static MD_CODE_RE: Lazy<Regex> = Lazy::new(|| Regex::new(r"`([^`]+)`").unwrap());
static BULLET_RE: Lazy<Regex> = Lazy::new(|| Regex::new(r"^[-*•]\s+").unwrap());

fn guided_ini_fields() -> Value {
    json!([
        {
            "group": "Runtime",
            "section": "vise",
            "key": "log_level",
            "title": "Log verbosity",
            "description": "Controls how much diagnostic output VISE writes to vise.log.",
            "kind": "select",
            "options": ["error", "warn", "info", "debug", "trace"],
            "default": "info"
        },
        {
            "group": "Runtime",
            "section": "vise",
            "key": "tick_hz",
            "title": "Fixed tick rate (Hz)",
            "description": "Script updates per second when game_tick is set to fixed.",
            "kind": "number",
            "min": 1,
            "max": 240,
            "default": "60"
        },
        {
            "group": "Runtime",
            "section": "vise",
            "key": "game_tick",
            "title": "Game tick cadence",
            "description": "Step scripts once per rendered frame or on a fixed timer.",
            "kind": "select",
            "options": ["frame", "fixed"],
            "default": "frame"
        },
        {
            "group": "Runtime",
            "section": "vise",
            "key": "check_updates",
            "title": "In-game update check",
            "description": "Notify inside the game when a newer VISE build is published.",
            "kind": "bool",
            "default": "true"
        },
        {
            "group": "In-Game",
            "section": "vise",
            "key": "enable_overlay",
            "title": "VISE overlay",
            "description": "Enable the in-game VISE overlay and HUD menu.",
            "kind": "bool",
            "default": "true"
        },
        {
            "group": "In-Game",
            "section": "vise",
            "key": "hide_cursor",
            "title": "Hide system cursor",
            "description": "Keep the Windows pointer hidden during active gameplay.",
            "kind": "bool",
            "default": "false"
        },
        {
            "group": "In-Game",
            "section": "vise",
            "key": "auto_skip_intro",
            "title": "Skip intro logos",
            "description": "Jump straight past opening splash screens on launch.",
            "kind": "bool",
            "default": "false"
        },
        {
            "group": "Luau Runtime",
            "section": "vise",
            "key": "enable_luau_watch",
            "title": "Hot-reload scripts",
            "description": "Automatically reload modified .luau scripts while the game runs.",
            "kind": "bool",
            "default": "true"
        },
        {
            "group": "Luau Runtime",
            "section": "luau",
            "key": "max_scripts",
            "title": "Max concurrent scripts",
            "description": "Upper limit on loaded Luau scripts per session.",
            "kind": "number",
            "min": 1,
            "max": 512,
            "default": "64"
        }
    ])
}

fn clean_runner_title(label: &str) -> (String, bool) {
    let is_default = SELECTED_SUFFIX_RE.is_match(label);
    let clean = SELECTED_SUFFIX_RE.replace(label, "").trim().to_string();
    if clean.is_empty() {
        (label.to_string(), is_default)
    } else {
        (clean, is_default)
    }
}

fn html_escape(src: &str) -> String {
    let mut out = String::with_capacity(src.len());
    for ch in src.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&#x27;"),
            _ => out.push(ch),
        }
    }
    out
}

fn strip_md_inline(text: &str) -> String {
    let s = MD_LINK_RE.replace_all(text, "$1");
    let s = MD_BOLD_RE.replace_all(&s, "$1");
    let s = MD_CODE_RE.replace_all(&s, "$1");
    s.trim().to_string()
}

pub fn extract_release_highlights(notes: &str, max_items: usize) -> Vec<String> {
    if notes.trim().is_empty() {
        return Vec::new();
    }
    let mut highlights = Vec::new();
    let mut in_code = false;
    for raw_line in notes.lines() {
        let line = raw_line.trim();
        if line.starts_with("```") {
            in_code = !in_code;
            continue;
        }
        if in_code || line.is_empty() {
            continue;
        }
        if line.starts_with('|')
            || line.starts_with('<')
            || line.starts_with("---")
            || line.starts_with('#')
        {
            continue;
        }
        if BULLET_RE.is_match(line) {
            let cleaned = strip_md_inline(&BULLET_RE.replace(line, ""));
            if cleaned.len() >= 4 {
                highlights.push(cleaned);
            }
        } else if highlights.is_empty()
            && line.len() >= 12
            && !line.to_ascii_lowercase().starts_with("sha256")
        {
            let cleaned = strip_md_inline(line);
            if !cleaned.is_empty() {
                highlights.push(cleaned);
            }
        }
        if highlights.len() >= max_items {
            break;
        }
    }
    highlights
}

pub fn render_release_notes_html(notes: &str) -> String {
    if notes.trim().is_empty() {
        return "<p class='rn-empty'>No release notes published for this tag.</p>".to_string();
    }
    let inline_fmt = |src: &str| -> String {
        let esc = html_escape(src);
        let esc = MD_HTTP_LINK_RE.replace_all(
            &esc,
            r#"<a href="$2" class="rn-link" data-external="$2">$1</a>"#,
        );
        let esc = MD_BOLD_RE.replace_all(&esc, "<strong>$1</strong>");
        let esc = MD_CODE_RE.replace_all(&esc, "<code>$1</code>");
        esc.into_owned()
    };

    let mut parts: Vec<String> = Vec::new();
    let mut in_list = false;
    let mut in_code = false;
    for raw_line in notes.lines() {
        let line = raw_line.trim();
        if line.starts_with("```") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            if !in_code {
                parts.push("<pre class='rn-code'><code>".into());
                in_code = true;
            } else {
                parts.push("</code></pre>".into());
                in_code = false;
            }
            continue;
        }
        if in_code {
            parts.push(format!("{}\n", html_escape(raw_line)));
            continue;
        }
        if line.is_empty() {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            continue;
        }
        if line.starts_with('|') {
            continue;
        }
        if let Some(rest) = line.strip_prefix("### ") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<h4>{}</h4>", inline_fmt(rest)));
        } else if let Some(rest) = line.strip_prefix("## ") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<h3>{}</h3>", inline_fmt(rest)));
        } else if let Some(rest) = line.strip_prefix("# ") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<h2>{}</h2>", inline_fmt(rest)));
        } else if BULLET_RE.is_match(line) {
            if !in_list {
                parts.push("<ul>".into());
                in_list = true;
            }
            let body = BULLET_RE.replace(line, "");
            parts.push(format!("<li>{}</li>", inline_fmt(&body)));
        } else if line.starts_with("---") {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push("<hr>".into());
        } else {
            if in_list {
                parts.push("</ul>".into());
                in_list = false;
            }
            parts.push(format!("<p>{}</p>", inline_fmt(line)));
        }
    }
    if in_list {
        parts.push("</ul>".into());
    }
    if in_code {
        parts.push("</code></pre>".into());
    }
    if parts.is_empty() {
        "<p class='rn-empty'>No release notes published.</p>".to_string()
    } else {
        parts.join("\n")
    }
}

struct BridgeState {
    env: Option<EnvMap>,
    settings_path: Option<PathBuf>,
    work_dir: PathBuf,
    hub_override: Option<String>,
    settings: ManagerSettings,
    installs: Vec<RunnerInstall>,
    active_id: Option<String>,
    release: Option<ReleaseInfo>,
    manager_release: Option<ManagerReleaseInfo>,
    manager_dismissed: bool,
    busy_count: usize,
    busy_label: String,
    activity: Vec<Value>,
    startup_slug: Option<String>,
    ui_ready: bool,
    app_handle: Option<AppHandle>,
}

#[derive(Clone)]
pub struct ManagerBridge {
    inner: Arc<Mutex<BridgeState>>,
}

impl ManagerBridge {
    pub fn new(
        env: Option<EnvMap>,
        settings_path: Option<PathBuf>,
        startup_slug: Option<String>,
    ) -> Self {
        let resolved_settings_path = settings_path.or_else(|| {
            env.as_ref()
                .map(|m| settings::default_settings_path(Some(m)))
        });
        let work_dir = settings::updates_work_dir(env.as_ref());
        let hub_override = env_value(env.as_ref(), "VISE_HUB_URL");
        let loaded = settings::load_settings(resolved_settings_path.as_deref(), env.as_ref());

        let bridge = Self {
            inner: Arc::new(Mutex::new(BridgeState {
                env,
                settings_path: resolved_settings_path,
                work_dir,
                hub_override,
                settings: loaded,
                installs: Vec::new(),
                active_id: None,
                release: None,
                manager_release: None,
                manager_dismissed: false,
                busy_count: 0,
                busy_label: String::new(),
                activity: Vec::new(),
                startup_slug,
                ui_ready: false,
                app_handle: None,
            })),
        };
        bridge.refresh_installs_sync(None);
        bridge
    }

    pub fn attach_app(&self, handle: AppHandle) {
        if let Ok(mut st) = self.inner.lock() {
            st.app_handle = Some(handle);
        }
    }

    pub fn auto_check_on_startup(&self) {
        let should = self
            .inner
            .lock()
            .map(|st| st.settings.auto_check_updates)
            .unwrap_or(true);
        if should {
            let _ = self.check_updates();
        }
    }

    fn emit(&self, event: &str, payload: Value) {
        let handle = self
            .inner
            .lock()
            .ok()
            .and_then(|st| st.app_handle.clone());
        if let Some(app) = handle {
            let _ = app.emit("vise-event", json!({ "event": event, "payload": payload }));
        }
    }

    fn log(&self, message: impl Into<String>, level: &str) {
        let msg = message.into();
        let entry = json!({
            "time": Local::now().format("%H:%M:%S").to_string(),
            "level": level,
            "message": msg,
        });
        if let Ok(mut st) = self.inner.lock() {
            st.activity.push(entry.clone());
            if st.activity.len() > MAX_ACTIVITY_ENTRIES {
                let drop_n = st.activity.len() - MAX_ACTIVITY_ENTRIES;
                st.activity.drain(0..drop_n);
            }
        }
        self.emit("activity", entry);
    }

    fn save_settings(&self) {
        let (s, p, env) = match self.inner.lock() {
            Ok(st) => (st.settings.clone(), st.settings_path.clone(), st.env.clone()),
            Err(_) => return,
        };
        let _ = settings::save_settings(&s, p.as_deref(), env.as_ref());
    }

    fn hub_url(&self) -> String {
        let raw = self
            .inner
            .lock()
            .map(|st| {
                st.hub_override
                    .clone()
                    .unwrap_or_else(|| st.settings.hub_url.clone())
            })
            .unwrap_or_else(|_| settings::DEFAULT_HUB_URL.to_string());
        hub::normalize_hub_url(&raw).unwrap_or_else(|_| settings::DEFAULT_HUB_URL.to_string())
    }

    fn work_dir(&self) -> PathBuf {
        self.inner
            .lock()
            .map(|st| st.work_dir.clone())
            .unwrap_or_else(|_| settings::updates_work_dir(None))
    }

    fn refresh_installs_sync(&self, preselect: Option<&Path>) {
        let (env, custom_paths, last_runner, current_active) = match self.inner.lock() {
            Ok(st) => (
                st.env.clone(),
                st.settings.custom_runners.clone(),
                st.settings.last_runner.clone(),
                st.active_id.clone(),
            ),
            Err(_) => return,
        };

        let mut detected = runners::detect_runners(env.as_ref());
        let saved_custom = runners::resolve_saved_custom_runners(&custom_paths, &detected);
        detected.extend(saved_custom);

        let mut next_active: Option<String> = None;
        if let Some(target_dir) = preselect {
            next_active = detected
                .iter()
                .find(|i| runners::same_path(&i.runner_dir, target_dir))
                .map(|i| i.id.clone());
        }
        if next_active.is_none() {
            if let Some(cur) = current_active {
                if detected.iter().any(|i| i.id == cur) {
                    next_active = Some(cur);
                }
            }
        }
        if next_active.is_none() && !last_runner.is_empty() {
            let last_p = PathBuf::from(&last_runner);
            next_active = detected
                .iter()
                .find(|i| runners::same_path(&i.runner_dir, &last_p))
                .map(|i| i.id.clone());
        }
        if next_active.is_none() {
            next_active = detected.first().map(|i| i.id.clone());
        }

        if let Ok(mut st) = self.inner.lock() {
            st.installs = detected;
            st.active_id = next_active;
        }
    }

    fn get_install(&self, runner_id: Option<&str>) -> Option<RunnerInstall> {
        let st = self.inner.lock().ok()?;
        let wanted = runner_id
            .filter(|s| !s.trim().is_empty())
            .map(|s| s.to_string())
            .or_else(|| st.active_id.clone());
        if let Some(id) = wanted {
            if let Some(found) = st.installs.iter().find(|i| i.id == id) {
                return Some(found.clone());
            }
        }
        st.installs.first().cloned()
    }

    fn run_bg<F>(&self, label: impl Into<String>, f: F)
    where
        F: FnOnce(ManagerBridge) + Send + 'static,
    {
        let label_s = label.into();
        {
            if let Ok(mut st) = self.inner.lock() {
                st.busy_count += 1;
                st.busy_label = label_s.clone();
            }
        }
        self.emit("busy", json!({ "busy": true, "label": label_s }));
        let me = self.clone();
        std::thread::spawn(move || {
            f(me.clone());
            let still_busy = {
                if let Ok(mut st) = me.inner.lock() {
                    st.busy_count = st.busy_count.saturating_sub(1);
                    if st.busy_count == 0 {
                        st.busy_label.clear();
                    }
                    (st.busy_count > 0, st.busy_label.clone())
                } else {
                    (false, String::new())
                }
            };
            me.emit("busy", json!({ "busy": still_busy.0, "label": still_busy.1 }));
            let state = me.get_state();
            me.emit("state", state);
        });
    }

    fn serialize_install(
        &self,
        install: &RunnerInstall,
        release: Option<&ReleaseInfo>,
        env: Option<&EnvMap>,
    ) -> Value {
        let bundle: InstalledBundle = runners::inspect_install(&install.runner_dir);
        let (title, is_default) = clean_runner_title(&install.label);
        let (needs_update, update_reason) = if let Some(rel) = release {
            let plan = updater::plan_update(install, &bundle, rel);
            (plan.needs_update, plan.reason)
        } else {
            (false, String::new())
        };

        let is_script_hook = updater::is_script_hook_install(install).is_some();
        let hook_dll_file = install.runner_dir.join("vise_kelvaroq_hook.dll");
        let has_hook_dll = hook_dll_file.is_file();
        let hook_dll_path = if has_hook_dll {
            hook_dll_file.to_string_lossy().to_string()
        } else {
            String::new()
        };
        let has_proxy_files = install.runner_dir.join("xinput1_4.dll").is_file()
            || install.runner_dir.join("xinput1_4.dll.off").is_file();
        let installed = bundle.version.is_some() || has_proxy_files || has_hook_dll;
        let plugins_all = mods::list_plugins(&install.runner_dir);
        let user_plugin_count = plugins_all
            .iter()
            .filter(|p| !is_core_plugin_name(&p.name))
            .count();
        let core_plugin_count = plugins_all.len().saturating_sub(user_plugin_count);
        let existing = mods::summarize_existing_mods(&install.runner_dir);
        let loose_asset_count = existing.grouped_loose_assets;
        let asset_count = existing.packages + loose_asset_count;
        let raw_asset_file_count =
            existing.models + existing.textures + existing.anims + existing.stream + existing.overrides;
        let is_native_mode = runners::is_native_mode_dir(&install.runner_dir);
        let has_exe = runners::find_launch_target(
            &install.runner_dir,
            install.runner_exe.as_deref(),
            install.launcher_dir.as_deref(),
            env,
        )
        .is_some();

        let (status, status_label) = if !installed {
            ("not_installed".to_string(), "Not installed".to_string())
        } else if needs_update {
            if let Some(rel) = release {
                (
                    "update_available".to_string(),
                    format!("Update to {}", rel.version),
                )
            } else {
                ("installed".to_string(), "Installed".to_string())
            }
        } else if bundle.version.is_some() {
            ("up_to_date".to_string(), "Up to date".to_string())
        } else {
            ("installed".to_string(), "Installed".to_string())
        };

        json!({
            "id": install.id,
            "launcher": install.launcher,
            "title": title,
            "raw_label": install.label,
            "is_default": is_default,
            "is_custom": install.is_custom,
            "is_native_mode": is_native_mode,
            "is_script_hook": is_script_hook,
            "hook_dll_path": hook_dll_path,
            "runner_dir": install.runner_dir.to_string_lossy(),
            "runner_exe": install.runner_exe.as_ref().map(|p| p.to_string_lossy().to_string()).unwrap_or_default(),
            "has_exe": has_exe,
            "installed": installed,
            "version": bundle.version.unwrap_or_default(),
            "abi": bundle.abi.unwrap_or_default(),
            "target_build": bundle.target_build.unwrap_or_else(|| "1.0.2.1".to_string()),
            "proxy_enabled": bundle.enabled,
            "has_proxy_files": has_proxy_files,
            "has_ini": bundle.has_ini,
            "has_log": bundle.has_log,
            "plugin_count": bundle.plugin_count,
            "disabled_plugin_count": bundle.disabled_plugin_count,
            "user_plugin_count": user_plugin_count,
            "core_plugin_count": core_plugin_count,
            "script_count": bundle.script_count,
            "disabled_script_count": bundle.disabled_script_count,
            "asset_count": asset_count,
            "loose_asset_count": loose_asset_count,
            "raw_asset_file_count": raw_asset_file_count,
            "model_count": existing.models,
            "texture_count": existing.textures,
            "package_count": existing.packages,
            "override_count": existing.overrides,
            "legacy_mods_asi_count": existing.legacy_mods_asi,
            "existing_mod_count": existing.grouped_total,
            "manifest_error": bundle.error.unwrap_or_default(),
            "needs_update": needs_update,
            "update_reason": update_reason,
            "status": status,
            "status_label": status_label,
        })
    }

    fn serialize_release(rel: Option<&ReleaseInfo>) -> Value {
        let Some(r) = rel else { return Value::Null };
        let published: String = r.published_at.chars().take(10).collect();
        json!({
            "tag": r.tag,
            "version": r.version,
            "name": if r.name.is_empty() { format!("VISE {}", r.tag) } else { r.name.clone() },
            "html_url": r.html_url,
            "published_at": published,
            "asset_name": r.asset_name,
            "asset_size": r.asset_size,
            "asset_size_label": if r.asset_size > 0 { format_size(r.asset_size) } else { String::new() },
            "highlights": extract_release_highlights(&r.notes, 5),
            "notes_html": render_release_notes_html(&r.notes),
        })
    }

    fn serialize_manager_release(
        mrel: Option<&ManagerReleaseInfo>,
        dismissed: bool,
    ) -> Value {
        let Some(m) = mrel else { return Value::Null };
        if dismissed || !self_update::is_manager_update_available(APP_VERSION, m) {
            return Value::Null;
        }
        json!({
            "tag": m.tag,
            "version": m.version,
            "asset_name": m.asset_name,
            "asset_size_label": if m.asset_size > 0 { format_size(m.asset_size) } else { String::new() },
            "html_url": m.html_url,
            "is_frozen": true,
        })
    }

    pub fn get_state(&self) -> Value {
        let (installs, active_id, release, mrel, dismissed, busy, busy_label, activity, settings_val, env) = {
            let st = self.inner.lock().unwrap();
            let mut s_val = serde_json::to_value(&st.settings).unwrap_or_else(|_| json!({}));
            let hurl = hub::normalize_hub_url(
                st.hub_override.as_deref().unwrap_or(&st.settings.hub_url),
            )
            .unwrap_or_else(|_| settings::DEFAULT_HUB_URL.to_string());
            if let Some(obj) = s_val.as_object_mut() {
                obj.insert("hub_url".into(), Value::String(hurl));
            }
            (
                st.installs.clone(),
                st.active_id.clone(),
                st.release.clone(),
                st.manager_release.clone(),
                st.manager_dismissed,
                st.busy_count > 0,
                st.busy_label.clone(),
                st.activity.clone(),
                s_val,
                st.env.clone(),
            )
        };

        let installs_data: Vec<Value> = installs
            .iter()
            .map(|inst| self.serialize_install(inst, release.as_ref(), env.as_ref()))
            .collect();
        let active = active_id.or_else(|| {
            installs_data
                .first()
                .and_then(|v| v.get("id").and_then(Value::as_str).map(|s| s.to_string()))
        });
        let update_count = installs_data
            .iter()
            .filter(|v| v.get("needs_update").and_then(Value::as_bool).unwrap_or(false))
            .count();

        let active_inst = active
            .as_deref()
            .and_then(|id| installs.iter().find(|i| i.id == id))
            .or_else(|| installs.first());
        let conflict_count = active_inst
            .and_then(|inst| presets::detect_enabled_conflicts(&inst.runner_dir).ok())
            .map(|v| v.len())
            .unwrap_or(0);

        json!({
            "app": {
                "name": APP_NAME,
                "version": APP_VERSION,
                "frozen": true,
                "protocol_registered": protocol::is_protocol_registered(),
            },
            "settings": settings_val,
            "installs": installs_data,
            "active_id": active,
            "update_count": update_count,
            "conflict_count": conflict_count,
            "release": Self::serialize_release(release.as_ref()),
            "manager_release": Self::serialize_manager_release(mrel.as_ref(), dismissed),
            "busy": busy,
            "busy_label": busy_label,
            "activity": activity,
        })
    }

    // -----------------------------------------------------------------------
    // Window Controls & OS Shell Helpers
    // -----------------------------------------------------------------------

    pub fn focus_window(&self) {
        let handle = self.inner.lock().ok().and_then(|s| s.app_handle.clone());
        if let Some(app) = handle {
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.unminimize();
                let _ = w.show();
                let _ = w.set_focus();
            }
        }
    }

    pub fn window_minimize(&self) -> Value {
        if let Some(app) = self.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.minimize();
            }
        }
        json!({ "ok": true })
    }

    pub fn window_toggle_maximize(&self) -> Value {
        if let Some(app) = self.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
            if let Some(w) = app.get_webview_window("main") {
                let is_max = w.is_maximized().unwrap_or(false);
                if is_max {
                    let _ = w.unmaximize();
                } else {
                    let _ = w.maximize();
                }
            }
        }
        json!({ "ok": true })
    }

    pub fn window_close(&self) -> Value {
        if let Some(app) = self.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
            if let Some(w) = app.get_webview_window("main") {
                let _ = w.close();
            }
        }
        json!({ "ok": true })
    }

    pub fn open_external_url(&self, url: &str) -> Value {
        let trimmed = url.trim();
        if !trimmed.starts_with("https://") && !trimmed.starts_with("http://") {
            return json!({ "ok": false, "error": "Only http(s) URLs can be opened." });
        }
        #[cfg(windows)]
        let res = Command::new("cmd")
            .args(["/c", "start", "", trimmed])
            .spawn();
        #[cfg(not(windows))]
        let res = Command::new("xdg-open").arg(trimmed).spawn();
        match res {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn open_path(&self, target_path: Option<&str>) -> Value {
        let target = match target_path.filter(|s| !s.trim().is_empty()) {
            Some(p) => PathBuf::from(p),
            None => match self.get_install(None) {
                Some(i) => i.runner_dir,
                None => return json!({ "ok": false, "error": "No runner selected." }),
            },
        };
        if !target.exists() {
            return json!({ "ok": false, "error": format!("Path does not exist: {}", target.display()) });
        }
        #[cfg(windows)]
        let res = Command::new("explorer").arg(&target).spawn();
        #[cfg(not(windows))]
        let res = Command::new("xdg-open").arg(&target).spawn();
        match res {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn reveal_file(&self, file_path: &str) -> Value {
        let path = PathBuf::from(file_path);
        if !path.exists() {
            return json!({ "ok": false, "error": format!("File not found: {}", path.display()) });
        }
        #[cfg(windows)]
        let res = Command::new("explorer")
            .arg("/select,")
            .arg(&path)
            .spawn();
        #[cfg(not(windows))]
        let res = Command::new("xdg-open")
            .arg(path.parent().unwrap_or(&path))
            .spawn();
        match res {
            Ok(_) => json!({ "ok": true }),
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    // -----------------------------------------------------------------------
    // Runners
    // -----------------------------------------------------------------------

    pub fn refresh_runners(&self) -> Value {
        self.refresh_installs_sync(None);
        let n = self.inner.lock().map(|s| s.installs.len()).unwrap_or(0);
        self.log(format!("Detected {} runner installation(s).", n), "info");
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn select_runner(&self, runner_id: &str) -> Value {
        {
            let mut st = self.inner.lock().unwrap();
            let Some(found) = st.installs.iter().find(|i| i.id == runner_id).cloned() else {
                return json!({ "ok": false, "error": format!("Runner not found: {}", runner_id) });
            };
            st.active_id = Some(found.id);
            st.settings.last_runner = found.runner_dir.to_string_lossy().to_string();
        }
        self.save_settings();
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn add_custom_runner_path(&self, folder_path: &str) -> Value {
        let install = match runners::add_custom_runner(Path::new(folder_path)) {
            Ok(i) => i,
            Err(e) => return json!({ "ok": false, "error": e.to_string() }),
        };
        let path_str = install.runner_dir.to_string_lossy().to_string();
        {
            let mut st = self.inner.lock().unwrap();
            if !st
                .settings
                .custom_runners
                .iter()
                .any(|p| runners::same_path(Path::new(p), &install.runner_dir))
            {
                st.settings.custom_runners.push(path_str.clone());
            }
            st.settings.last_runner = path_str;
        }
        self.save_settings();
        self.refresh_installs_sync(Some(&install.runner_dir));
        self.log(
            format!("Added custom runner folder: {}", install.runner_dir.display()),
            "info",
        );
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state, "runner_id": install.id })
    }

    pub fn add_custom_runner_dialog(&self) -> Value {
        let Some(folder) = rfd::FileDialog::new()
            .set_title("Select GTA VI Runner Folder")
            .pick_folder()
        else {
            return json!({ "ok": false, "cancelled": true });
        };
        self.add_custom_runner_path(&folder.to_string_lossy())
    }

    pub fn remove_custom_runner(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "Only custom runner folders can be removed." });
        };
        if !install.is_custom {
            return json!({ "ok": false, "error": "Only custom runner folders can be removed." });
        }
        {
            let mut st = self.inner.lock().unwrap();
            st.settings
                .custom_runners
                .retain(|p| !runners::same_path(Path::new(p), &install.runner_dir));
            if st.active_id.as_deref() == Some(install.id.as_str()) {
                st.active_id = None;
            }
        }
        self.save_settings();
        self.refresh_installs_sync(None);
        self.log(
            format!("Removed custom runner folder: {}", install.runner_dir.display()),
            "info",
        );
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn launch_runner(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let env = self.inner.lock().ok().and_then(|s| s.env.clone());
        match runners::launch_runner_process(
            &install.runner_dir,
            install.runner_exe.as_deref(),
            install.launcher_dir.as_deref(),
            env.as_ref(),
        ) {
            Ok(v) => {
                let exe = v.get("exe").and_then(Value::as_str).unwrap_or("runner");
                self.log(format!("Launched {}", exe), "info");
                v
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    // -----------------------------------------------------------------------
    // Updates & Self-Update
    // -----------------------------------------------------------------------

    pub fn check_updates(&self) -> Value {
        self.run_bg("Checking for updates", |me| {
            let hub_url = me.hub_url();
            me.log("Checking GitHub for latest VISE release...", "info");
            match updater::fetch_latest_release(Some(&hub_url)) {
                Ok(rel) => {
                    let ver = rel.version.clone();
                    if let Ok(mut st) = me.inner.lock() {
                        st.release = Some(rel);
                    }
                    me.log(format!("Latest VISE release: v{}", ver), "info");
                }
                Err(e) => {
                    let msg = e.to_string();
                    me.log(format!("Release check failed: {}", msg), "error");
                    me.emit(
                        "toast",
                        json!({ "tone": "error", "message": format!("Update check failed: {}", msg) }),
                    );
                }
            }
            match self_update::fetch_latest_manager_release(Some(&hub_url)) {
                Ok(Some(mrel)) => {
                    let ver = mrel.version.clone();
                    if let Ok(mut st) = me.inner.lock() {
                        st.manager_release = Some(mrel);
                    }
                    me.log(format!("VISE Manager v{} is available.", ver), "info");
                }
                Ok(None) => {}
                Err(e) => {
                    me.log(format!("Manager update check skipped: {}", e), "warn");
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn update_runner(&self, runner_id: Option<&str>, force: bool) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let mut running = updater::find_running_runner_processes(&install.runner_dir);
        if running.is_empty() && updater::is_script_hook_install(&install).is_some() {
            if let Some(ref ld) = install.launcher_dir {
                running = updater::find_running_runner_processes(ld);
            }
        }
        if !running.is_empty() {
            let msg = format!(
                "Close running runner ({}) before updating VISE.",
                running.join(", ")
            );
            self.log(&msg, "warn");
            return json!({ "ok": false, "error": msg });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.run_bg(format!("Updating {}", title), move |me| {
            let hub_url = me.hub_url();
            let mut release = me.inner.lock().ok().and_then(|s| s.release.clone());
            if release.is_none() {
                me.log("Fetching latest VISE release info...", "info");
                match updater::fetch_latest_release(Some(&hub_url)) {
                    Ok(r) => {
                        if let Ok(mut st) = me.inner.lock() {
                            st.release = Some(r.clone());
                        }
                        release = Some(r);
                    }
                    Err(e) => {
                        let msg = e.to_string();
                        me.log(format!("Update failed: {}", msg), "error");
                        me.emit("toast", json!({ "tone": "error", "message": msg }));
                        return;
                    }
                }
            }
            let rel = release.unwrap();
            let cur_bundle = runners::inspect_install(&install.runner_dir);
            let plan = updater::plan_update(&install, &cur_bundle, &rel);
            if !plan.needs_update && !force {
                let msg = format!("{} is already on VISE {}.", title, rel.version);
                me.log(&msg, "info");
                me.emit("toast", json!({ "tone": "info", "message": msg }));
                return;
            }
            let work_dir = me.work_dir();
            let cb_me = me.clone();
            let cb = move |line: &str| cb_me.log(line, "info");
            match updater::perform_update(&install, &rel, &work_dir, force, Some(&cb)) {
                Ok(res) if res.ok => {
                    let action = if force {
                        "Reinstalled"
                    } else if plan.current_version.is_none() {
                        "Installed"
                    } else {
                        "Updated"
                    };
                    let mut notes = Vec::new();
                    if !res.migrated_mods.is_empty() {
                        notes.push(format!("migrated {} mod item(s)", res.migrated_mods.len()));
                    }
                    if !res.parked_conflicts.is_empty() {
                        notes.push(format!("parked {} conflict(s)", res.parked_conflicts.len()));
                    }
                    if res.existing_summary.grouped_total > 0 && res.migrated_mods.is_empty() {
                        notes.push(format!(
                            "preserved {} existing mod/asset item(s)",
                            res.existing_summary.grouped_total
                        ));
                    }
                    let suffix = if notes.is_empty() {
                        String::new()
                    } else {
                        format!(" ({})", notes.join(", "))
                    };
                    let to_ver = res.to_version.unwrap_or_else(|| rel.version.clone());
                    let hook_host = updater::is_script_hook_install(&install);
                    let msg = if let Some(host) = hook_host {
                        let tab_hint = if host == "Coroq" {
                            "add vise_kelvaroq_hook.dll in Coroq's Mods tab (Add a mod...)"
                        } else {
                            "add vise_kelvaroq_hook.dll in Kelvaroq's Mods tab (Add a script hook.)"
                        };
                        format!("{} VISE {} for {} — {}.", action, to_ver, host, tab_hint)
                    } else {
                        format!("{} VISE {} in {}{}.", action, to_ver, title, suffix)
                    };
                    me.log(&msg, "success");
                    me.emit("toast", json!({ "tone": "success", "message": msg }));
                    if hook_host.is_some() && plan.current_version.is_none() {
                        let has_ui = me
                            .inner
                            .lock()
                            .ok()
                            .and_then(|s| s.app_handle.as_ref().map(|_| ()))
                            .is_some();
                        let hook_path = install.runner_dir.join("vise_kelvaroq_hook.dll");
                        if has_ui && hook_path.is_file() {
                            let _ = me.reveal_file(&hook_path.to_string_lossy());
                        }
                    }
                }
                Ok(res) => {
                    let err = res.error.unwrap_or_else(|| "Update failed.".to_string());
                    me.log(format!("Update failed: {}", err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                }
                Err(e) => {
                    let err = e.to_string();
                    me.log(format!("Update failed: {}", err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn update_all_runners(&self) -> Value {
        let installs = self
            .inner
            .lock()
            .map(|s| s.installs.clone())
            .unwrap_or_default();
        if installs.is_empty() {
            return json!({ "ok": false, "error": "No runner installations detected." });
        }
        self.run_bg("Updating all installations", move |me| {
            let hub_url = me.hub_url();
            let mut release = me.inner.lock().ok().and_then(|s| s.release.clone());
            if release.is_none() {
                match updater::fetch_latest_release(Some(&hub_url)) {
                    Ok(r) => {
                        if let Ok(mut st) = me.inner.lock() {
                            st.release = Some(r.clone());
                        }
                        release = Some(r);
                    }
                    Err(e) => {
                        let err = e.to_string();
                        me.log(format!("Update All failed: {}", err), "error");
                        me.emit("toast", json!({ "tone": "error", "message": err }));
                        return;
                    }
                }
            }
            let rel = release.unwrap();
            let work_dir = me.work_dir();
            let mut updated = 0usize;
            let mut failed = 0usize;
            for inst in installs {
                let b = runners::inspect_install(&inst.runner_dir);
                let plan = updater::plan_update(&inst, &b, &rel);
                if !plan.needs_update {
                    continue;
                }
                let cb_me = me.clone();
                let cb = move |line: &str| cb_me.log(line, "info");
                match updater::perform_update(&inst, &rel, &work_dir, false, Some(&cb)) {
                    Ok(r) if r.ok => updated += 1,
                    Ok(r) => {
                        failed += 1;
                        me.log(
                            format!("{}: {}", inst.label, r.error.unwrap_or_default()),
                            "error",
                        );
                    }
                    Err(e) => {
                        failed += 1;
                        me.log(format!("{}: {}", inst.label, e), "error");
                    }
                }
            }
            if updated > 0 && failed == 0 {
                let msg = format!("Updated {} installation(s) to VISE {}.", updated, rel.version);
                me.log(&msg, "success");
                me.emit("toast", json!({ "tone": "success", "message": msg }));
            } else if failed > 0 {
                let msg = format!("Updated {}, {} failed. Check Activity for details.", updated, failed);
                me.log(&msg, "warn");
                me.emit("toast", json!({ "tone": "warn", "message": msg }));
            } else {
                let msg = format!("All installations are already on VISE {}.", rel.version);
                me.log(&msg, "info");
                me.emit("toast", json!({ "tone": "info", "message": msg }));
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn uninstall_runner(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let mut running = updater::find_running_runner_processes(&install.runner_dir);
        if running.is_empty() && updater::is_script_hook_install(&install).is_some() {
            if let Some(ref ld) = install.launcher_dir {
                running = updater::find_running_runner_processes(ld);
            }
        }
        if !running.is_empty() {
            let msg = format!(
                "Close running runner ({}) before uninstalling VISE.",
                running.join(", ")
            );
            self.log(&msg, "warn");
            return json!({ "ok": false, "error": msg });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.run_bg("Uninstalling VISE", move |me| {
            let work_dir = me.work_dir();
            match updater::uninstall_vise(&install.runner_dir, &work_dir) {
                Ok(_) => {
                    let msg = format!("Uninstalled VISE from {} (mods & config preserved).", title);
                    me.log(&msg, "success");
                    me.emit("toast", json!({ "tone": "success", "message": msg }));
                }
                Err(e) => {
                    let err = e.to_string();
                    me.log(format!("Uninstall failed: {}", err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    pub fn dismiss_manager_update(&self) -> Value {
        if let Ok(mut st) = self.inner.lock() {
            st.manager_dismissed = true;
        }
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn apply_manager_update(&self) -> Value {
        let Some(mrel) = self.inner.lock().ok().and_then(|s| s.manager_release.clone()) else {
            return json!({ "ok": false, "error": "No Manager update available." });
        };
        let ver = mrel.version.clone();
        self.run_bg(format!("Updating VISE Manager to v{}", ver), move |me| {
            let work_dir = me.work_dir();
            match self_update::stage_manager_update(&mrel, &work_dir) {
                Ok(staged) => {
                    me.log(format!("Staged VISE Manager v{}. Relaunching...", ver), "success");
                    if let Err(e) = self_update::launch_self_update_helper(&staged) {
                        let err = e.to_string();
                        me.log(format!("Manager update launch failed: {}", err), "error");
                        me.emit("toast", json!({ "tone": "error", "message": err }));
                        return;
                    }
                    if let Some(app) = me.inner.lock().ok().and_then(|s| s.app_handle.clone()) {
                        app.exit(0);
                    }
                }
                Err(e) => {
                    let err = e.to_string();
                    me.log(format!("Manager update failed: {}", err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                }
            }
        });
        json!({ "ok": true, "started": true })
    }

    // -----------------------------------------------------------------------
    // Proxy & Mods
    // -----------------------------------------------------------------------

    pub fn set_proxy_enabled(&self, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::set_proxy_enabled(&install.runner_dir, enabled) {
            Ok(active) => {
                let (title, _) = clean_runner_title(&install.label);
                self.log(
                    format!(
                        "VISE proxy {} for {}.",
                        if active { "enabled" } else { "disabled" },
                        title
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({ "ok": true, "enabled": active, "state": state })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn get_mods(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": true, "plugins": [], "scripts": [], "assets": [], "runner_dir": "" });
        };
        let plugins: Vec<Value> = mods::list_plugins(&install.runner_dir)
            .into_iter()
            .map(|p| {
                json!({
                    "name": p.name,
                    "kind": "plugin",
                    "is_core": is_core_plugin_name(&p.name),
                    "enabled": p.enabled,
                    "size": p.size,
                    "size_label": format_size(p.size),
                    "path": p.path.to_string_lossy(),
                })
            })
            .collect();
        let scripts: Vec<Value> = mods::list_scripts(&install.runner_dir)
            .into_iter()
            .map(|s| {
                json!({
                    "name": s.name,
                    "kind": "script",
                    "enabled": s.enabled,
                    "size": s.size,
                    "size_label": format_size(s.size),
                    "path": s.path.to_string_lossy(),
                    "relative": s.relative,
                })
            })
            .collect();
        let assets: Vec<Value> = mods::list_assets(&install.runner_dir)
            .into_iter()
            .map(|a| {
                let mut obj = Map::new();
                obj.insert("name".into(), json!(a.name));
                obj.insert("kind".into(), json!("asset"));
                obj.insert("category".into(), json!(a.category));
                obj.insert("enabled".into(), json!(a.enabled));
                obj.insert("size".into(), json!(a.size));
                obj.insert("size_label".into(), json!(format_size(a.size)));
                obj.insert("path".into(), json!(a.path.to_string_lossy()));
                obj.insert("relative".into(), json!(a.relative));
                obj.insert("detail".into(), json!(a.detail));
                obj.insert("toggleable".into(), json!(a.toggleable));
                if a.category == "package" {
                    let contents = mods::inspect_package_contents(&a.path, a.enabled);
                    obj.insert("contents".into(), contents);
                }
                Value::Object(obj)
            })
            .collect();

        json!({
            "ok": true,
            "runner_id": install.id,
            "runner_dir": install.runner_dir.to_string_lossy(),
            "plugins": plugins,
            "scripts": scripts,
            "assets": assets,
        })
    }

    pub fn toggle_asset(
        &self,
        category: &str,
        relative: &str,
        enabled: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_asset(&install.runner_dir, category, relative, enabled) {
            Ok(item) => {
                self.log(
                    format!(
                        "{} {} {}.",
                        item.category,
                        item.name,
                        if item.enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": item.enabled,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_asset_group(
        &self,
        items: &Value,
        enabled: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let Some(arr) = items.as_array() else {
            return json!({ "ok": false, "error": "No assets provided for group toggle." });
        };
        let mut pairs = Vec::with_capacity(arr.len());
        for raw in arr {
            if let Some(tuple) = raw.as_array() {
                if tuple.len() == 2 {
                    let c = tuple[0].as_str().unwrap_or_default().to_string();
                    let r = tuple[1].as_str().unwrap_or_default().to_string();
                    pairs.push((c, r));
                    continue;
                }
            }
            if let Some(obj) = raw.as_object() {
                if let (Some(c), Some(r)) = (
                    obj.get("category").and_then(Value::as_str),
                    obj.get("relative").and_then(Value::as_str),
                ) {
                    pairs.push((c.to_string(), r.to_string()));
                    continue;
                }
            }
            return json!({ "ok": false, "error": "Invalid asset item in group toggle." });
        }
        match mods::toggle_asset_group(&install.runner_dir, &pairs, enabled) {
            Ok(count) => {
                self.log(
                    format!(
                        "{} {} asset(s).",
                        if enabled { "Enabled" } else { "Disabled" },
                        count
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": enabled,
                    "count": count,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_package_subitem(
        &self,
        pkg_id: &str,
        sub_category: &str,
        sub_relative: &str,
        enabled: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_package_subitem(
            &install.runner_dir,
            pkg_id,
            sub_category,
            sub_relative,
            enabled,
        ) {
            Ok(sub) => {
                let is_on = sub.get("enabled").and_then(Value::as_bool).unwrap_or(enabled);
                self.log(
                    format!(
                        "Package {} {}/{} {}.",
                        pkg_id,
                        sub_category,
                        sub_relative,
                        if is_on { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": is_on,
                    "item": sub,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_plugin(&self, name: &str, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_plugin(&install.runner_dir, name, enabled) {
            Ok(item) => {
                self.log(
                    format!(
                        "Plugin {} {}.",
                        item.name,
                        if item.enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": item.enabled,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn toggle_script(&self, name: &str, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match mods::toggle_script(&install.runner_dir, name, enabled) {
            Ok(item) => {
                self.log(
                    format!(
                        "Script {} {}.",
                        item.name,
                        if item.enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "enabled": item.enabled,
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn install_mod_path(
        &self,
        source_path: &str,
        overwrite: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let src = Path::new(source_path);
        match mods::install_mod_file(&install.runner_dir, src, overwrite, None) {
            Ok((installed, skipped)) => {
                let skip_note = if skipped.is_empty() {
                    String::new()
                } else {
                    format!(" ({} non-runtime skipped)", skipped.len())
                };
                let fname = src
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or(source_path);
                self.log(
                    format!(
                        "Installed {} mod file(s) from {}{}.",
                        installed.len(),
                        fname,
                        skip_note
                    ),
                    "success",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "installed": installed,
                    "skipped_files": skipped,
                    "skipped_count": skipped.len(),
                    "mods": self.get_mods(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn install_mod_upload(
        &self,
        filename: &str,
        content_b64: &str,
        overwrite: bool,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let safe_name = Path::new(filename)
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("");
        if safe_name.is_empty() || safe_name == "." || safe_name == ".." {
            return json!({ "ok": false, "error": "Invalid dropped filename." });
        }
        let Ok(raw) = base64::engine::general_purpose::STANDARD.decode(content_b64) else {
            return json!({ "ok": false, "error": "Could not decode dropped file data." });
        };
        if raw.len() > MAX_UPLOAD_BYTES {
            return json!({ "ok": false, "error": "Dropped file exceeds 256 MB limit." });
        }
        let upload_root = self.work_dir().join("uploads");
        let _ = fs::create_dir_all(&upload_root);
        let Ok(tmp) = tempfile::tempdir_in(&upload_root) else {
            return json!({ "ok": false, "error": "Failed to stage upload directory." });
        };
        let staged = tmp.path().join(safe_name);
        if let Err(e) = fs::write(&staged, &raw) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        self.install_mod_path(&staged.to_string_lossy(), overwrite, Some(&install.id))
    }

    pub fn browse_and_install_mod(&self, runner_id: Option<&str>) -> Value {
        let Some(files) = rfd::FileDialog::new()
            .set_title("Install VISE Mods")
            .add_filter(
                "VISE Mods",
                &[
                    "asi", "luau", "dgtex", "json", "zip", "vmod", "zft", "zdr", "ztd", "zcd",
                    "zdd", "zbn", "zmap", "ztyp", "zmt",
                ],
            )
            .add_filter("All Files", &["*"])
            .pick_files()
        else {
            return json!({ "ok": false, "cancelled": true });
        };
        let mut all_installed: Vec<Value> = Vec::new();
        let mut all_skipped: Vec<Value> = Vec::new();
        let mut errors: Vec<String> = Vec::new();
        for p in files {
            let res = self.install_mod_path(&p.to_string_lossy(), true, runner_id);
            if res.get("ok").and_then(Value::as_bool).unwrap_or(false) {
                if let Some(a) = res.get("installed").and_then(Value::as_array) {
                    all_installed.extend(a.iter().cloned());
                }
                if let Some(a) = res.get("skipped_files").and_then(Value::as_array) {
                    all_skipped.extend(a.iter().cloned());
                }
            } else {
                let name = p
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or("file");
                let err = res
                    .get("error")
                    .and_then(Value::as_str)
                    .unwrap_or("Install failed");
                errors.push(format!("{}: {}", name, err));
            }
        }
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({
            "ok": errors.is_empty(),
            "installed": all_installed,
            "skipped_files": all_skipped,
            "skipped_count": all_skipped.len(),
            "errors": errors,
            "mods": self.get_mods(runner_id),
            "state": state,
        })
    }

    // -----------------------------------------------------------------------
    // Deep Links & VISE Mod Hub (vise.website)
    // -----------------------------------------------------------------------

    pub fn take_startup_slug(&self) -> Value {
        let mut st = self.inner.lock().unwrap();
        st.ui_ready = true;
        let slug = st.startup_slug.take();
        json!({ "slug": slug })
    }

    pub fn handle_deep_link(&self, slug: &str) {
        let Ok(clean) = hub::validate_slug(slug) else {
            return;
        };
        let ready = {
            let mut st = self.inner.lock().unwrap();
            if !st.ui_ready {
                st.startup_slug = Some(clean.clone());
            }
            st.ui_ready
        };
        self.focus_window();
        if ready {
            self.emit("deep_link", json!({ "slug": clean }));
        }
    }

    pub fn register_protocol(&self) -> Value {
        match protocol::register_vise_protocol(None) {
            Ok(_) => {
                let state = self.get_state();
                self.emit("state", state);
                json!({ "ok": true })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn get_hub_mod(&self, slug: &str) -> Value {
        let hub_url = self.hub_url();
        let mut item = match hub::fetch_hub_mod(&hub_url, slug) {
            Ok(v) => v,
            Err(e) => return json!({ "ok": false, "error": e.to_string() }),
        };
        let ledger = self
            .get_install(None)
            .map(|r| hub::load_installed_hub_mods(&r.runner_dir))
            .unwrap_or_default();
        let record = ledger.get(slug);
        if let Some(obj) = item.as_object_mut() {
            obj.insert("installed".into(), json!(record.is_some()));
            let has_upd = record.map(|rec| hub::changed(rec, &Value::Object(obj.clone()))).unwrap_or(false);
            obj.insert("update_available".into(), json!(has_upd));
        }
        json!({ "ok": true, "item": item })
    }

    pub fn check_hub_updates(&self) -> Value {
        let hub_url = self.hub_url();
        let ledger = self
            .get_install(None)
            .map(|r| hub::load_installed_hub_mods(&r.runner_dir))
            .unwrap_or_default();
        let installed_list: Vec<Value> = ledger
            .values()
            .filter_map(|v| serde_json::to_value(v).ok())
            .collect();
        match hub::check_updates_for_ledger(&hub_url, &ledger) {
            Ok(updates) => json!({ "ok": true, "updates": updates, "installed": installed_list }),
            Err(e) => json!({
                "ok": false,
                "installed": installed_list,
                "error": e.to_string(),
            }),
        }
    }

    pub fn uninstall_hub_mod(&self, slug: &str, runner_id: Option<&str>) -> Value {
        let Some(runner) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "Select an installation first." });
        };
        if let Some(rid) = runner_id.filter(|s| !s.is_empty()) {
            if runner.id != rid {
                return json!({ "ok": false, "error": "Select an installation first." });
            }
        }
        match hub::uninstall_hub_mod(&runner.runner_dir, slug) {
            Ok(_) => {
                let state = self.get_state();
                self.emit("state", state);
                json!({ "ok": true })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn browse_hub_mods(
        &self,
        query: &str,
        category: &str,
        mod_type: &str,
        sort: &str,
        page: u32,
        limit: u32,
        runner_id: Option<&str>,
    ) -> Value {
        let hub_url = self.hub_url();
        let ledger = self
            .get_install(runner_id)
            .map(|r| hub::load_installed_hub_mods(&r.runner_dir))
            .unwrap_or_default();
        let mut catalog = match hub::fetch_hub_catalog(
            &hub_url, query, category, mod_type, sort, page, limit,
        ) {
            Ok(c) => c,
            Err(e) => {
                return json!({
                    "ok": false,
                    "hub_url": hub_url,
                    "error": e.to_string(),
                    "items": [],
                    "page": 1,
                    "pages": 1,
                    "total": 0,
                });
            }
        };
        if let Some(items) = catalog.get_mut("items").and_then(Value::as_array_mut) {
            for item in items.iter_mut() {
                let slug = item
                    .get("slug")
                    .and_then(Value::as_str)
                    .unwrap_or("")
                    .to_string();
                let record = ledger.get(&slug);
                let has_upd = record.map(|r| hub::changed(r, item)).unwrap_or(false);
                if let Some(obj) = item.as_object_mut() {
                    obj.insert("installed".into(), json!(record.is_some()));
                    obj.insert("update_available".into(), json!(has_upd));
                }
            }
        }
        if let Some(obj) = catalog.as_object_mut() {
            obj.insert("ok".into(), json!(true));
        }
        catalog
    }

    pub fn install_hub_mod(
        &self,
        slug: String,
        download_url: String,
        expected_sha256: String,
        file_name: String,
        runner_id: Option<String>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id.as_deref()) else {
            return json!({ "ok": false, "error": "Select a GTA VI installation first." });
        };
        if let Some(rid) = runner_id.as_deref().filter(|s| !s.is_empty()) {
            if install.id != rid {
                return json!({ "ok": false, "error": "Select a GTA VI installation first." });
            }
        }
        let slug_ret = slug.clone();
        self.run_bg(format!("Installing {}", slug), move |me| {
            let base = me.hub_url();
            let res: Result<hub::HubInstalledEntry, String> = (|| {
                let item = hub::fetch_hub_mod(&base, &slug).map_err(|e| e.to_string())?;
                let item_dl = item
                    .get("download_url")
                    .and_then(Value::as_str)
                    .unwrap_or("");
                let item_fn = item
                    .get("file_name")
                    .and_then(Value::as_str)
                    .unwrap_or("");
                let item_sha = item
                    .get("sha256")
                    .and_then(Value::as_str)
                    .unwrap_or("");
                if (!download_url.is_empty() && download_url != item_dl)
                    || (!file_name.is_empty() && file_name != item_fn)
                    || (!expected_sha256.is_empty()
                        && !item_sha.is_empty()
                        && !expected_sha256.eq_ignore_ascii_case(item_sha))
                {
                    return Err("Mod details changed. Refresh the Hub and try again.".into());
                }
                let tmp = tempfile::tempdir().map_err(|e| e.to_string())?;
                let staged = tmp.path().join("package");
                let pin_sha = if !item_sha.is_empty() {
                    item_sha
                } else {
                    expected_sha256.as_str()
                };
                hub::download_and_verify_mod(
                    item_dl,
                    (!pin_sha.is_empty()).then_some(pin_sha),
                    &staged,
                    hub::MAX_HUB_MOD_BYTES,
                    300,
                )
                .map_err(|e| e.to_string())?;
                hub::install_hub_package(&install.runner_dir, &item, &staged)
                    .map_err(|e| e.to_string())
            })();

            match res {
                Ok(record) => {
                    let fc = record.files.len();
                    let sc = record.skipped_files.len();
                    let unit = if fc == 1 { "file" } else { "files" };
                    let detail = if sc > 0 {
                        format!("{} {}, {} skipped", fc, unit, sc)
                    } else {
                        format!("{} {}", fc, unit)
                    };
                    let msg = format!("Installed {} ({})", record.title, detail);
                    me.log(&msg, "success");
                    me.emit("toast", json!({ "tone": "success", "message": msg }));
                    let rec_val = serde_json::to_value(&record).unwrap_or_else(|_| json!({ "slug": slug }));
                    me.emit("hub_installed", rec_val);
                }
                Err(err) => {
                    me.log(format!("Failed to install {}: {}", slug, err), "error");
                    me.emit("toast", json!({ "tone": "error", "message": err }));
                    me.emit("hub_install_failed", json!({ "slug": slug, "error": err }));
                }
            }
        });
        json!({ "ok": true, "started": true, "slug": slug_ret })
    }

    // -----------------------------------------------------------------------
    // Presets, Config, Preferences, Logs & Support Bundle
    // -----------------------------------------------------------------------

    pub fn get_presets(&self, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": true, "presets": [], "conflicts": [], "mods_dir": "" });
        };
        let mods_root = install.runner_dir.join("mods");
        let items = presets::list_presets(&install.runner_dir).unwrap_or_default();
        let conflicts = presets::detect_enabled_conflicts(&install.runner_dir).unwrap_or_default();
        json!({
            "ok": true,
            "runner_id": install.id,
            "mods_dir": mods_root.to_string_lossy(),
            "presets": items.into_iter().map(|p| json!({
                "id": p.id,
                "title": p.title,
                "description": p.description,
                "group": p.group,
                "enabled": p.enabled,
                "default_enabled": p.default_enabled,
                "patch_count": p.patches.len(),
                "patches": p.patches,
                "missing_patches": p.missing_patches,
                "relative_dir": p.relative_dir,
            })).collect::<Vec<_>>(),
            "conflicts": conflicts,
        })
    }

    pub fn toggle_preset(&self, preset_id: &str, enabled: bool, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        match presets::toggle_preset(&install.runner_dir, preset_id, enabled) {
            Ok(_) => {
                self.log(
                    format!(
                        "Preset {} {}.",
                        preset_id,
                        if enabled { "enabled" } else { "disabled" }
                    ),
                    "info",
                );
                let state = self.get_state();
                self.emit("state", state.clone());
                json!({
                    "ok": true,
                    "data": self.get_presets(Some(&install.id)),
                    "state": state,
                })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn get_config(&self, runner_id: Option<&str>) -> Value {
        let fields = guided_ini_fields();
        let Some(install) = self.get_install(runner_id) else {
            return json!({
                "ok": true,
                "has_runner": false,
                "path": "",
                "exists": false,
                "raw": "",
                "fields": fields,
                "values": {},
            });
        };
        let ini_path = install.runner_dir.join("vise.ini");
        let exists = ini_path.is_file();
        let raw = if exists {
            match fs::read_to_string(&ini_path) {
                Ok(s) => s,
                Err(e) => return json!({ "ok": false, "error": e.to_string() }),
            }
        } else {
            String::new()
        };
        let doc = ini_edit::IniDocument::parse(&raw);
        let mut values = Map::new();
        if let Some(arr) = fields.as_array() {
            for f in arr {
                let sec = f.get("section").and_then(Value::as_str).unwrap_or("vise");
                let key = f.get("key").and_then(Value::as_str).unwrap_or("");
                let def = f.get("default").and_then(Value::as_str).unwrap_or("");
                let val = doc.get(sec, key).unwrap_or_else(|| def.to_string());
                values.insert(format!("{}.{}", sec, key), Value::String(val));
            }
        }
        json!({
            "ok": true,
            "has_runner": true,
            "runner_id": install.id,
            "path": ini_path.to_string_lossy(),
            "exists": exists,
            "raw": raw.trim_start_matches('\u{FEFF}'),
            "fields": fields,
            "values": values,
        })
    }

    pub fn save_config_guided(&self, values: &Value, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let Some(map) = values.as_object() else {
            return json!({ "ok": false, "error": "Invalid config values." });
        };
        let ini_path = install.runner_dir.join("vise.ini");
        let raw = if ini_path.is_file() {
            fs::read_to_string(&ini_path).unwrap_or_default()
        } else {
            String::new()
        };
        let mut doc = ini_edit::IniDocument::parse(&raw);
        let fields = guided_ini_fields();
        if let Some(arr) = fields.as_array() {
            for f in arr {
                let sec = f.get("section").and_then(Value::as_str).unwrap_or("vise");
                let key = f.get("key").and_then(Value::as_str).unwrap_or("");
                let def = f.get("default").and_then(Value::as_str).unwrap_or("");
                let kind = f.get("kind").and_then(Value::as_str).unwrap_or("");
                let compound = format!("{}.{}", sec, key);
                let Some(val) = map.get(&compound) else {
                    continue;
                };
                let str_val = if kind == "bool" {
                    let b = match val {
                        Value::Bool(b) => *b,
                        Value::String(s) => !matches!(
                            s.trim().to_ascii_lowercase().as_str(),
                            "" | "false" | "0" | "no" | "off"
                        ),
                        Value::Number(n) => n.as_i64().unwrap_or(0) != 0,
                        _ => false,
                    };
                    if b { "true".to_string() } else { "false".to_string() }
                } else {
                    match val {
                        Value::String(s) => s.trim().to_string(),
                        other => other.to_string(),
                    }
                };
                let existing = doc.get(sec, key);
                if existing.is_none() && str_val == def {
                    continue;
                }
                if existing.as_deref() != Some(str_val.as_str()) {
                    if let Err(e) = doc.set(sec, key, &str_val) {
                        return json!({ "ok": false, "error": e.to_string() });
                    }
                }
            }
        }
        if let Err(e) = doc.save(&ini_path) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.log(format!("Saved vise.ini for {}.", title), "success");
        json!({ "ok": true, "config": self.get_config(Some(&install.id)) })
    }

    pub fn save_config_raw(&self, raw_text: &str, runner_id: Option<&str>) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let ini_path = install.runner_dir.join("vise.ini");
        let existing = if ini_path.is_file() {
            fs::read_to_string(&ini_path).unwrap_or_default()
        } else {
            String::new()
        };
        let prefix = if existing.starts_with('\u{FEFF}') && !raw_text.starts_with('\u{FEFF}') {
            "\u{FEFF}"
        } else {
            ""
        };
        let full = format!("{}{}", prefix, raw_text);
        let doc = ini_edit::IniDocument::parse(&full);
        if let Err(e) = doc.save(&ini_path) {
            return json!({ "ok": false, "error": e.to_string() });
        }
        let (title, _) = clean_runner_title(&install.label);
        self.log(format!("Saved raw vise.ini for {}.", title), "success");
        json!({ "ok": true, "config": self.get_config(Some(&install.id)) })
    }

    pub fn update_preferences(&self, prefs: &Value) -> Value {
        let Some(map) = prefs.as_object() else {
            return json!({ "ok": false, "error": "Invalid preferences." });
        };
        {
            let mut st = self.inner.lock().unwrap();
            if let Some(theme) = map.get("theme").and_then(Value::as_str) {
                st.settings.theme = settings::normalize_theme(theme);
            }
            if let Some(auto) = map.get("auto_check_updates").and_then(Value::as_bool) {
                st.settings.auto_check_updates = auto;
            }
            if let Some(hurl) = map.get("hub_url").and_then(Value::as_str) {
                match hub::normalize_hub_url(hurl) {
                    Ok(clean) => st.settings.hub_url = clean,
                    Err(e) => return json!({ "ok": false, "error": e.to_string() }),
                }
            }
        }
        self.save_settings();
        let state = self.get_state();
        self.emit("state", state.clone());
        json!({ "ok": true, "state": state })
    }

    pub fn open_settings_folder(&self) -> Value {
        let dir = {
            let st = self.inner.lock().unwrap();
            st.settings_path
                .clone()
                .unwrap_or_else(|| settings::default_settings_path(st.env.as_ref()))
                .parent()
                .map(Path::to_path_buf)
                .unwrap_or_else(|| PathBuf::from("."))
        };
        let _ = fs::create_dir_all(&dir);
        self.open_path(Some(&dir.to_string_lossy()))
    }

    pub fn get_logs(&self, runner_id: Option<&str>, max_lines: usize) -> Value {
        let empty_summary = json!({
            "total": 0, "ERROR": 0, "WARN": 0, "INFO": 0, "DEBUG": 0, "TRACE": 0, "OTHER": 0
        });
        let Some(install) = self.get_install(runner_id) else {
            return json!({
                "ok": true, "exists": false, "path": "", "lines": [], "summary": empty_summary
            });
        };
        let log_path = install.runner_dir.join("vise.log");
        if !log_path.is_file() {
            return json!({
                "ok": true,
                "runner_id": install.id,
                "exists": false,
                "path": log_path.to_string_lossy(),
                "lines": [],
                "summary": empty_summary,
            });
        }
        let parsed = match log_tail::read_log_tail(&log_path, max_lines) {
            Ok(v) => v,
            Err(e) => return json!({ "ok": false, "error": e.to_string() }),
        };
        let summary = log_tail::summarize_log(&parsed);
        json!({
            "ok": true,
            "runner_id": install.id,
            "exists": true,
            "path": log_path.to_string_lossy(),
            "lines": parsed,
            "summary": summary,
        })
    }

    pub fn export_support_bundle(
        &self,
        dest_path: Option<&str>,
        runner_id: Option<&str>,
    ) -> Value {
        let Some(install) = self.get_install(runner_id) else {
            return json!({ "ok": false, "error": "No runner selected." });
        };
        let target = match dest_path.filter(|s| !s.trim().is_empty()) {
            Some(p) => PathBuf::from(p),
            None => {
                let default_name = bundle::default_report_name(&install.runner_dir);
                let mut dlg = rfd::FileDialog::new()
                    .set_title("Export Sanitized Support Bundle")
                    .set_file_name(&default_name)
                    .add_filter("ZIP Archives", &["zip"]);
                if let Ok(st) = self.inner.lock() {
                    if !st.settings.export_dir.is_empty() {
                        let d = PathBuf::from(&st.settings.export_dir);
                        if d.is_dir() {
                            dlg = dlg.set_directory(d);
                        }
                    }
                }
                let Some(chosen) = dlg.save_file() else {
                    return json!({ "ok": false, "cancelled": true });
                };
                chosen
            }
        };
        let (title, _) = clean_runner_title(&install.label);
        match bundle::export_support_bundle(&install.runner_dir, &target, APP_VERSION, &title) {
            Ok(info) => {
                let exported_path = info
                    .get("path")
                    .and_then(Value::as_str)
                    .map(PathBuf::from)
                    .unwrap_or(target);
                if let Some(parent) = exported_path.parent() {
                    if let Ok(mut st) = self.inner.lock() {
                        st.settings.export_dir = parent.to_string_lossy().to_string();
                    }
                    self.save_settings();
                }
                let fname = exported_path
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or("support-bundle.zip")
                    .to_string();
                self.log(format!("Exported sanitized support bundle: {}", fname), "success");
                json!({ "ok": true, "path": exported_path.to_string_lossy(), "filename": fname })
            }
            Err(e) => json!({ "ok": false, "error": e.to_string() }),
        }
    }

    pub fn clear_activity(&self) -> Value {
        if let Ok(mut st) = self.inner.lock() {
            st.activity.clear();
        }
        json!({ "ok": true })
    }

    // -----------------------------------------------------------------------
    // Unified IPC Dispatcher (matches every callApi(...) in web/app.js)
    // -----------------------------------------------------------------------

    pub fn dispatch(&self, method: &str, args: &[Value]) -> Value {
        let str_arg = |idx: usize| -> Option<&str> {
            args.get(idx).and_then(Value::as_str)
        };
        let bool_arg = |idx: usize, default: bool| -> bool {
            args.get(idx).and_then(Value::as_bool).unwrap_or(default)
        };
        let u32_arg = |idx: usize, default: u32| -> u32 {
            args.get(idx)
                .and_then(Value::as_u64)
                .map(|n| n as u32)
                .unwrap_or(default)
        };

        match method {
            "window_minimize" => self.window_minimize(),
            "window_toggle_maximize" => self.window_toggle_maximize(),
            "window_close" => self.window_close(),
            "open_external_url" => self.open_external_url(str_arg(0).unwrap_or("")),
            "get_state" => self.get_state(),
            "refresh_runners" => self.refresh_runners(),
            "select_runner" => self.select_runner(str_arg(0).unwrap_or("")),
            "add_custom_runner_path" => self.add_custom_runner_path(str_arg(0).unwrap_or("")),
            "add_custom_runner_dialog" => self.add_custom_runner_dialog(),
            "remove_custom_runner" => self.remove_custom_runner(str_arg(0)),
            "open_path" => self.open_path(str_arg(0)),
            "reveal_file" => self.reveal_file(str_arg(0).unwrap_or("")),
            "launch_runner" => self.launch_runner(str_arg(0)),
            "check_updates" => self.check_updates(),
            "update_runner" => self.update_runner(str_arg(0), bool_arg(1, false)),
            "update_all_runners" => self.update_all_runners(),
            "uninstall_runner" => self.uninstall_runner(str_arg(0)),
            "dismiss_manager_update" => self.dismiss_manager_update(),
            "apply_manager_update" => self.apply_manager_update(),
            "set_proxy_enabled" => self.set_proxy_enabled(bool_arg(0, true), str_arg(1)),
            "get_mods" => self.get_mods(str_arg(0)),
            "toggle_asset" => self.toggle_asset(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                bool_arg(2, true),
                str_arg(3),
            ),
            "toggle_asset_group" => self.toggle_asset_group(
                args.first().unwrap_or(&Value::Null),
                bool_arg(1, true),
                str_arg(2),
            ),
            "toggle_package_subitem" => self.toggle_package_subitem(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                str_arg(2).unwrap_or(""),
                bool_arg(3, true),
                str_arg(4),
            ),
            "toggle_plugin" => self.toggle_plugin(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "toggle_script" => self.toggle_script(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "install_mod_path" => self.install_mod_path(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "install_mod_upload" => self.install_mod_upload(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                bool_arg(2, true),
                str_arg(3),
            ),
            "browse_and_install_mod" => self.browse_and_install_mod(str_arg(0)),
            "take_startup_slug" => self.take_startup_slug(),
            "register_protocol" => self.register_protocol(),
            "get_hub_mod" => self.get_hub_mod(str_arg(0).unwrap_or("")),
            "check_hub_updates" => self.check_hub_updates(),
            "uninstall_hub_mod" => self.uninstall_hub_mod(str_arg(0).unwrap_or(""), str_arg(1)),
            "browse_hub_mods" => self.browse_hub_mods(
                str_arg(0).unwrap_or(""),
                str_arg(1).unwrap_or(""),
                str_arg(2).unwrap_or(""),
                str_arg(3).unwrap_or("trending"),
                u32_arg(4, 1),
                u32_arg(5, 24),
                str_arg(6),
            ),
            "install_hub_mod" => self.install_hub_mod(
                str_arg(0).unwrap_or("").to_string(),
                str_arg(1).unwrap_or("").to_string(),
                str_arg(2).unwrap_or("").to_string(),
                str_arg(3).unwrap_or("").to_string(),
                str_arg(4).map(|s| s.to_string()),
            ),
            "get_presets" => self.get_presets(str_arg(0)),
            "toggle_preset" => self.toggle_preset(
                str_arg(0).unwrap_or(""),
                bool_arg(1, true),
                str_arg(2),
            ),
            "get_config" => self.get_config(str_arg(0)),
            "save_config_guided" => self.save_config_guided(
                args.first().unwrap_or(&Value::Null),
                str_arg(1),
            ),
            "save_config_raw" => self.save_config_raw(str_arg(0).unwrap_or(""), str_arg(1)),
            "update_preferences" => self.update_preferences(args.first().unwrap_or(&Value::Null)),
            "open_settings_folder" => self.open_settings_folder(),
            "get_logs" => self.get_logs(str_arg(0), u32_arg(1, 2000) as usize),
            "export_support_bundle" => self.export_support_bundle(str_arg(0), str_arg(1)),
            "clear_activity" => self.clear_activity(),
            other => json!({ "ok": false, "error": format!("Unknown bridge method: {}", other) }),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bridge_isolates_settings_and_groups_stream_addon_assets() {
        let tmp = tempfile::tempdir().unwrap();
        let local = tmp.path().join("local");
        let roaming = tmp.path().join("roaming");
        let runner = local
            .join("VIctoryBogdy")
            .join("launcher")
            .join("versions")
            .join("v3.0.0");
        fs::create_dir_all(runner.join("mods").join("stream").join("addon")).unwrap();
        fs::write(runner.join("victory-amd.exe"), b"MZ").unwrap();
        fs::write(runner.join("xinput1_4.dll"), b"MZ").unwrap();
        fs::write(
            runner.join("vise-bundle.json"),
            r#"{"schema":"vise.bundle_manifest.v1","version":"1.0.0","abi":"1.10","target_build":"1.0.2.1","platform":"windows-x64"}"#,
        )
        .unwrap();
        for i in 0..60 {
            fs::write(
                runner
                    .join("mods")
                    .join("stream")
                    .join("addon")
                    .join(format!("prop_{:03}.zdr", i)),
                b"RSC8",
            )
            .unwrap();
        }

        let mut env = EnvMap::new();
        env.insert("LOCALAPPDATA".into(), local.to_string_lossy().to_string());
        env.insert("APPDATA".into(), roaming.to_string_lossy().to_string());

        let bridge = ManagerBridge::new(Some(env), None, None);
        let state = bridge.dispatch("get_state", &[]);
        let installs = state["installs"].as_array().unwrap();
        assert_eq!(installs.len(), 1);
        assert_eq!(installs[0]["asset_count"], json!(1));
        assert_eq!(installs[0]["raw_asset_file_count"], json!(60));

        // Saving preferences writes ONLY into the injected temp LOCALAPPDATA, never real user profile.
        let pref = bridge.dispatch("update_preferences", &[json!({ "sound_effects": false })]);
        assert_eq!(pref["ok"], json!(true));
        assert!(local.join("VISE").join("manager-settings.json").is_file());
    }
}
