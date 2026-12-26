//! `vise://` deep-link URI parsing and per-user Windows protocol registration.
//!
//! Mirrors `vise_manager/protocol.py` for Tauri's native single-instance flow:
//! - Parses and strictly validates `vise://install/<slug>` and `vise://mod/<slug>` URIs.
//! - Scans CLI argument slices for deep-link URIs or `--install-slug <slug>`.
//! - Registers and checks `HKCU\Software\Classes\vise` on Windows via `winreg`.

use crate::models::{ViseError, ViseResult};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

pub const PROTOCOL_SCHEME: &str = "vise";
pub const REGISTRY_SUBKEY: &str = r"Software\Classes\vise";
pub const PROTOCOL_DESCRIPTION: &str = "URL:VISE Mod Protocol";

/// Validate a Hub mod slug (`^[a-z0-9][a-z0-9_-]{0,127}$`).
pub fn is_valid_slug(slug: &str) -> bool {
    let bytes = slug.as_bytes();
    if bytes.is_empty() || bytes.len() > 128 {
        return false;
    }
    if !(bytes[0].is_ascii_lowercase() || bytes[0].is_ascii_digit()) {
        return false;
    }
    bytes[1..]
        .iter()
        .all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_' || b == b'-')
}

/// Extract a validated mod slug from `vise://install/<slug>` or `vise://mod/<slug>`.
///
/// Rejects path traversal, query/fragment injection, control characters, quotes,
/// unknown schemes/actions, and invalid slugs.
pub fn parse_vise_uri(raw: &str) -> Option<String> {
    if raw.bytes().any(|b| b <= 0x20 || b == 0x7F) {
        return None;
    }

    let scheme = raw.get(..7)?;
    if !scheme.eq_ignore_ascii_case("vise://") {
        return None;
    }
    let rest = &raw[7..];

    let after_action = if let Some(prefix) = rest.get(..8) {
        if prefix.eq_ignore_ascii_case("install/") {
            &rest[8..]
        } else if let Some(mod_prefix) = rest.get(..4) {
            if mod_prefix.eq_ignore_ascii_case("mod/") {
                &rest[4..]
            } else {
                return None;
            }
        } else {
            return None;
        }
    } else if let Some(mod_prefix) = rest.get(..4) {
        if mod_prefix.eq_ignore_ascii_case("mod/") {
            &rest[4..]
        } else {
            return None;
        }
    } else {
        return None;
    };

    let slug = after_action.strip_suffix('/').unwrap_or(after_action);
    if is_valid_slug(slug) {
        Some(slug.to_string())
    } else {
        None
    }
}

/// Scan CLI arguments for a `vise://` URI or `--install-slug <slug>` flag.
pub fn extract_slug_from_args(args: &[String]) -> Option<String> {
    let mut i = 0usize;
    while i < args.len() {
        let arg = args[i].as_str();
        if arg == "--install-slug" {
            if let Some(next) = args.get(i + 1) {
                if is_valid_slug(next) {
                    return Some(next.clone());
                }
                if let Some(slug) = parse_vise_uri(next) {
                    return Some(slug);
                }
            }
            i += 2;
            continue;
        }
        if let Some(val) = arg.strip_prefix("--install-slug=") {
            if is_valid_slug(val) {
                return Some(val.to_string());
            }
            if let Some(slug) = parse_vise_uri(val) {
                return Some(slug);
            }
            i += 1;
            continue;
        }
        if let Some(slug) = parse_vise_uri(arg) {
            return Some(slug);
        }
        i += 1;
    }
    None
}

fn resolve_exe_path(exe_path: Option<&Path>) -> ViseResult<PathBuf> {
    let path = match exe_path {
        Some(p) => p.to_path_buf(),
        None => std::env::current_exe()
            .map_err(|e| ViseError::new("protocol", format!("Could not resolve current exe: {}", e)))?,
    };
    let text = path.to_string_lossy();
    if text.trim().is_empty()
        || text
            .chars()
            .any(|c| (c as u32) < 0x20 || c == '"' || (c as u32) == 0x7F)
    {
        return Err(ViseError::new(
            "protocol",
            "Invalid executable path for protocol registration.",
        ));
    }
    Ok(path)
}

/// Format the Windows shell command registered for `vise://` links.
pub fn protocol_command(exe_path: Option<&Path>) -> ViseResult<String> {
    let exe = resolve_exe_path(exe_path)?;
    Ok(format!("\"{}\" \"%1\"", exe.display()))
}

#[cfg(windows)]
fn register_protocol_at_subkey(subkey: &str, exe_path: Option<&Path>) -> ViseResult<Value> {
    use winreg::enums::HKEY_CURRENT_USER;
    use winreg::RegKey;

    let exe = resolve_exe_path(exe_path)?;
    let exe_str = exe.to_string_lossy().to_string();
    let command = format!("\"{}\" \"%1\"", exe_str);
    let icon = format!("\"{}\",0", exe_str);

    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    let (key, _) = hkcu
        .create_subkey(subkey)
        .map_err(|e| ViseError::new("protocol", format!("Could not create registry key: {}", e)))?;
    key.set_value("", &PROTOCOL_DESCRIPTION)
        .map_err(|e| ViseError::new("protocol", format!("Could not write protocol title: {}", e)))?;
    key.set_value("URL Protocol", &"")
        .map_err(|e| ViseError::new("protocol", format!("Could not write URL Protocol flag: {}", e)))?;

    let (icon_key, _) = key
        .create_subkey("DefaultIcon")
        .map_err(|e| ViseError::new("protocol", format!("Could not create DefaultIcon key: {}", e)))?;
    icon_key
        .set_value("", &icon)
        .map_err(|e| ViseError::new("protocol", format!("Could not write DefaultIcon: {}", e)))?;

    let (cmd_key, _) = key
        .create_subkey(r"shell\open\command")
        .map_err(|e| ViseError::new("protocol", format!("Could not create command key: {}", e)))?;
    cmd_key
        .set_value("", &command)
        .map_err(|e| ViseError::new("protocol", format!("Could not write shell command: {}", e)))?;

    Ok(json!({
        "ok": true,
        "registered": true,
        "command": command,
        "exe": exe_str,
    }))
}

#[cfg(windows)]
fn is_protocol_registered_at_subkey(subkey: &str, exe_path: Option<&Path>) -> bool {
    use winreg::enums::HKEY_CURRENT_USER;
    use winreg::RegKey;

    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    let cmd_subkey = format!(r"{}\shell\open\command", subkey);
    let Ok(cmd_key) = hkcu.open_subkey(&cmd_subkey) else {
        return false;
    };
    let Ok(registered) = cmd_key.get_value::<String, _>("") else {
        return false;
    };
    let trimmed = registered.trim();
    if trimmed.is_empty() {
        return false;
    }
    match protocol_command(exe_path) {
        Ok(expected) => trimmed.eq_ignore_ascii_case(expected.trim()),
        Err(_) => trimmed.contains("%1"),
    }
}

/// Register the per-user `vise://` protocol handler in `HKCU\Software\Classes\vise`.
///
/// On non-Windows platforms this is a clean no-op returning `{ "ok": true, "registered": false }`.
pub fn register_vise_protocol(exe_path: Option<&Path>) -> ViseResult<Value> {
    #[cfg(windows)]
    {
        register_protocol_at_subkey(REGISTRY_SUBKEY, exe_path)
    }
    #[cfg(not(windows))]
    {
        let _ = exe_path;
        Ok(json!({
            "ok": true,
            "registered": false,
        }))
    }
}

/// Return `true` if `HKCU\Software\Classes\vise\shell\open\command` points to the current executable.
pub fn is_protocol_registered() -> bool {
    #[cfg(windows)]
    {
        is_protocol_registered_at_subkey(REGISTRY_SUBKEY, None)
    }
    #[cfg(not(windows))]
    {
        false
    }
}

/// Return `true` if `HKCU\Software\Classes\vise\shell\open\command` points to `exe_path`.
pub fn is_protocol_registered_for(exe_path: &Path) -> bool {
    #[cfg(windows)]
    {
        is_protocol_registered_at_subkey(REGISTRY_SUBKEY, Some(exe_path))
    }
    #[cfg(not(windows))]
    {
        let _ = exe_path;
        false
    }
}

/// Best-effort idempotent registration helper for startup.
pub fn ensure_protocol_registered(exe_path: Option<&Path>) -> bool {
    #[cfg(windows)]
    {
        if is_protocol_registered_at_subkey(REGISTRY_SUBKEY, exe_path) {
            return true;
        }
        register_protocol_at_subkey(REGISTRY_SUBKEY, exe_path).is_ok()
    }
    #[cfg(not(windows))]
    {
        let _ = exe_path;
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_valid_install_and_mod_uris() {
        assert_eq!(parse_vise_uri("vise://install/drift-2").as_deref(), Some("drift-2"));
        assert_eq!(parse_vise_uri("vise://install/drift-2/").as_deref(), Some("drift-2"));
        assert_eq!(parse_vise_uri("VISE://INSTALL/drift_2").as_deref(), Some("drift_2"));
        assert_eq!(parse_vise_uri("vise://mod/vice-tuner-suite").as_deref(), Some("vice-tuner-suite"));
        assert_eq!(parse_vise_uri("VISE://Mod/vice-tuner-suite/").as_deref(), Some("vice-tuner-suite"));

        let max_slug = "a".repeat(128);
        assert_eq!(
            parse_vise_uri(&format!("vise://install/{}", max_slug)).as_deref(),
            Some(max_slug.as_str())
        );
    }

    #[test]
    fn reject_invalid_uris_traversal_and_injection() {
        let bad_slugs = [
            "",
            "a/b",
            "../test",
            "a%2Fb",
            "x#f",
            "abc?yes",
            r"x\y",
            "abc.exe",
            "a\n",
            "abc\" --runner",
            "-leading-dash",
            "_leading-under",
            "UpperCase",
            "drift-2//",
        ];
        for bad in bad_slugs {
            assert_eq!(
                parse_vise_uri(&format!("vise://install/{}", bad)),
                None,
                "expected None for slug {bad:?}"
            );
            assert_eq!(
                parse_vise_uri(&format!("vise://mod/{}", bad)),
                None,
                "expected None for mod slug {bad:?}"
            );
        }

        let too_long = "a".repeat(129);
        assert_eq!(parse_vise_uri(&format!("vise://install/{}", too_long)), None);

        for bad_uri in [
            "https://install/drift",
            "vise://delete/drift",
            "vise:///install/drift",
            "vise://install",
            "vise://mod",
            "éééééééé",
        ] {
            assert_eq!(parse_vise_uri(bad_uri), None, "expected None for {bad_uri:?}");
        }
    }

    #[test]
    fn extract_slug_from_cli_args() {
        let args1 = vec![
            "VISE-Manager.exe".to_string(),
            "--runner".to_string(),
            r"C:\Games\Runner".to_string(),
            "vise://install/vice-tuner".to_string(),
        ];
        assert_eq!(extract_slug_from_args(&args1).as_deref(), Some("vice-tuner"));

        let args2 = vec![
            "VISE-Manager.exe".to_string(),
            "--install-slug".to_string(),
            "drift_pack".to_string(),
        ];
        assert_eq!(extract_slug_from_args(&args2).as_deref(), Some("drift_pack"));

        let args3 = vec![
            "VISE-Manager.exe".to_string(),
            "--install-slug=drift-eq".to_string(),
        ];
        assert_eq!(extract_slug_from_args(&args3).as_deref(), Some("drift-eq"));

        let args4 = vec![
            "VISE-Manager.exe".to_string(),
            "--install-slug".to_string(),
            "../evil".to_string(),
            "vise://mod/good-mod".to_string(),
        ];
        assert_eq!(extract_slug_from_args(&args4).as_deref(), Some("good-mod"));

        let args_none = vec![
            "VISE-Manager.exe".to_string(),
            "--install-slug".to_string(),
            "../evil".to_string(),
        ];
        assert_eq!(extract_slug_from_args(&args_none), None);
    }

    #[test]
    fn protocol_command_formatting_and_validation() {
        let cmd = protocol_command(Some(Path::new(r"C:\Program Files\VISE Manager\VISE-Manager.exe"))).unwrap();
        assert_eq!(cmd, r#""C:\Program Files\VISE Manager\VISE-Manager.exe" "%1""#);

        assert!(protocol_command(Some(Path::new(""))).is_err());
        assert!(protocol_command(Some(Path::new("bad\"path.exe"))).is_err());
        assert!(protocol_command(Some(Path::new("bad\npath.exe"))).is_err());
    }

    #[cfg(windows)]
    #[test]
    fn windows_registry_roundtrip_on_isolated_test_key() {
        use winreg::enums::HKEY_CURRENT_USER;
        use winreg::RegKey;

        let test_subkey = format!(r"Software\Classes\vise_unit_test_{}", std::process::id());
        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        let _ = hkcu.delete_subkey_all(&test_subkey);

        let fake_exe = Path::new(r"C:\Program Files\VISE Manager\VISE-Manager.exe");
        let res = register_protocol_at_subkey(&test_subkey, Some(fake_exe)).unwrap();
        assert_eq!(res["ok"], true);
        assert_eq!(res["registered"], true);
        assert_eq!(
            res["command"],
            r#""C:\Program Files\VISE Manager\VISE-Manager.exe" "%1""#
        );

        let root = hkcu.open_subkey(&test_subkey).unwrap();
        assert_eq!(root.get_value::<String, _>("").unwrap(), PROTOCOL_DESCRIPTION);
        assert_eq!(root.get_value::<String, _>("URL Protocol").unwrap(), "");
        let icon = root.open_subkey("DefaultIcon").unwrap();
        assert_eq!(
            icon.get_value::<String, _>("").unwrap(),
            r#""C:\Program Files\VISE Manager\VISE-Manager.exe",0"#
        );

        assert!(is_protocol_registered_at_subkey(&test_subkey, Some(fake_exe)));
        assert!(!is_protocol_registered_at_subkey(
            &test_subkey,
            Some(Path::new(r"C:\Other\VISE-Manager.exe"))
        ));

        let _ = hkcu.delete_subkey_all(&test_subkey);
    }
}
