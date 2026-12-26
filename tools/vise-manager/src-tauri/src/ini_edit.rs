//! Comment- and format-preserving `vise.ini` parser and editor.
//!
//! Parsing mirrors `core/src/core_config.cpp` and `vise_manager/ini_edit.py`:
//! - `#` and `;` start comments only outside quoted values. Values quoted with
//!   double or single quotes keep `#`/`;` intact and honor backslash escapes.
//! - Keys appearing before any `[section]` header belong to `[vise]`.
//! - Section and key lookup is ASCII case-insensitive (`A-Z` only), while
//!   preserving original spelling in [`IniEntry`].
//! - Editing is lossless: untouched bytes (comments, blank lines, spacing, key
//!   casing, section order, per-line CRLF/LF endings, UTF-8 BOM, and presence
//!   or absence of a trailing newline) are preserved verbatim.

use crate::models::{IniEntry, ViseError, ViseResult};
use std::collections::HashSet;
use std::fs::{self, File};
use std::io::Write;
use std::path::{Path, PathBuf};

pub const DEFAULT_SECTION: &str = "vise";
const BOM: char = '\u{feff}';

#[inline]
fn is_ws(ch: char) -> bool {
    matches!(ch, ' ' | '\t' | '\r')
}

#[inline]
fn trim_ascii(text: &str) -> &str {
    text.trim_matches(is_ws)
}

#[inline]
fn ascii_lower(text: &str) -> String {
    text.to_ascii_lowercase()
}

/// Split `text` into `(content, line_ending)` pairs.
///
/// Only `\n` terminates a line (matching the core C++ parser), so U+2028/U+2029
/// never split a value. Joining `content + ending` reproduces `text` verbatim.
fn split_lines(text: &str) -> Vec<(String, String)> {
    let mut lines = Vec::new();
    let bytes = text.as_bytes();
    let mut start = 0usize;
    while start < bytes.len() {
        match text[start..].find('\n') {
            None => {
                let chunk = &text[start..];
                if let Some(stripped) = chunk.strip_suffix('\r') {
                    lines.push((stripped.to_string(), "\r".to_string()));
                } else {
                    lines.push((chunk.to_string(), String::new()));
                }
                break;
            }
            Some(rel_nl) => {
                let nl = start + rel_nl;
                let chunk = &text[start..nl];
                if let Some(stripped) = chunk.strip_suffix('\r') {
                    lines.push((stripped.to_string(), "\r\n".to_string()));
                } else {
                    lines.push((chunk.to_string(), "\n".to_string()));
                }
                start = nl + 1;
            }
        }
    }
    lines
}

/// Find the byte offset of the next unescaped `quote` at/after `start`.
fn find_unescaped_quote(line: &str, quote: char, start: usize) -> Option<usize> {
    let mut iter = line[start..].char_indices();
    while let Some((rel_idx, ch)) = iter.next() {
        if ch == '\\' {
            let _ = iter.next();
            continue;
        }
        if ch == quote {
            return Some(start + rel_idx);
        }
    }
    None
}

/// Byte offset of the inline comment marker (`#`/`;`), or `line.len()`.
///
/// Mirrors `strip_config_comment` in `core/src/core_config.cpp`.
fn find_comment_start(line: &str) -> usize {
    let len = line.len();
    let comment = match line.find(|c| c == '#' || c == ';') {
        Some(idx) => idx,
        None => return len,
    };

    let eq = match line.find('=') {
        Some(idx) if idx <= comment => idx,
        _ => return comment,
    };

    let bytes = line.as_bytes();
    let mut open_index = eq + 1;
    while open_index < len && matches!(bytes[open_index], b' ' | b'\t' | b'\r') {
        open_index += 1;
    }
    if open_index >= len || !matches!(bytes[open_index], b'"' | b'\'') {
        return comment;
    }

    let quote = bytes[open_index] as char;
    let mut search_from = open_index + 1;
    while let Some(close) = find_unescaped_quote(line, quote, search_from) {
        let mut nxt = close + 1;
        while nxt < len && matches!(bytes[nxt], b' ' | b'\t' | b'\r') {
            nxt += 1;
        }
        if nxt >= len {
            return len;
        }
        if matches!(bytes[nxt], b'#' | b';') {
            return nxt;
        }
        search_from = close + 1;
    }

    // Unterminated quote: behave like core and cut at the first marker.
    comment
}

fn was_quoted(raw: &str) -> bool {
    let bytes = raw.as_bytes();
    bytes.len() >= 2 && bytes[0] == bytes[bytes.len() - 1] && matches!(bytes[0], b'"' | b'\'')
}

fn unquote(raw: &str) -> String {
    if !was_quoted(raw) {
        return raw.to_string();
    }
    let quote = raw.as_bytes()[0] as char;
    let inner = &raw[1..raw.len() - 1];
    let mut out = String::with_capacity(inner.len());
    let mut chars = inner.chars().peekable();
    while let Some(ch) = chars.next() {
        if ch == '\\' {
            if let Some(&next_ch) = chars.peek() {
                if next_ch == quote || next_ch == '\\' {
                    out.push(next_ch);
                    chars.next();
                    continue;
                }
            }
        }
        out.push(ch);
    }
    out
}

fn render_value(value: &str, raw_was_quoted: bool) -> String {
    let needs_quotes =
        raw_was_quoted || value.contains('#') || value.contains(';') || value != value.trim();
    if !needs_quotes {
        return value.to_string();
    }
    let mut escaped = String::with_capacity(value.len() + 2);
    escaped.push('"');
    for ch in value.chars() {
        match ch {
            '\\' => escaped.push_str("\\\\"),
            '"' => escaped.push_str("\\\""),
            other => escaped.push(other),
        }
    }
    escaped.push('"');
    escaped
}

#[derive(Debug, Clone, PartialEq, Eq)]
enum LineKind {
    Blank,
    Comment,
    Section,
    Entry,
    Malformed,
}

#[derive(Debug, Clone)]
struct LineInfo {
    kind: LineKind,
    section: String,
    key: String,
    raw_value: String,
    value: String,
    inline_comment: Option<String>,
    raw_start: usize,
    raw_end: usize,
    value_region_start: usize,
    value_region_end: usize,
}

impl LineInfo {
    fn simple(kind: LineKind) -> Self {
        Self {
            kind,
            section: String::new(),
            key: String::new(),
            raw_value: String::new(),
            value: String::new(),
            inline_comment: None,
            raw_start: 0,
            raw_end: 0,
            value_region_start: 0,
            value_region_end: 0,
        }
    }
}

fn analyze_line(raw_line: &str, line_no: usize, section: &str) -> LineInfo {
    let (offset, content) = if line_no == 0 && raw_line.starts_with(BOM) {
        let bom_len = BOM.len_utf8();
        (bom_len, &raw_line[bom_len..])
    } else {
        (0, raw_line)
    };

    if trim_ascii(content).is_empty() {
        return LineInfo::simple(LineKind::Blank);
    }

    let comment_start = find_comment_start(content);
    let region = &content[..comment_start];
    let stripped = trim_ascii(region);
    if stripped.is_empty() {
        return LineInfo::simple(LineKind::Comment);
    }

    if stripped.starts_with('[') {
        if stripped.len() >= 2 && stripped.ends_with(']') {
            let inner = trim_ascii(&stripped[1..stripped.len() - 1]);
            if !inner.is_empty() {
                let mut info = LineInfo::simple(LineKind::Section);
                info.section = inner.to_string();
                return info;
            }
        }
        return LineInfo::simple(LineKind::Malformed);
    }

    let eq = match region.find('=') {
        Some(idx) => idx,
        None => return LineInfo::simple(LineKind::Malformed),
    };
    let key = trim_ascii(&region[..eq]);
    if key.is_empty() {
        return LineInfo::simple(LineKind::Malformed);
    }

    let value_region_start = eq + 1;
    let raw_region = &region[value_region_start..];
    let raw_value = trim_ascii(raw_region);
    let (raw_start, raw_end) = if !raw_value.is_empty() {
        let leading = raw_region.len() - raw_region.trim_start_matches(is_ws).len();
        let start = offset + value_region_start + leading;
        (start, start + raw_value.len())
    } else {
        let start = offset + value_region_start;
        (start, start)
    };

    let abs_comment_start = offset + comment_start;
    let inline_comment = if comment_start < content.len() {
        Some(raw_line[abs_comment_start..].to_string())
    } else {
        None
    };

    LineInfo {
        kind: LineKind::Entry,
        section: section.to_string(),
        key: key.to_string(),
        raw_value: raw_value.to_string(),
        value: unquote(raw_value),
        inline_comment,
        raw_start,
        raw_end,
        value_region_start: offset + value_region_start,
        value_region_end: abs_comment_start,
    }
}

fn validate_key(key: &str) -> ViseResult<String> {
    let cleaned = key.trim_matches(|c| c == ' ' || c == '\t');
    if cleaned.is_empty() {
        return Err(ViseError::ini("INI key must not be empty"));
    }
    if cleaned.contains('=')
        || cleaned
            .chars()
            .any(|ch| (ch as u32) < 0x20 || (ch as u32) == 0x7F || matches!(ch, '\u{2028}' | '\u{2029}'))
    {
        return Err(ViseError::ini(format!("Invalid INI key: {:?}", key)));
    }
    Ok(cleaned.to_string())
}

fn validate_section(section: &str) -> ViseResult<String> {
    let cleaned = section.trim_matches(|c| c == ' ' || c == '\t');
    if cleaned.is_empty() {
        return Ok(DEFAULT_SECTION.to_string());
    }
    if cleaned.chars().any(|ch| {
        (ch as u32) < 0x20
            || (ch as u32) == 0x7F
            || matches!(ch, '[' | ']' | '\u{2028}' | '\u{2029}')
    }) {
        return Err(ViseError::ini(format!("Invalid INI section: {:?}", section)));
    }
    Ok(cleaned.to_string())
}

fn validate_value(value: &str) -> ViseResult<()> {
    for ch in value.chars() {
        let code = ch as u32;
        if matches!(ch, '\r' | '\n' | '\u{2028}' | '\u{2029}') || code < 0x20 || code == 0x7F {
            return Err(ViseError::ini(
                "INI value must not contain newlines or control characters",
            ));
        }
    }
    Ok(())
}

fn dominant_newline(lines: &[(String, String)]) -> String {
    for (_content, ending) in lines {
        if !ending.is_empty() {
            return ending.clone();
        }
    }
    "\n".to_string()
}

fn temp_sibling_path(path: &Path) -> PathBuf {
    let mut os = path.as_os_str().to_os_string();
    os.push(".tmp");
    PathBuf::from(os)
}

/// Validate user-edited raw INI text before writing it to disk.
///
/// Accepts comments (`#`/`;`), blank lines, UTF-8 BOM, valid `[section]`
/// headers, and `key = value` assignments (including quoted values and empty
/// values). Rejects control characters, malformed section headers, unterminated
/// quotes, and lines missing `=`.
pub fn validate_raw_ini(text: &str) -> ViseResult<()> {
    let lines = split_lines(text);
    for (line_no, (raw_line, _ending)) in lines.iter().enumerate() {
        let content = if line_no == 0 {
            raw_line.strip_prefix(BOM).unwrap_or(raw_line)
        } else {
            raw_line.as_str()
        };

        for ch in content.chars() {
            let code = ch as u32;
            if (code < 0x20 && !matches!(ch, '\t' | '\r'))
                || code == 0x7F
                || matches!(ch, '\u{2028}' | '\u{2029}')
            {
                return Err(ViseError::ini(format!(
                    "Line {}: invalid control character in INI text",
                    line_no + 1
                )));
            }
        }

        if trim_ascii(content).is_empty() {
            continue;
        }

        let comment_start = find_comment_start(content);
        let region = &content[..comment_start];
        let stripped = trim_ascii(region);
        if stripped.is_empty() {
            continue;
        }

        if stripped.starts_with('[') {
            if !stripped.ends_with(']') || stripped.len() < 2 {
                return Err(ViseError::ini(format!(
                    "Line {}: malformed section header",
                    line_no + 1
                )));
            }
            let inner = trim_ascii(&stripped[1..stripped.len() - 1]);
            if inner.is_empty() || inner.contains('[') || inner.contains(']') {
                return Err(ViseError::ini(format!(
                    "Line {}: invalid section name",
                    line_no + 1
                )));
            }
            continue;
        }

        let eq = match region.find('=') {
            Some(idx) => idx,
            None => {
                return Err(ViseError::ini(format!(
                    "Line {}: expected 'key = value' or '[section]'",
                    line_no + 1
                )));
            }
        };

        let key = trim_ascii(&region[..eq]);
        if key.is_empty() {
            return Err(ViseError::ini(format!(
                "Line {}: missing key before '='",
                line_no + 1
            )));
        }

        // Check for unterminated quoted values.
        let value_raw = trim_ascii(&region[eq + 1..]);
        if let Some(first) = value_raw.chars().next() {
            if matches!(first, '"' | '\'') && find_unescaped_quote(value_raw, first, 1).is_none() {
                return Err(ViseError::ini(format!(
                    "Line {}: unterminated quoted value for key '{}'",
                    line_no + 1,
                    key
                )));
            }
        }
    }
    Ok(())
}

/// Lossless view and editor over a single INI document.
#[derive(Debug, Clone)]
pub struct IniDocument {
    lines: Vec<(String, String)>,
    line_ending: String,
    parsed: Vec<LineInfo>,
    entries: Vec<IniEntry>,
}

impl IniDocument {
    /// Parse INI text losslessly into an [`IniDocument`].
    ///
    /// Malformed lines are preserved verbatim and ignored during lookup.
    pub fn parse(text: &str) -> Self {
        let mut doc = Self {
            lines: split_lines(text),
            line_ending: "\n".to_string(),
            parsed: Vec::new(),
            entries: Vec::new(),
        };
        doc.reparse();
        doc
    }

    /// Load an INI file from disk losslessly.
    pub fn load(path: &Path) -> ViseResult<Self> {
        let bytes = fs::read(path)
            .map_err(|e| ViseError::ini(format!("Could not read {}: {}", path.display(), e)))?;
        let text = match String::from_utf8(bytes) {
            Ok(s) => s,
            Err(err) => String::from_utf8_lossy(err.as_bytes()).into_owned(),
        };
        Ok(Self::parse(&text))
    }

    fn reparse(&mut self) {
        self.line_ending = dominant_newline(&self.lines);
        let mut parsed = Vec::with_capacity(self.lines.len());
        let mut entries = Vec::new();
        let mut current_section = DEFAULT_SECTION.to_string();

        for (line_no, (content, _ending)) in self.lines.iter().enumerate() {
            let info = analyze_line(content, line_no, &current_section);
            match info.kind {
                LineKind::Section => {
                    current_section = info.section.clone();
                }
                LineKind::Entry => {
                    let raw = if line_no == 0 {
                        content.strip_prefix(BOM).unwrap_or(content).to_string()
                    } else {
                        content.clone()
                    };
                    entries.push(IniEntry {
                        section: info.section.clone(),
                        key: info.key.clone(),
                        value: info.value.clone(),
                        raw_value: info.raw_value.clone(),
                        line_no,
                        raw,
                        inline_comment: info.inline_comment.clone(),
                    });
                }
                _ => {}
            }
            parsed.push(info);
        }

        self.parsed = parsed;
        self.entries = entries;
    }

    fn find_effective(&self, section: &str, key: &str) -> Option<&IniEntry> {
        let sec_trimmed = trim_ascii(section);
        let section_key = ascii_lower(if sec_trimmed.is_empty() {
            DEFAULT_SECTION
        } else {
            sec_trimmed
        });
        let key_key = ascii_lower(trim_ascii(key));
        self.entries.iter().rev().find(|entry| {
            ascii_lower(&entry.section) == section_key && ascii_lower(&entry.key) == key_key
        })
    }

    /// Dominant line ending of the document (`"\r\n"` or `"\n"`).
    pub fn line_ending(&self) -> &str {
        &self.line_ending
    }

    /// All parsed assignments in document order (duplicates included).
    pub fn entries(&self) -> Vec<IniEntry> {
        self.entries.clone()
    }

    /// Deduplicated section names in document order, preserving original spelling.
    ///
    /// Includes `"vise"` when assignments appear before the first `[section]` header.
    pub fn sections(&self) -> Vec<String> {
        let mut seen: HashSet<String> = HashSet::new();
        let mut result: Vec<String> = Vec::new();
        let mut saw_header = false;
        let mut has_preheader_entry = false;

        for info in &self.parsed {
            match info.kind {
                LineKind::Section => {
                    saw_header = true;
                    let lowered = ascii_lower(&info.section);
                    if seen.insert(lowered) {
                        result.push(info.section.clone());
                    }
                }
                LineKind::Entry if !saw_header => {
                    has_preheader_entry = true;
                }
                _ => {}
            }
        }

        if has_preheader_entry && !seen.contains(&ascii_lower(DEFAULT_SECTION)) {
            result.insert(0, DEFAULT_SECTION.to_string());
        }
        result
    }

    /// Logical unquoted value of the effective (last) matching assignment.
    pub fn get(&self, section: &str, key: &str) -> Option<String> {
        self.find_effective(section, key).map(|e| e.value.clone())
    }

    /// Raw trimmed value (quotes preserved) of the effective matching assignment.
    pub fn raw_value(&self, section: &str, key: &str) -> Option<String> {
        self.find_effective(section, key)
            .map(|e| e.raw_value.clone())
    }

    /// Set `section/key` to `value` losslessly.
    ///
    /// Updates the effective (last) assignment in place while preserving
    /// indentation, key casing, spacing, quoting, and trailing inline comments.
    /// Inserts into the target section (or creates `[section]` at EOF) if absent.
    pub fn set(&mut self, section: &str, key: &str, value: &str) -> ViseResult<()> {
        let cleaned_section = validate_section(section)?;
        let cleaned_key = validate_key(key)?;
        validate_value(value)?;

        if let Some(entry_line_no) = self
            .find_effective(&cleaned_section, &cleaned_key)
            .map(|e| e.line_no)
        {
            let info = &self.parsed[entry_line_no];
            let (content, ending) = &self.lines[entry_line_no];
            let rendered = render_value(value, was_quoted(&info.raw_value));
            let new_content = if !info.raw_value.is_empty() {
                format!(
                    "{}{}{}",
                    &content[..info.raw_start],
                    rendered,
                    &content[info.raw_end..]
                )
            } else {
                let region = &content[info.value_region_start..info.value_region_end];
                if region.is_empty() {
                    format!(
                        "{} {}{}",
                        &content[..info.value_region_start],
                        rendered,
                        &content[info.value_region_end..]
                    )
                } else if info.value_region_end < content.len() {
                    let gap_after_eq = &region[..1];
                    let gap_before_comment = if region.len() > 1 { &region[1..] } else { " " };
                    format!(
                        "{}{}{}{}{}",
                        &content[..info.value_region_start],
                        gap_after_eq,
                        rendered,
                        gap_before_comment,
                        &content[info.value_region_end..]
                    )
                } else {
                    format!(
                        "{}{}{}{}",
                        &content[..info.value_region_start],
                        region,
                        rendered,
                        &content[info.value_region_end..]
                    )
                }
            };
            let ending_owned = ending.clone();
            self.lines[entry_line_no] = (new_content, ending_owned);
            self.reparse();
            return Ok(());
        }

        self.insert_new(&cleaned_section, &cleaned_key, value);
        Ok(())
    }

    fn insert_new(&mut self, section: &str, key: &str, value: &str) {
        let rendered = render_value(value, false);
        let new_content = format!("{} = {}", key, rendered);
        let newline = dominant_newline(&self.lines);
        let target_lower = ascii_lower(section);

        let mut header_index: Option<usize> = None;
        for (index, info) in self.parsed.iter().enumerate() {
            if info.kind == LineKind::Section && ascii_lower(&info.section) == target_lower {
                header_index = Some(index);
            }
        }

        match header_index {
            None => {
                if self.lines.is_empty() {
                    self.lines.push((format!("[{}]", section), newline));
                    self.lines.push((new_content, String::new()));
                } else if self.lines.last().map(|l| l.1.is_empty()).unwrap_or(false) {
                    // Preserve absent final newline.
                    if let Some(last) = self.lines.last_mut() {
                        last.1 = newline.clone();
                    }
                    self.lines.push((format!("[{}]", section), newline));
                    self.lines.push((new_content, String::new()));
                } else {
                    self.lines.push((format!("[{}]", section), newline.clone()));
                    self.lines.push((new_content, newline));
                }
            }
            Some(hdr_idx) => {
                let mut next_header = self.lines.len();
                for index in (hdr_idx + 1)..self.lines.len() {
                    if self.parsed[index].kind == LineKind::Section {
                        next_header = index;
                        break;
                    }
                }
                let mut insert_after = hdr_idx;
                for index in hdr_idx..next_header {
                    if !trim_ascii(&self.lines[index].0).is_empty() {
                        insert_after = index;
                    }
                }
                let ending = self.lines[insert_after].1.clone();
                if ending.is_empty() {
                    self.lines[insert_after].1 = newline;
                    self.lines.insert(insert_after + 1, (new_content, String::new()));
                } else {
                    self.lines.insert(insert_after + 1, (new_content, ending));
                }
            }
        }

        self.reparse();
    }

    /// Remove the effective assignment line for `section/key` if present.
    pub fn remove(&mut self, section: &str, key: &str) -> ViseResult<()> {
        let cleaned_section = validate_section(section)?;
        let cleaned_key = validate_key(key)?;
        if let Some(line_no) = self
            .find_effective(&cleaned_section, &cleaned_key)
            .map(|e| e.line_no)
        {
            self.lines.remove(line_no);
            self.reparse();
        }
        Ok(())
    }

    /// Replace values for every assignment (including duplicates) matching `predicate`.
    pub fn redact_keys<F>(&mut self, predicate: F, replacement: &str) -> ViseResult<()>
    where
        F: Fn(&str, &str) -> bool,
    {
        validate_value(replacement)?;
        let mut changed = false;
        for (line_no, info) in self.parsed.iter().enumerate() {
            if info.kind == LineKind::Entry
                && predicate(&info.section, &info.key)
                && !info.raw_value.is_empty()
            {
                let (content, ending) = &self.lines[line_no];
                let new_content = format!(
                    "{}{}{}",
                    &content[..info.raw_start],
                    replacement,
                    &content[info.raw_end..]
                );
                self.lines[line_no] = (new_content, ending.clone());
                changed = true;
            }
        }
        if changed {
            self.reparse();
        }
        Ok(())
    }

    /// Render the full INI document back to text byte-for-byte.
    pub fn render(&self) -> String {
        let total_len: usize = self.lines.iter().map(|(c, e)| c.len() + e.len()).sum();
        let mut out = String::with_capacity(total_len);
        for (content, ending) in &self.lines {
            out.push_str(content);
            out.push_str(ending);
        }
        out
    }

    /// Atomically save the rendered INI document via a sibling `.tmp` file + rename.
    pub fn save(&self, path: &Path) -> ViseResult<()> {
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent)?;
            }
        }
        let tmp_path = temp_sibling_path(path);
        let rendered = self.render();

        let write_result = (|| -> std::io::Result<()> {
            let mut file = File::create(&tmp_path)?;
            file.write_all(rendered.as_bytes())?;
            file.flush()?;
            file.sync_all()?;
            drop(file);
            fs::rename(&tmp_path, path)?;
            Ok(())
        })();

        if let Err(err) = write_result {
            let _ = fs::remove_file(&tmp_path);
            return Err(ViseError::ini(format!(
                "Could not save {}: {}",
                path.display(),
                err
            )));
        }
        Ok(())
    }
}

/// Convenience wrapper for [`IniDocument::parse`].
pub fn parse_ini(text: &str) -> IniDocument {
    IniDocument::parse(text)
}

/// Convenience wrapper to set a single INI value and return the updated text.
pub fn set_ini_value(text: &str, section: &str, key: &str, value: &str) -> ViseResult<String> {
    let mut doc = IniDocument::parse(text);
    doc.set(section, key, value)?;
    Ok(doc.render())
}

/// Convenience wrapper to remove a single INI key and return the updated text.
pub fn remove_ini_key(text: &str, section: &str, key: &str) -> ViseResult<String> {
    let mut doc = IniDocument::parse(text);
    doc.remove(section, key)?;
    Ok(doc.render())
}

#[cfg(test)]
mod tests {
    use super::*;
    use tempfile::TempDir;

    #[test]
    fn parse_and_case_insensitive_lookup() {
        let text = concat!(
            "# VISE config\n",
            "[vise]\n",
            "tick_hz = 60\n",
            "enable_overlay = true   # overlay on by default\n",
            "[luau]\n",
            "max_scripts = 64\n",
            "[dev_bridge]\n",
            "token = \"ab#cd;ef\" # secret\n",
        );
        let doc = IniDocument::parse(text);
        assert_eq!(doc.render(), text);
        assert_eq!(doc.sections(), vec!["vise", "luau", "dev_bridge"]);
        assert_eq!(doc.entries().len(), 4);

        assert_eq!(doc.get("vise", "tick_hz").as_deref(), Some("60"));
        assert_eq!(doc.get("VISE", "TICK_HZ").as_deref(), Some("60"));
        assert_eq!(doc.get("Dev_Bridge", "TOKEN").as_deref(), Some("ab#cd;ef"));
        assert_eq!(
            doc.raw_value("dev_bridge", "token").as_deref(),
            Some("\"ab#cd;ef\"")
        );
        assert_eq!(doc.get("vise", "missing"), None);

        let overlay = doc
            .entries()
            .into_iter()
            .find(|e| e.key == "enable_overlay")
            .unwrap();
        assert_eq!(
            overlay.inline_comment.as_deref(),
            Some("# overlay on by default")
        );
    }

    #[test]
    fn set_in_place_preserves_every_other_byte_bom_and_crlf() {
        let text = concat!(
            "\u{feff}# top comment\r\n",
            "[vise]\r\n",
            "TICK_HZ = 60   # keep me\r\n",
            "tick_hz = 30\r\n",
            "\r\n",
            "[dev_bridge]\r\n",
            "token = \"ab#cd;ef\" # note\r\n",
            "port=19660\r\n",
        );
        let mut doc = IniDocument::parse(text);
        assert_eq!(doc.line_ending(), "\r\n");

        doc.set("vise", "tick_hz", "120").unwrap();
        assert_eq!(doc.render(), text.replace("tick_hz = 30", "tick_hz = 120"));
        assert_eq!(doc.get("vise", "tick_hz").as_deref(), Some("120"));

        doc.set("dev_bridge", "token", "new value").unwrap();
        assert!(doc.render().contains("token = \"new value\" # note\r\n"));

        doc.set("dev_bridge", "port", "19777").unwrap();
        assert!(doc.render().contains("port=19777\r\n"));
        assert!(doc.render().starts_with("\u{feff}# top comment\r\n[vise]\r\n"));
    }

    #[test]
    fn set_preserves_spacing_indentation_and_comments() {
        let text = "[vise]\n  key    =    old     # comment\n";
        let out = set_ini_value(text, "vise", "key", "new").unwrap();
        assert_eq!(out, "[vise]\n  key    =    new     # comment\n");
    }

    #[test]
    fn set_quotes_when_needed_and_roundtrips() {
        let base = "[vise]\nkey = old\n";
        for val in ["a#b", "a;b", " padded ", "  both  "] {
            let out = set_ini_value(base, "vise", "key", val).unwrap();
            assert!(out.starts_with("[vise]\nkey = \""));
            assert_eq!(IniDocument::parse(&out).get("vise", "key").as_deref(), Some(val));
        }

        // Existing quoting is preserved even for simple values.
        assert_eq!(
            set_ini_value("[vise]\nkey = \"old\"\n", "vise", "key", "new").unwrap(),
            "[vise]\nkey = \"new\"\n"
        );
        assert_eq!(
            set_ini_value("[vise]\nkey = 'old'\n", "vise", "key", "new").unwrap(),
            "[vise]\nkey = \"new\"\n"
        );

        // Backslashes and quotes are escaped and round-trip.
        let tricky = "a#b\"c\\d";
        let out = set_ini_value(base, "vise", "key", tricky).unwrap();
        assert_eq!(out, "[vise]\nkey = \"a#b\\\"c\\\\d\"\n");
        assert_eq!(
            IniDocument::parse(&out).get("vise", "key").as_deref(),
            Some(tricky)
        );
    }

    #[test]
    fn set_inserts_into_existing_and_creates_missing_sections() {
        let text = "[vise]\ntick_hz = 60\n\n[luau]\nmax_scripts = 64\n";
        let out = set_ini_value(text, "VISE", "game_tick", "frame").unwrap();
        assert_eq!(
            out,
            "[vise]\ntick_hz = 60\ngame_tick = frame\n\n[luau]\nmax_scripts = 64\n"
        );

        let out_missing = set_ini_value("[vise]\ntick_hz = 60", "luau", "max_scripts", "64").unwrap();
        assert_eq!(out_missing, "[vise]\ntick_hz = 60\n[luau]\nmax_scripts = 64");

        let out_crlf = set_ini_value("[vise]\r\ntick_hz = 60\r\n", "luau", "max_scripts", "64").unwrap();
        assert_eq!(out_crlf, "[vise]\r\ntick_hz = 60\r\n[luau]\r\nmax_scripts = 64\r\n");

        let out_empty = set_ini_value("", "vise", "tick_hz", "60").unwrap();
        assert_eq!(out_empty, "[vise]\ntick_hz = 60");
    }

    #[test]
    fn empty_value_region_and_preheader_keys_and_bom() {
        assert_eq!(
            set_ini_value("[vise]\nkey = # c\n", "vise", "key", "5").unwrap(),
            "[vise]\nkey = 5 # c\n"
        );
        assert_eq!(
            set_ini_value("[vise]\nkey =   # c\n", "vise", "key", "5").unwrap(),
            "[vise]\nkey = 5  # c\n"
        );
        assert_eq!(
            set_ini_value("[vise]\nkey =", "vise", "key", "5").unwrap(),
            "[vise]\nkey = 5"
        );

        let mut doc = IniDocument::parse("\u{feff}key = old\n");
        assert_eq!(doc.get("vise", "key").as_deref(), Some("old"));
        assert_eq!(doc.entries()[0].raw, "key = old");
        doc.set("vise", "key", "new").unwrap();
        assert_eq!(doc.render(), "\u{feff}key = new\n");
    }

    #[test]
    fn remove_and_malformed_lines() {
        let text = "[vise]\nnot a setting\ndup = 1\nDUP = 2 # second\nvalid = 1\n";
        let mut doc = IniDocument::parse(text);
        assert_eq!(doc.get("vise", "dup").as_deref(), Some("2"));
        doc.remove("vise", "dup").unwrap();
        assert_eq!(doc.get("vise", "dup").as_deref(), Some("1"));
        assert!(doc.render().contains("not a setting\n"));
        doc.remove("vise", "nonexistent").unwrap();
    }

    #[test]
    fn rejects_control_chars_and_invalid_keys() {
        let base = "[vise]\na = 1\n";
        let mut doc = IniDocument::parse(base);
        for bad in ["a\nb", "a\rb", "a\tb", "a\0b", "a\x7fb", "a\u{2028}b"] {
            assert!(doc.set("vise", "a", bad).is_err());
            assert_eq!(doc.render(), base);
        }
        assert!(doc.set("vise", "", "x").is_err());
        assert!(doc.set("vise", "bad=key", "x").is_err());
        assert!(doc.set("bad[sec]", "a", "x").is_err());
        // Empty section falls back to [vise].
        doc.set("", "b", "2").unwrap();
        assert_eq!(doc.render(), "[vise]\na = 1\nb = 2\n");
    }

    #[test]
    fn validate_raw_ini_accepts_valid_and_rejects_broken() {
        let valid = "\u{feff}# header\r\n[vise]\r\ntick_hz = 60 ; comment\r\ntoken = \"a#b\\\"c\" # note\r\nempty =\r\n";
        assert!(validate_raw_ini(valid).is_ok());
        assert!(validate_raw_ini("").is_ok());

        assert!(validate_raw_ini("[broken\n").is_err());
        assert!(validate_raw_ini("[]\n").is_err());
        assert!(validate_raw_ini("[a[b]]\n").is_err());
        assert!(validate_raw_ini("[vise]\nno_equals_here\n").is_err());
        assert!(validate_raw_ini("[vise]\n= missing_key\n").is_err());
        assert!(validate_raw_ini("[vise]\nkey = \"unclosed\n").is_err());
        assert!(validate_raw_ini("[vise]\nkey = val\0ue\n").is_err());
    }

    #[test]
    fn load_and_atomic_save_roundtrip() {
        let dir = TempDir::new().unwrap();
        let path = dir.path().join("nested").join("vise.ini");
        let mut doc = IniDocument::parse("[vise]\r\ntick_hz = 60 # fps\r\n");
        doc.set("vise", "tick_hz", "120").unwrap();
        doc.save(&path).unwrap();

        assert!(!temp_sibling_path(&path).exists());
        let loaded = IniDocument::load(&path).unwrap();
        assert_eq!(loaded.render(), "[vise]\r\ntick_hz = 120 # fps\r\n");
        assert_eq!(loaded.get("vise", "tick_hz").as_deref(), Some("120"));
    }
}
