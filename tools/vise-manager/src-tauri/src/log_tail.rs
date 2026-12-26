//! `vise.log` line parser, incremental tailer, summarizer, and text redactor.
//!
//! Mirrors `vise_manager/log_tail.py` and the sanitization rules in
//! `vise_manager/bundle.py`.

use crate::models::{LogLine, ViseError, ViseResult};
use regex::{Regex, RegexBuilder};
use serde_json::{json, Value};
use std::collections::{BTreeSet, HashSet};
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::SystemTime;

pub const KNOWN_LEVELS: &[&str] = &["ERROR", "WARN", "INFO", "DEBUG", "TRACE"];
pub const OTHER_LEVEL: &str = "OTHER";

const BOM: char = '\u{feff}';
const HOME_PLACEHOLDER: &str = "%USERPROFILE%";
const REDACTED: &str = "REDACTED";

fn level_prefix_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| Regex::new(r"^[ \t]*\[([^\[\]\r\n]+)\][ \t]*(.*)$").expect("valid regex"))
}

fn plugin_tag_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(r"^\[([A-Za-z][A-Za-z0-9_.:+-]{0,63})\][ \t]*(.*)$").expect("valid regex")
    })
}

fn windows_users_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(r#"(?i)[A-Za-z]:[\\/]+Users[\\/]+[^\\/\s"'<>|:;,)\]\}\{]+"#)
            .expect("valid regex")
    })
}

fn posix_home_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(r#"(?i)/(?:home|Users)/[^/\s"'<>|:;,)\]\}\{]+"#).expect("valid regex")
    })
}

fn auth_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(r"(?i)\b(authorization)([ \t]*[:=][ \t]*)([^\r\n]+)").expect("valid regex")
    })
}

fn bearer_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(
            r#"(?i)\b(bearer)([ \t]+)("(?:[^"\\\r\n]|\\.)*"|'(?:[^'\\\r\n]|\\.)*'|[^\s,;"']+)"#,
        )
        .expect("valid regex")
    })
}

fn secret_key_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(
            r#"(?i)\b((?:[A-Za-z0-9-]+_)?(?:token|api[_-]?key|password|passwd|secret))([ \t]*[=:][ \t]*)("(?:[^"\\\r\n]|\\.)*"|'(?:[^'\\\r\n]|\\.)*'|[^\s,;"']+)"#,
        )
        .expect("valid regex")
    })
}

fn json_secret_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(
            r#"(?i)("(?:[A-Za-z0-9-]+_)?(?:token|authorization|api[_-]?key|password|passwd|secret)"[ \t]*:[ \t]*)("(?:[^"\\\r\n]|\\.)*"|[^\s,;\}\]\r\n]+)"#,
        )
        .expect("valid regex")
    })
}

pub(crate) fn json_secret_key_re() -> &'static Regex {
    static RE: OnceLock<Regex> = OnceLock::new();
    RE.get_or_init(|| {
        Regex::new(
            r"(?i)^(?:(?:[A-Za-z0-9-]+_)?(?:token|authorization|api[_-]?key|password|passwd|secret))$",
        )
        .expect("valid regex")
    })
}

fn is_known_level(level: &str) -> bool {
    KNOWN_LEVELS.contains(&level)
}

fn is_all_uppercase(token: &str) -> bool {
    let mut has_cased = false;
    for ch in token.chars() {
        if ch.is_lowercase() {
            return false;
        }
        if ch.is_uppercase() {
            has_cased = true;
        }
    }
    has_cased
}

fn looks_like_plugin_id(token: &str) -> bool {
    let bracketed = format!("[{}]", token);
    if !plugin_tag_re().is_match(&bracketed) {
        return false;
    }
    let upper = token.to_ascii_uppercase();
    if is_known_level(&upper) || upper == OTHER_LEVEL {
        return false;
    }
    if is_all_uppercase(token) && !token.chars().any(|c| matches!(c, '-' | '_' | '.' | ':')) {
        return false;
    }
    true
}

fn extract_plugin_tag(text: &str) -> (String, &str, bool) {
    if let Some(caps) = plugin_tag_re().captures(text) {
        let token = caps.get(1).map(|m| m.as_str()).unwrap_or("");
        if looks_like_plugin_id(token) {
            let rest = caps.get(2).map(|m| m.as_str()).unwrap_or("");
            return (token.to_string(), rest, true);
        }
    }
    (String::new(), text, false)
}

/// Parse one raw `vise.log` line into a [`LogLine`].
///
/// The level is the leading `[LEVEL]` bracket token (case-insensitive). Unknown
/// or missing levels become `"OTHER"`. A following `[plugin-tag]` is extracted
/// into `plugin` and removed from `message`. `raw` is always preserved verbatim.
pub fn parse_log_line(raw: &str, number: usize) -> LogLine {
    let text = raw
        .trim_end_matches(|c| c == '\r' || c == '\n')
        .trim_start_matches(BOM);

    if let Some(caps) = level_prefix_re().captures(text) {
        let candidate = caps
            .get(1)
            .map(|m| m.as_str().trim().to_ascii_uppercase())
            .unwrap_or_default();
        if is_known_level(&candidate) {
            let remainder = caps.get(2).map(|m| m.as_str()).unwrap_or("");
            let (plugin, msg_slice, extracted) = extract_plugin_tag(remainder);
            let message = if extracted { msg_slice } else { remainder };
            return LogLine {
                number,
                raw: raw.to_string(),
                level: candidate,
                plugin,
                message: message.trim().to_string(),
            };
        }
    }

    let (plugin, msg_slice, extracted) = extract_plugin_tag(text.trim_start());
    if extracted {
        return LogLine {
            number,
            raw: raw.to_string(),
            level: OTHER_LEVEL.to_string(),
            plugin,
            message: msg_slice.trim().to_string(),
        };
    }

    LogLine {
        number,
        raw: raw.to_string(),
        level: OTHER_LEVEL.to_string(),
        plugin: String::new(),
        message: text.trim().to_string(),
    }
}

fn split_log_bytes(data: &[u8]) -> Vec<&[u8]> {
    if data.is_empty() {
        return Vec::new();
    }
    let mut parts: Vec<&[u8]> = data.split(|&b| b == b'\n').collect();
    if parts.last().map(|p| p.is_empty()).unwrap_or(false) {
        parts.pop();
    }
    parts
        .into_iter()
        .map(|part| part.strip_suffix(b"\r").unwrap_or(part))
        .collect()
}

/// Read the last `max_lines` lines from `log_path`, parsing levels and plugin tags.
///
/// Missing log files are handled gracefully and return an empty `Vec`.
/// Line numbers reflect the actual 1-based line position in the file.
pub fn read_log_tail(log_path: &Path, max_lines: usize) -> ViseResult<Vec<LogLine>> {
    if max_lines == 0 {
        return Ok(Vec::new());
    }
    let data = match fs::read(log_path) {
        Ok(bytes) => bytes,
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => {
            return Err(ViseError::log_err(format!(
                "Could not read log {}: {}",
                log_path.display(),
                err
            )));
        }
    };

    let all_lines = split_log_bytes(&data);
    if all_lines.is_empty() {
        return Ok(Vec::new());
    }
    let start = all_lines.len().saturating_sub(max_lines);
    let mut out = Vec::with_capacity(all_lines.len() - start);
    for (offset, raw_bytes) in all_lines[start..].iter().enumerate() {
        let raw = String::from_utf8_lossy(raw_bytes);
        out.push(parse_log_line(&raw, start + offset + 1));
    }
    Ok(out)
}

/// Summarize log counts per severity level and list unique plugin tags.
///
/// Returns `{ "total", "errors", "warnings", "info", "debug", "trace", "other",
/// "ERROR", "WARN", "INFO", "DEBUG", "TRACE", "OTHER", "plugins": [...] }`.
pub fn summarize_log(lines: &[LogLine]) -> Value {
    let mut errors: usize = 0;
    let mut warnings: usize = 0;
    let mut info: usize = 0;
    let mut debug: usize = 0;
    let mut trace: usize = 0;
    let mut other: usize = 0;
    let mut plugins: BTreeSet<String> = BTreeSet::new();

    for line in lines {
        match line.level.to_ascii_uppercase().as_str() {
            "ERROR" => errors += 1,
            "WARN" => warnings += 1,
            "INFO" => info += 1,
            "DEBUG" => debug += 1,
            "TRACE" => trace += 1,
            _ => other += 1,
        }
        if !line.plugin.is_empty() {
            plugins.insert(line.plugin.clone());
        }
    }

    let plugin_list: Vec<String> = plugins.into_iter().collect();
    json!({
        "total": lines.len(),
        "errors": errors,
        "warnings": warnings,
        "info": info,
        "debug": debug,
        "trace": trace,
        "other": other,
        "ERROR": errors,
        "WARN": warnings,
        "INFO": info,
        "DEBUG": debug,
        "TRACE": trace,
        "OTHER": other,
        "plugins": plugin_list,
    })
}

/// Filter log lines, AND-combining every supplied criterion while preserving order.
pub fn filter_lines(
    lines: &[LogLine],
    levels: Option<&[&str]>,
    plugins: Option<&[&str]>,
    search: &str,
    use_regex: bool,
) -> Vec<LogLine> {
    let wanted_levels: Option<HashSet<String>> = levels
        .map(|slice| slice.iter().map(|s| s.to_ascii_uppercase()).collect());
    let wanted_plugins: Option<HashSet<String>> = plugins
        .map(|slice| slice.iter().map(|s| s.to_ascii_lowercase()).collect());

    let compiled_re: Option<Regex> = if !search.is_empty() && use_regex {
        match RegexBuilder::new(search).case_insensitive(true).build() {
            Ok(re) => Some(re),
            Err(_) => return Vec::new(),
        }
    } else {
        None
    };
    let needle_lower = if !search.is_empty() && !use_regex {
        search.to_lowercase()
    } else {
        String::new()
    };

    let mut out = Vec::new();
    for line in lines {
        let norm_level = line.level.to_ascii_uppercase();
        let effective_level = if is_known_level(&norm_level) {
            norm_level.as_str()
        } else {
            OTHER_LEVEL
        };
        if let Some(ref set) = wanted_levels {
            if !set.contains(effective_level) {
                continue;
            }
        }
        if let Some(ref set) = wanted_plugins {
            if !set.contains(&line.plugin.to_ascii_lowercase()) {
                continue;
            }
        }
        if !search.is_empty() {
            let target = if line.raw.is_empty() {
                line.message.as_str()
            } else {
                line.raw.as_str()
            };
            if let Some(ref re) = compiled_re {
                if !re.is_match(target) {
                    continue;
                }
            } else if !target.to_lowercase().contains(&needle_lower) {
                continue;
            }
        }
        out.push(line.clone());
    }
    out
}

/// Replace regex matches only when custom boundary predicates pass.
fn replace_with_boundaries<FPrev, FNext>(
    text: &str,
    re: &Regex,
    replacement: &str,
    prev_ok: FPrev,
    next_ok: FNext,
) -> String
where
    FPrev: Fn(Option<u8>) -> bool,
    FNext: Fn(Option<u8>) -> bool,
{
    let bytes = text.as_bytes();
    let mut out = String::with_capacity(text.len());
    let mut last = 0usize;
    let mut changed = false;

    for m in re.find_iter(text) {
        let prev = if m.start() > 0 {
            Some(bytes[m.start() - 1])
        } else {
            None
        };
        let next = if m.end() < bytes.len() {
            Some(bytes[m.end()])
        } else {
            None
        };
        if prev_ok(prev) && next_ok(next) {
            out.push_str(&text[last..m.start()]);
            out.push_str(replacement);
            last = m.end();
            changed = true;
        }
    }

    if !changed {
        return text.to_string();
    }
    out.push_str(&text[last..]);
    out
}

fn current_user_home() -> Option<PathBuf> {
    if let Some(val) = std::env::var_os("USERPROFILE") {
        if !val.is_empty() {
            return Some(PathBuf::from(val));
        }
    }
    if let Some(val) = std::env::var_os("HOME") {
        if !val.is_empty() {
            return Some(PathBuf::from(val));
        }
    }
    None
}

fn build_home_prefix_regex(home: &Path) -> Option<Regex> {
    let text = home.to_string_lossy();
    let trimmed = text.trim();
    if trimmed.is_empty() {
        return None;
    }
    let normalized = trimmed.replace('\\', "/");
    let stripped = normalized.trim_end_matches('/');
    if stripped.is_empty() {
        return None;
    }
    let parts: Vec<&str> = stripped.split('/').filter(|p| !p.is_empty()).collect();
    if parts.is_empty() {
        return None;
    }
    let prefix = if stripped.starts_with('/') {
        "[\\/]+"
    } else {
        ""
    };
    let body = parts
        .iter()
        .map(|p| regex::escape(p))
        .collect::<Vec<_>>()
        .join(r"[\\/]+");
    RegexBuilder::new(&format!("{}{}", prefix, body))
        .case_insensitive(true)
        .build()
        .ok()
}

/// Redact user profile paths, credentials, and caller-supplied secrets.
///
/// Matches `bundle.py::sanitize_text`:
/// - Explicit `home`, the current user's home directory, and any
///   `C:\Users\<name>`, `/home/<name>`, or `/Users/<name>` path prefix become
///   `%USERPROFILE%`.
/// - `Authorization: ...`, `Bearer ...`, `token`/`api_key`/`password`/`secret`
///   assignments, and matching JSON secret fields become `REDACTED`.
/// - Every non-empty string in `extra_secrets` is replaced literally (longest first).
///
/// The operation is idempotent and leaves unrelated text untouched.
pub fn sanitize_text(text: &str, home: Option<&Path>, extra_secrets: &[&str]) -> String {
    if text.is_empty() {
        return String::new();
    }
    let mut result = text.to_string();

    if !extra_secrets.is_empty() {
        let mut unique: Vec<&str> = extra_secrets
            .iter()
            .copied()
            .filter(|s| !s.is_empty())
            .collect();
        unique.sort_by(|a, b| b.len().cmp(&a.len()).then_with(|| a.cmp(b)));
        unique.dedup();
        let redacted_lower = REDACTED.to_ascii_lowercase();
        let home_lower = HOME_PLACEHOLDER.to_ascii_lowercase();
        for secret in unique {
            let lowered = secret.to_ascii_lowercase();
            if redacted_lower.contains(&lowered) || home_lower.contains(&lowered) {
                continue;
            }
            if result.contains(secret) {
                result = result.replace(secret, REDACTED);
            }
        }
    }

    let mut home_candidates: Vec<PathBuf> = Vec::new();
    if let Some(h) = home {
        home_candidates.push(h.to_path_buf());
    }
    if let Some(actual) = current_user_home() {
        home_candidates.push(actual);
    }

    let mut seen_patterns: HashSet<String> = HashSet::new();
    for candidate in &home_candidates {
        if let Some(re) = build_home_prefix_regex(candidate) {
            let key = re.as_str().to_ascii_lowercase();
            if seen_patterns.insert(key) {
                result = replace_with_boundaries(
                    &result,
                    &re,
                    HOME_PLACEHOLDER,
                    |prev| !matches!(prev, Some(b) if b.is_ascii_alphanumeric() || b == b'_'),
                    |next| {
                        !matches!(
                            next,
                            Some(b) if b.is_ascii_alphanumeric() || matches!(b, b'_' | b'.' | b'-')
                        )
                    },
                );
            }
        }
    }

    result = replace_with_boundaries(
        &result,
        windows_users_re(),
        HOME_PLACEHOLDER,
        |prev| !matches!(prev, Some(b) if b.is_ascii_alphanumeric() || b == b'_'),
        |_| true,
    );

    result = replace_with_boundaries(
        &result,
        posix_home_re(),
        HOME_PLACEHOLDER,
        |prev| {
            !matches!(
                prev,
                Some(b) if b.is_ascii_alphanumeric() || matches!(b, b'_' | b'.' | b'/' | b'\\')
            )
        },
        |_| true,
    );

    result = auth_re()
        .replace_all(&result, format!("${{1}}${{2}}{}", REDACTED))
        .into_owned();
    result = bearer_re()
        .replace_all(&result, format!("${{1}}${{2}}{}", REDACTED))
        .into_owned();
    result = secret_key_re()
        .replace_all(&result, format!("${{1}}${{2}}{}", REDACTED))
        .into_owned();
    result = json_secret_re()
        .replace_all(&result, format!("${{1}}\"{}\"", REDACTED))
        .into_owned();

    result
}

/// Strip Windows/POSIX user profile paths and sensitive tokens/secrets from text.
pub fn redact_sensitive_text(text: &str) -> String {
    sanitize_text(text, None, &[])
}

/// Incrementally follow an append-only `vise.log` file.
#[derive(Debug, Clone)]
pub struct LogTailer {
    path: PathBuf,
    offset: u64,
    line_number: usize,
    pending: Vec<u8>,
    created: Option<SystemTime>,
    header_fingerprint: Vec<u8>,
}

impl LogTailer {
    pub fn new(path: impl Into<PathBuf>) -> Self {
        Self {
            path: path.into(),
            offset: 0,
            line_number: 0,
            pending: Vec::new(),
            created: None,
            header_fingerprint: Vec::new(),
        }
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    pub fn reset(&mut self) {
        self.offset = 0;
        self.line_number = 0;
        self.pending.clear();
        self.created = None;
        self.header_fingerprint.clear();
    }

    /// Return complete newline-terminated lines appended since the last poll.
    pub fn poll(&mut self) -> Vec<LogLine> {
        let meta = match fs::metadata(&self.path) {
            Ok(m) => m,
            Err(_) => return Vec::new(),
        };

        let mut rotated = false;
        if meta.len() < self.offset {
            rotated = true;
        }
        let created = meta.created().ok();
        if self.created.is_some() && created.is_some() && self.created != created {
            rotated = true;
        }

        let mut file = match File::open(&self.path) {
            Ok(f) => f,
            Err(_) => return Vec::new(),
        };

        if !rotated && !self.header_fingerprint.is_empty() && meta.len() >= self.header_fingerprint.len() as u64 {
            let mut probe = vec![0u8; self.header_fingerprint.len()];
            if file.read_exact(&mut probe).is_ok() && probe != self.header_fingerprint {
                rotated = true;
            }
        }

        if rotated {
            self.offset = 0;
            self.line_number = 0;
            self.pending.clear();
            self.header_fingerprint.clear();
        }
        if self.created.is_none() || rotated {
            self.created = created;
        }

        if file.seek(SeekFrom::Start(self.offset)).is_err() {
            return Vec::new();
        }
        let mut data = Vec::new();
        if file.read_to_end(&mut data).is_err() {
            return Vec::new();
        }
        let new_offset = self.offset + data.len() as u64;

        if self.header_fingerprint.is_empty() && self.offset == 0 && !data.is_empty() {
            let take = data.len().min(64);
            self.header_fingerprint = data[..take].to_vec();
        }

        if data.is_empty() {
            self.offset = new_offset;
            return Vec::new();
        }

        let mut combined = std::mem::take(&mut self.pending);
        combined.extend_from_slice(&data);

        let last_nl = match combined.iter().rposition(|&b| b == b'\n') {
            Some(pos) => pos,
            None => {
                self.pending = combined;
                self.offset = new_offset;
                return Vec::new();
            }
        };

        let complete = &combined[..=last_nl];
        let trailing = combined[last_nl + 1..].to_vec();

        let mut result = Vec::new();
        let mut line_no = self.line_number;
        for line_bytes in split_log_bytes(complete) {
            line_no += 1;
            let raw = String::from_utf8_lossy(line_bytes);
            result.push(parse_log_line(&raw, line_no));
        }

        self.pending = trailing;
        self.offset = new_offset;
        self.line_number = line_no;
        result
    }

    /// Read the last `max_lines` lines without changing incremental poll state.
    pub fn read_tail(&self, max_lines: usize) -> Vec<LogLine> {
        read_log_tail(&self.path, max_lines).unwrap_or_default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;
    use tempfile::TempDir;

    #[test]
    fn parse_levels_and_plugin_tags() {
        let cases = [
            ("[ERROR] boom", "ERROR", "", "boom"),
            ("[warn] careful", "WARN", "", "careful"),
            ("[Info] hello  ", "INFO", "", "hello"),
            ("[debug] x", "DEBUG", "", "x"),
            ("[TRACE] y", "TRACE", "", "y"),
            ("[  INFO  ] spaced", "INFO", "", "spaced"),
            ("  [WARN] indented", "WARN", "", "indented"),
            ("[FATAL] boom", "OTHER", "", "[FATAL] boom"),
            ("[WARNING] dun dun", "OTHER", "", "[WARNING] dun dun"),
            ("plain text", "OTHER", "", "plain text"),
            (
                "[INFO] [vise-vfs] rescan complete: 3 patches",
                "INFO",
                "vise-vfs",
                "rescan complete: 3 patches",
            ),
            (
                "[INFO] [stream:registered_addon] my_cam.zdr",
                "INFO",
                "stream:registered_addon",
                "my_cam.zdr",
            ),
            (
                "[INFO] [vise-vfs][stream] hooked",
                "INFO",
                "vise-vfs",
                "[stream] hooked",
            ),
            ("[INFO] [not a tag] msg", "INFO", "", "[not a tag] msg"),
            ("[INFO] [warn] not a plugin", "INFO", "", "[warn] not a plugin"),
            (
                "[INFO] [FATAL] not a plugin",
                "INFO",
                "",
                "[FATAL] not a plugin",
            ),
            (
                "[vise-textures] folder: mods\\textures",
                "OTHER",
                "vise-textures",
                "folder: mods\\textures",
            ),
            ("\u{feff}[INFO] hello", "INFO", "", "hello"),
        ];

        for (raw, level, plugin, msg) in cases {
            let parsed = parse_log_line(raw, 7);
            assert_eq!(parsed.number, 7);
            assert_eq!(parsed.raw, raw);
            assert_eq!(parsed.level, level, "raw={raw:?}");
            assert_eq!(parsed.plugin, plugin, "raw={raw:?}");
            assert_eq!(parsed.message, msg, "raw={raw:?}");
        }
    }

    #[test]
    fn read_log_tail_handles_missing_and_limits_lines() {
        let dir = TempDir::new().unwrap();
        let missing = dir.path().join("missing.log");
        assert!(read_log_tail(&missing, 100).unwrap().is_empty());

        let log = dir.path().join("vise.log");
        fs::write(
            &log,
            b"[INFO] line 1\r\n[WARN] [vise-vfs] line 2\r\n[ERROR] [vise-menu] bad \xff byte\r\n[DEBUG] line 4\r\n",
        )
        .unwrap();

        let tail = read_log_tail(&log, 2).unwrap();
        assert_eq!(tail.len(), 2);
        assert_eq!(tail[0].number, 3);
        assert_eq!(tail[0].level, "ERROR");
        assert_eq!(tail[0].plugin, "vise-menu");
        assert!(tail[0].raw.contains('\u{fffd}'));
        assert_eq!(tail[1].number, 4);
        assert_eq!(tail[1].level, "DEBUG");

        assert!(read_log_tail(&log, 0).unwrap().is_empty());
    }

    #[test]
    fn summarize_log_counts_levels_and_plugins() {
        let lines = vec![
            parse_log_line("[INFO] [vise-vfs] rescan", 1),
            parse_log_line("[WARN] [vise-vfs] missing", 2),
            parse_log_line("[ERROR] [vise-menu] boom", 3),
            parse_log_line("[DEBUG] loaded", 4),
            parse_log_line("[TRACE] tick", 5),
            parse_log_line("no level here", 6),
        ];
        let summary = summarize_log(&lines);
        assert_eq!(summary["total"], 6);
        assert_eq!(summary["errors"], 1);
        assert_eq!(summary["warnings"], 1);
        assert_eq!(summary["info"], 1);
        assert_eq!(summary["debug"], 1);
        assert_eq!(summary["trace"], 1);
        assert_eq!(summary["other"], 1);
        assert_eq!(summary["ERROR"], 1);
        assert_eq!(summary["WARN"], 1);
        assert_eq!(summary["plugins"], json!(["vise-menu", "vise-vfs"]));
    }

    #[test]
    fn filter_lines_combines_criteria() {
        let lines = vec![
            parse_log_line("[INFO] [vise-vfs] rescan complete: 3 patches", 1),
            parse_log_line("[WARN] [vise-vfs] patch missing", 2),
            parse_log_line("[ERROR] [vise-menu] boom", 3),
            parse_log_line("[DEBUG] config loaded", 4),
            parse_log_line("no level here", 5),
        ];
        let res = filter_lines(
            &lines,
            Some(&["info", "warn"]),
            Some(&["VISE-VFS"]),
            r"missing$",
            true,
        );
        assert_eq!(res.len(), 1);
        assert_eq!(res[0].number, 2);

        // Invalid regex returns empty without crashing.
        assert!(filter_lines(&lines, None, None, "[", true).is_empty());
    }

    #[test]
    fn tailer_incremental_partial_and_rotation() {
        let dir = TempDir::new().unwrap();
        let path = dir.path().join("vise.log");
        let mut tailer = LogTailer::new(&path);
        assert!(tailer.poll().is_empty());

        fs::write(&path, b"[INFO] one\n[WARN] part").unwrap();
        let first = tailer.poll();
        assert_eq!(first.len(), 1);
        assert_eq!(first[0].raw, "[INFO] one");

        {
            let mut f = fs::OpenOptions::new().append(true).open(&path).unwrap();
            f.write_all(b"ial\n").unwrap();
        }
        let second = tailer.poll();
        assert_eq!(second.len(), 1);
        assert_eq!(second[0].number, 2);
        assert_eq!(second[0].raw, "[WARN] partial");

        // Truncate & rewrite -> resets to line 1.
        fs::write(&path, b"[ERROR] fresh\n").unwrap();
        let third = tailer.poll();
        assert_eq!(third.len(), 1);
        assert_eq!(third[0].number, 1);
        assert_eq!(third[0].level, "ERROR");
    }

    #[test]
    fn redact_sensitive_text_paths_and_secrets_idempotent() {
        let raw = concat!(
            "config from C:\\Users\\Aryan\\AppData\\Local\\VIctoryBogdy\\vise.ini\n",
            "alt c:/users/bob/AppData and D:\\USERS\\ALICE\\x\n",
            "posix /home/deck/vise/log.txt and '/Users/alice/Library'\n",
            "[INFO] token = \"ab#cd;ef\"\n",
            "[INFO] token=abc123\n",
            "[DEBUG] Authorization: Bearer super-secret\n",
            "[WARN] using Bearer tok_999\n",
            "[INFO] access_token = zzz999\n",
            "[INFO] password=hidden\n",
            "{\"token\": \"abc123\", \"password\": \"hunter2\", \"max_tokens\": 5}\n",
            "[DEBUG] max_tokens = 5\n",
            "[DEBUG] tokenizer = fast\n",
        );

        let once = redact_sensitive_text(raw);
        let twice = redact_sensitive_text(&once);
        assert_eq!(once, twice);

        for secret in [
            "Aryan",
            "bob",
            "ALICE",
            "deck",
            "alice",
            "ab#cd;ef",
            "abc123",
            "super-secret",
            "tok_999",
            "zzz999",
            "hidden",
            "hunter2",
        ] {
            assert!(!once.contains(secret), "leaked {secret:?} in:\n{once}");
        }

        assert!(once.contains("%USERPROFILE%\\AppData\\Local\\VIctoryBogdy\\vise.ini"));
        assert!(once.contains("%USERPROFILE%/AppData"));
        assert!(once.contains("%USERPROFILE%/vise/log.txt"));
        assert!(once.contains("[INFO] token = REDACTED"));
        assert!(once.contains("[INFO] token=REDACTED"));
        assert!(once.contains("[DEBUG] Authorization: REDACTED"));
        assert!(once.contains("[WARN] using Bearer REDACTED"));
        assert!(once.contains("[INFO] access_token = REDACTED"));
        assert!(once.contains("[INFO] password=REDACTED"));
        assert!(once.contains("\"token\": \"REDACTED\""));
        assert!(once.contains("\"password\": \"REDACTED\""));
        assert!(once.contains("\"max_tokens\": 5"));
        assert!(once.contains("[DEBUG] max_tokens = 5"));
        assert!(once.contains("[DEBUG] tokenizer = fast"));
    }

    #[test]
    fn sanitize_explicit_home_and_extra_secrets() {
        let home = Path::new(r"F:\fake-profile\custom-home");
        let text = r"F:\fake-profile\custom-home\a F:\fake-profile\custom-home2\b abcdef abc";
        let out = sanitize_text(text, Some(home), &["abc", "abcdef"]);
        assert_eq!(
            out,
            r"%USERPROFILE%\a F:\fake-profile\custom-home2\b REDACTED REDACTED"
        );
    }
}
