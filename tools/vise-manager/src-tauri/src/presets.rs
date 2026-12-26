//! `vise.xml_preset.v1` preset discovery, state persistence, and `.vpatch.json`
//! multi-mod conflict detection.
//!
//! Direct 1-to-1 Rust port of `vise_manager/presets.py`, mirroring
//! `plugins/vise-vfs/src/xml_preset_registry.hpp` (`PresetRegistry`) and
//! `tools/vpatch_check.py conflicts`.

use crate::models::{
    PresetConflict, PresetInfo, ViseError, ViseResult, PRESET_MANIFEST_SCHEMA,
    PRESET_STATE_SCHEMA, XML_PATCH_SCHEMA,
};
use serde::de::{self, DeserializeSeed, MapAccess, SeqAccess, Visitor};
use serde::Serialize;
use serde_json::{Map, Number, Value};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fmt;
use std::fs::{self, File};
use std::io::Write;
use std::path::{Path, PathBuf};

pub const PRESET_MANIFEST_NAME: &str = "preset.json";
pub const PRESET_STATE_NAME: &str = ".vise_presets.json";
pub const PRESET_STATE_TMP_NAME: &str = ".vise_presets.json.tmp";
pub const MAX_MANIFEST_BYTES: usize = 64 * 1024;
pub const MAX_DISCOVERY_DEPTH: usize = 8;
pub const MAX_PRESET_JSON_DEPTH: usize = 8;
pub const MAX_PRESET_JSON_ARRAY: usize = 256;

// --- vise.xml_patch.v1 validation limits (mirrors tools/vpatch_check.py) ---

pub const MAX_DOCUMENT_BYTES: usize = 16 * 1024 * 1024;
pub const MAX_OPS: usize = 4096;
pub const MAX_XML_DEPTH: usize = 128;
pub const MAX_JSON_DEPTH: usize = 64;
pub const MAX_XML_NODES: usize = 262_144;
pub const MAX_ATTRS: usize = 256;
pub const INT_MIN: i64 = -2_147_483_648;
pub const INT_MAX: i64 = 2_147_483_647;

const PATCH_OPS: &[&str] = &[
    "set_attr",
    "scale_attr",
    "add_attr",
    "set_text",
    "bitset_set",
    "bitset_clear",
    "append_child",
    "remove_node",
    "upsert_item",
];

const STRING_OP_FIELDS: &[&str] = &[
    "attr",
    "value",
    "xml",
    "mask",
    "dedupe_text",
    "dedupe_child",
    "dedupe_value",
    "match_child",
    "match_value",
];

const NUMBER_OP_FIELDS: &[&str] = &["factor", "delta", "min", "max"];

// ---------------------------------------------------------------------------
// High-level runner_dir API
// ---------------------------------------------------------------------------

/// Discover and resolve all XML presets under `<runner_dir>/mods` and active
/// `<runner_dir>/packages/*/patches`.
pub fn list_presets(runner_dir: &Path) -> ViseResult<Vec<PresetInfo>> {
    let mods_root = runner_dir.join("mods");
    let packages_root = runner_dir.join("packages");
    Ok(scan_presets(&mods_root, Some(&packages_root)))
}

/// Toggle one preset (enforcing radio-group exclusion), persist
/// `<runner_dir>/mods/.vise_presets.json`, and return the refreshed presets
/// alongside detected patch conflicts.
pub fn toggle_preset(
    runner_dir: &Path,
    preset_id: &str,
    enabled: bool,
) -> ViseResult<(Vec<PresetInfo>, Vec<PresetConflict>)> {
    let mods_root = runner_dir.join("mods");
    let packages_root = runner_dir.join("packages");
    let presets = set_preset_enabled(&mods_root, preset_id, enabled, Some(&packages_root))?;
    let conflicts = detect_patch_conflicts(&mods_root, false, Some(&packages_root));
    Ok((presets, conflicts))
}

/// Detect destructive multi-mod `.vpatch.json` overlaps across `<runner_dir>/mods`
/// and active `<runner_dir>/packages/*/patches`.
pub fn detect_conflicts(runner_dir: &Path) -> ViseResult<Vec<PresetConflict>> {
    let mods_root = runner_dir.join("mods");
    let packages_root = runner_dir.join("packages");
    Ok(detect_patch_conflicts(&mods_root, false, Some(&packages_root)))
}

/// Detect conflicts considering only active standalone patches and enabled presets.
pub fn detect_enabled_conflicts(runner_dir: &Path) -> ViseResult<Vec<PresetConflict>> {
    let mods_root = runner_dir.join("mods");
    let packages_root = runner_dir.join("packages");
    Ok(detect_patch_conflicts(&mods_root, true, Some(&packages_root)))
}

// ---------------------------------------------------------------------------
// Low-level string / filesystem helpers
// ---------------------------------------------------------------------------

fn ascii_lower(text: &str) -> String {
    text.chars()
        .map(|ch| {
            if ch.is_ascii_uppercase() {
                (ch as u8 + 32) as char
            } else {
                ch
            }
        })
        .collect()
}

fn contains_control(text: &str) -> bool {
    text.bytes().any(|b| b < 0x20 || b == 0x7F)
}

fn trim_ws(text: &str) -> &str {
    text.trim_matches(|c| matches!(c, ' ' | '\t' | '\r' | '\n'))
}

fn is_link(path: &Path) -> bool {
    let Ok(meta) = fs::symlink_metadata(path) else {
        return false;
    };
    if meta.file_type().is_symlink() {
        return true;
    }
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        use std::os::windows::fs::MetadataExt;
        use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
        use windows_sys::Win32::Storage::FileSystem::{
            FindClose, FindFirstFileW, FILE_ATTRIBUTE_REPARSE_POINT, WIN32_FIND_DATAW,
        };
        const IO_REPARSE_TAG_MOUNT_POINT: u32 = 0xA000_0003;
        const IO_REPARSE_TAG_SYMLINK: u32 = 0xA000_000C;

        if (meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT) != 0 {
            let mut wide: Vec<u16> = path.as_os_str().encode_wide().collect();
            while wide.len() > 3
                && (*wide.last().unwrap() == b'\\' as u16 || *wide.last().unwrap() == b'/' as u16)
            {
                wide.pop();
            }
            wide.push(0);
            let mut data: WIN32_FIND_DATAW = unsafe { std::mem::zeroed() };
            let handle = unsafe { FindFirstFileW(wide.as_ptr(), &mut data) };
            if handle != INVALID_HANDLE_VALUE {
                unsafe { FindClose(handle) };
                return data.dwReserved0 == IO_REPARSE_TAG_SYMLINK
                    || data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
            }
        }
    }
    false
}

fn path_to_posix(path: &Path) -> String {
    let mut parts: Vec<String> = Vec::new();
    for comp in path.components() {
        use std::path::Component;
        match comp {
            Component::Normal(s) => parts.push(s.to_string_lossy().into_owned()),
            Component::CurDir => {}
            Component::ParentDir => parts.push("..".to_string()),
            Component::RootDir | Component::Prefix(_) => {}
        }
    }
    parts.join("/")
}

// ---------------------------------------------------------------------------
// Strict preset/state JSON parser (rejects duplicate keys, depth >= 8, arrays > 256)
// ---------------------------------------------------------------------------

struct StrictJsonSeed {
    depth: usize,
}

impl<'de> DeserializeSeed<'de> for StrictJsonSeed {
    type Value = Value;

    fn deserialize<D>(self, deserializer: D) -> Result<Self::Value, D::Error>
    where
        D: serde::Deserializer<'de>,
    {
        deserializer.deserialize_any(StrictJsonVisitor { depth: self.depth })
    }
}

struct StrictJsonVisitor {
    depth: usize,
}

impl<'de> Visitor<'de> for StrictJsonVisitor {
    type Value = Value;

    fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("any valid JSON value")
    }

    fn visit_bool<E>(self, v: bool) -> Result<Value, E> {
        Ok(Value::Bool(v))
    }

    fn visit_i64<E>(self, v: i64) -> Result<Value, E> {
        Ok(Value::Number(v.into()))
    }

    fn visit_u64<E>(self, v: u64) -> Result<Value, E> {
        Ok(Value::Number(v.into()))
    }

    fn visit_f64<E>(self, v: f64) -> Result<Value, E>
    where
        E: de::Error,
    {
        if !v.is_finite() {
            return Err(E::custom("non-finite float"));
        }
        Number::from_f64(v)
            .map(Value::Number)
            .ok_or_else(|| E::custom("invalid float"))
    }

    fn visit_str<E>(self, v: &str) -> Result<Value, E> {
        Ok(Value::String(v.to_owned()))
    }

    fn visit_string<E>(self, v: String) -> Result<Value, E> {
        Ok(Value::String(v))
    }

    fn visit_none<E>(self) -> Result<Value, E> {
        Ok(Value::Null)
    }

    fn visit_unit<E>(self) -> Result<Value, E> {
        Ok(Value::Null)
    }

    fn visit_seq<A>(self, mut seq: A) -> Result<Value, A::Error>
    where
        A: SeqAccess<'de>,
    {
        if self.depth >= MAX_PRESET_JSON_DEPTH {
            return Err(de::Error::custom("array nesting exceeds limit"));
        }
        let mut vec = Vec::new();
        while let Some(elem) = seq.next_element_seed(StrictJsonSeed {
            depth: self.depth + 1,
        })? {
            if vec.len() >= MAX_PRESET_JSON_ARRAY {
                return Err(de::Error::custom("array exceeds limit"));
            }
            vec.push(elem);
        }
        Ok(Value::Array(vec))
    }

    fn visit_map<A>(self, mut map: A) -> Result<Value, A::Error>
    where
        A: MapAccess<'de>,
    {
        if self.depth >= MAX_PRESET_JSON_DEPTH {
            return Err(de::Error::custom("object nesting exceeds limit"));
        }
        let mut obj = Map::new();
        while let Some(key) = map.next_key::<String>()? {
            if obj.contains_key(&key) {
                return Err(de::Error::custom("duplicate object key"));
            }
            let val = map.next_value_seed(StrictJsonSeed {
                depth: self.depth + 1,
            })?;
            obj.insert(key, val);
        }
        Ok(Value::Object(obj))
    }
}

fn parse_preset_json(raw: &str) -> Option<Value> {
    let trimmed = raw.strip_prefix('\u{FEFF}').unwrap_or(raw);
    let mut de = serde_json::Deserializer::from_str(trimmed);
    let val = StrictJsonSeed { depth: 0 }.deserialize(&mut de).ok()?;
    de.end().ok()?;
    Some(val)
}

// ---------------------------------------------------------------------------
// Preset manifests, discovery and state
// ---------------------------------------------------------------------------

fn is_slug(text: &str) -> bool {
    let bytes = text.as_bytes();
    if bytes.is_empty() || bytes.len() > 64 {
        return false;
    }
    let first = bytes[0];
    if !(first.is_ascii_lowercase() || first.is_ascii_digit()) {
        return false;
    }
    bytes
        .iter()
        .all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'_')
}

fn valid_patch_filename(name: &str) -> bool {
    if name.is_empty() || name.len() > 180 || contains_control(name) {
        return false;
    }
    if name.contains('/') || name.contains('\\') || name.contains(':') {
        return false;
    }
    if name == "." || name == ".." || name.contains("..") {
        return false;
    }
    const SUFFIX: &str = ".vpatch.json";
    if name.len() <= SUFFIX.len() {
        return false;
    }
    let tail = &name[name.len() - SUFFIX.len()..];
    ascii_lower(tail) == SUFFIX
}

fn read_limited(path: &Path) -> Option<String> {
    if is_link(path) {
        return None;
    }
    let meta = fs::symlink_metadata(path).ok()?;
    if !meta.file_type().is_file() || meta.len() > MAX_MANIFEST_BYTES as u64 {
        return None;
    }
    let data = fs::read(path).ok()?;
    if data.len() > MAX_MANIFEST_BYTES {
        return None;
    }
    String::from_utf8(data).ok()
}

fn parse_manifest(raw: &str, preset_dir: &Path, relative_dir: String) -> Option<PresetInfo> {
    let root = parse_preset_json(raw)?;
    let obj = root.as_object()?;

    let schema = obj.get("schema")?.as_str()?;
    if schema != PRESET_MANIFEST_SCHEMA {
        return None;
    }

    let preset_id = obj.get("id")?.as_str()?;
    if !is_slug(preset_id) {
        return None;
    }

    let title = obj.get("title")?.as_str()?;
    if title.is_empty() || title.len() > 255 || contains_control(title) {
        return None;
    }

    let mut description = String::new();
    if let Some(raw_desc) = obj.get("description") {
        let s = raw_desc.as_str()?;
        if s.len() > 1024 || contains_control(s) {
            return None;
        }
        description = s.to_string();
    }

    let mut group = String::new();
    if let Some(raw_group) = obj.get("group") {
        let s = raw_group.as_str()?;
        if !s.is_empty() && !is_slug(s) {
            return None;
        }
        group = s.to_string();
    }

    let mut default_enabled = true;
    if let Some(raw_default) = obj.get("default_enabled") {
        default_enabled = raw_default.as_bool()?;
    }

    let mut conflicts_with = Vec::new();
    if let Some(Value::Array(arr)) = obj.get("conflicts_with") {
        for item in arr {
            if let Some(s) = item.as_str() {
                conflicts_with.push(s.to_string());
            }
        }
    }

    let raw_patches = obj.get("patches")?.as_array()?;
    if raw_patches.is_empty() {
        return None;
    }
    let mut patches: Vec<String> = Vec::with_capacity(raw_patches.len());
    for item in raw_patches {
        let name = item.as_str()?;
        if !valid_patch_filename(name) {
            return None;
        }
        if patches.iter().any(|existing| existing == name) {
            return None;
        }
        patches.push(name.to_string());
    }

    let missing_patches: Vec<String> = patches
        .iter()
        .filter(|name| !preset_dir.join(name.as_str()).is_file())
        .cloned()
        .collect();

    Some(PresetInfo {
        id: preset_id.to_string(),
        title: title.to_string(),
        description,
        group,
        conflicts_with,
        default_enabled,
        enabled: default_enabled,
        preset_dir: preset_dir.to_path_buf(),
        relative_dir,
        patches,
        missing_patches,
    })
}

fn collect_manifests(directory: &Path, found: &mut Vec<PathBuf>, depth: usize) {
    if depth > MAX_DISCOVERY_DEPTH {
        return;
    }
    if is_link(directory) || !directory.is_dir() {
        return;
    }
    let Ok(rd) = fs::read_dir(directory) else {
        return;
    };
    for entry_res in rd {
        let Ok(entry) = entry_res else {
            continue;
        };
        let path = entry.path();
        if is_link(&path) {
            continue;
        }
        let Ok(meta) = fs::symlink_metadata(&path) else {
            continue;
        };
        let name = entry.file_name();
        let name_str = name.to_string_lossy();
        if meta.file_type().is_dir() {
            if name_str.starts_with('.') {
                continue;
            }
            collect_manifests(&path, found, depth + 1);
        } else if meta.file_type().is_file() && name_str == PRESET_MANIFEST_NAME {
            found.push(path);
        }
    }
}

fn enforce_radio_groups(presets: &mut [PresetInfo], explicit_on: &HashSet<String>) {
    let mut groups: HashMap<String, Vec<usize>> = HashMap::new();
    for (index, preset) in presets.iter().enumerate() {
        if !preset.group.is_empty() && preset.enabled {
            groups.entry(preset.group.clone()).or_default().push(index);
        }
    }
    for indexes in groups.values() {
        if indexes.len() < 2 {
            continue;
        }
        let mut keep = indexes[0];
        let mut saw_explicit = false;
        for &index in indexes {
            if explicit_on.contains(&presets[index].id) {
                if !saw_explicit || presets[index].id < presets[keep].id {
                    keep = index;
                    saw_explicit = true;
                }
            }
        }
        if !saw_explicit {
            for &index in indexes {
                if presets[index].id < presets[keep].id {
                    keep = index;
                }
            }
        }
        for &index in indexes {
            presets[index].enabled = index == keep;
        }
    }
}

fn load_state_overrides(mods_root: &Path) -> HashMap<String, bool> {
    let Some(raw) = read_limited(&mods_root.join(PRESET_STATE_NAME)) else {
        return HashMap::new();
    };
    let Some(root) = parse_preset_json(&raw) else {
        return HashMap::new();
    };
    let Some(obj) = root.as_object() else {
        return HashMap::new();
    };
    if obj.get("schema").and_then(Value::as_str) != Some(PRESET_STATE_SCHEMA) {
        return HashMap::new();
    }
    let Some(enabled) = obj.get("enabled").and_then(Value::as_object) else {
        return HashMap::new();
    };
    let mut overrides = HashMap::new();
    for (key, value) in enabled {
        if !is_slug(key) {
            continue;
        }
        if let Some(flag) = value.as_bool() {
            overrides.insert(key.clone(), flag);
        }
    }
    overrides
}

fn iter_active_package_patch_dirs(packages_root: Option<&Path>) -> Vec<(String, PathBuf)> {
    let Some(pkg_root) = packages_root else {
        return Vec::new();
    };
    if is_link(pkg_root) || !pkg_root.is_dir() {
        return Vec::new();
    }
    let Ok(rd) = fs::read_dir(pkg_root) else {
        return Vec::new();
    };
    let mut children: Vec<PathBuf> = rd.filter_map(|e| e.ok().map(|e| e.path())).collect();
    children.sort_by(|a, b| {
        let an = a
            .file_name()
            .map(|n| n.to_string_lossy().to_lowercase())
            .unwrap_or_default();
        let bn = b
            .file_name()
            .map(|n| n.to_string_lossy().to_lowercase())
            .unwrap_or_default();
        an.cmp(&bn)
    });

    let mut found = Vec::new();
    for child in children {
        let Some(name_os) = child.file_name() else {
            continue;
        };
        let name = name_os.to_string_lossy().into_owned();
        if name.starts_with('.') || is_link(&child) || !child.is_dir() {
            continue;
        }
        let patches_dir = child.join("patches");
        if is_link(&patches_dir) || !patches_dir.is_dir() {
            continue;
        }
        found.push((name, patches_dir));
    }
    found
}

/// Discover, validate, and resolve all presets under `mods_root` and optional
/// active `packages/<id>/patches/**`.
pub fn scan_presets(mods_root: &Path, packages_root: Option<&Path>) -> Vec<PresetInfo> {
    let has_mods = !is_link(mods_root) && mods_root.is_dir();
    let pkg_patch_dirs = iter_active_package_patch_dirs(packages_root);
    if !has_mods && pkg_patch_dirs.is_empty() {
        return Vec::new();
    }

    let mut manifests: Vec<(String, PathBuf)> = Vec::new();
    if has_mods {
        let mut found = Vec::new();
        collect_manifests(mods_root, &mut found, 0);
        found.sort_by(|a, b| {
            let ka = a
                .strip_prefix(mods_root)
                .map(path_to_posix)
                .unwrap_or_else(|_| path_to_posix(a));
            let kb = b
                .strip_prefix(mods_root)
                .map(path_to_posix)
                .unwrap_or_else(|_| path_to_posix(b));
            ka.cmp(&kb)
        });
        for path in found {
            let rel_parent = path
                .parent()
                .and_then(|p| p.strip_prefix(mods_root).ok())
                .map(path_to_posix)
                .unwrap_or_default();
            manifests.push((rel_parent, path));
        }
    }

    for (pkg_id, patches_dir) in pkg_patch_dirs {
        let mut pkg_found = Vec::new();
        collect_manifests(&patches_dir, &mut pkg_found, 0);
        pkg_found.sort_by(|a, b| {
            let ka = a
                .strip_prefix(&patches_dir)
                .map(path_to_posix)
                .unwrap_or_else(|_| path_to_posix(a));
            let kb = b
                .strip_prefix(&patches_dir)
                .map(path_to_posix)
                .unwrap_or_else(|_| path_to_posix(b));
            ka.cmp(&kb)
        });
        for path in pkg_found {
            let rel_parent = path
                .parent()
                .and_then(|p| p.strip_prefix(&patches_dir).ok())
                .map(path_to_posix)
                .unwrap_or_default();
            let suffix = if rel_parent.is_empty() {
                String::new()
            } else {
                format!("/{}", rel_parent)
            };
            manifests.push((format!("@pkg/{}/patches{}", pkg_id, suffix), path));
        }
    }

    let mut presets: Vec<PresetInfo> = Vec::new();
    let mut seen_ids: HashSet<String> = HashSet::new();
    for (relative_dir, path) in manifests {
        let Some(raw) = read_limited(&path) else {
            continue;
        };
        let Some(parent) = path.parent() else {
            continue;
        };
        let Some(preset) = parse_manifest(&raw, parent, relative_dir) else {
            continue;
        };
        if !seen_ids.insert(preset.id.clone()) {
            continue;
        }
        presets.push(preset);
    }

    let overrides = if has_mods {
        load_state_overrides(mods_root)
    } else {
        HashMap::new()
    };
    let mut explicit_on = HashSet::new();
    for preset in &mut presets {
        if let Some(&flag) = overrides.get(&preset.id) {
            preset.enabled = flag;
            if flag {
                explicit_on.insert(preset.id.clone());
            }
        }
    }
    enforce_radio_groups(&mut presets, &explicit_on);
    presets
}

#[derive(Serialize)]
struct PresetStatePayload<'a> {
    schema: &'a str,
    enabled: BTreeMap<&'a str, bool>,
}

/// Atomically write `mods/.vise_presets.json` in exact compact JSON shape:
/// `{"schema":"vise.xml_preset_state.v1","enabled":{...}}`.
pub fn save_preset_state(mods_root: &Path, presets: &[PresetInfo]) -> ViseResult<PathBuf> {
    if mods_root.exists() && !mods_root.is_dir() {
        return Err(ViseError::preset(format!(
            "Mods root is not a directory: '{}'",
            mods_root.display()
        )));
    }
    fs::create_dir_all(mods_root).map_err(|e| {
        ViseError::preset(format!(
            "Cannot create mods directory '{}': {}",
            mods_root.display(),
            e
        ))
    })?;

    let mut enabled = BTreeMap::new();
    for preset in presets {
        enabled.insert(preset.id.as_str(), preset.enabled);
    }
    let payload = PresetStatePayload {
        schema: PRESET_STATE_SCHEMA,
        enabled,
    };
    let body = serde_json::to_string(&payload)
        .map_err(|e| ViseError::preset(format!("Failed to serialize preset state: {}", e)))?;

    let destination = mods_root.join(PRESET_STATE_NAME);
    let temporary = mods_root.join(PRESET_STATE_TMP_NAME);
    let write_res: std::io::Result<()> = (|| {
        let mut handle = File::create(&temporary)?;
        handle.write_all(body.as_bytes())?;
        handle.flush()?;
        handle.sync_all()?;
        drop(handle);
        fs::rename(&temporary, &destination)?;
        Ok(())
    })();
    if let Err(err) = write_res {
        let _ = fs::remove_file(&temporary);
        return Err(ViseError::preset(format!(
            "Failed to write preset state '{}': {}",
            destination.display(),
            err
        )));
    }
    Ok(destination)
}

/// Enable or disable one preset, enforce radio-group mutual exclusion, persist
/// `mods/.vise_presets.json`, and return the refreshed preset list.
pub fn set_preset_enabled(
    mods_root: &Path,
    preset_id: &str,
    enabled: bool,
    packages_root: Option<&Path>,
) -> ViseResult<Vec<PresetInfo>> {
    let mut presets = scan_presets(mods_root, packages_root);
    let Some(target_idx) = presets.iter().position(|p| p.id == preset_id) else {
        return Err(ViseError::preset(format!(
            "Unknown preset id: '{}'",
            preset_id
        )));
    };
    let target_group = presets[target_idx].group.clone();
    presets[target_idx].enabled = enabled;
    if enabled && !target_group.is_empty() {
        for (idx, preset) in presets.iter_mut().enumerate() {
            if idx != target_idx && preset.group == target_group {
                preset.enabled = false;
            }
        }
    }
    save_preset_state(mods_root, &presets)?;
    Ok(scan_presets(mods_root, packages_root))
}

// ---------------------------------------------------------------------------
// vise.xml_patch.v1 parsing / validation (mirrors tools/vpatch_check.py)
// ---------------------------------------------------------------------------

fn parse_u64_strict(text: &str, base: u64) -> Option<u64> {
    if text.is_empty() || (base != 10 && base != 16) {
        return None;
    }
    let mut value: u64 = 0;
    for b in text.bytes() {
        let digit = match b {
            b'0'..=b'9' => (b - b'0') as u64,
            b'a'..=b'f' => (b - b'a' + 10) as u64,
            b'A'..=b'F' => (b - b'A' + 10) as u64,
            _ => return None,
        };
        if digit >= base {
            return None;
        }
        value = value.checked_mul(base)?.checked_add(digit)?;
    }
    Some(value)
}

fn parse_mask(text: &str) -> Option<u64> {
    let trimmed = trim_ws(text);
    if trimmed.is_empty() {
        return None;
    }
    if let Some(hex) = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
    {
        return parse_u64_strict(hex, 16);
    }
    parse_u64_strict(trimmed, 10)
}

fn is_mount_char(ch: char) -> bool {
    ch.is_ascii_alphanumeric() || matches!(ch, '_' | '.' | '-')
}

fn normalize_vfs_path(raw: &str) -> Option<String> {
    if raw.is_empty() || raw.len() > 1024 {
        return None;
    }
    let colon = raw.find(':')?;
    if colon == 0 || colon > 64 {
        return None;
    }
    let mount = &raw[..colon];
    if mount == "." || mount == ".." || !mount.chars().all(is_mount_char) {
        return None;
    }
    let rest = raw[colon + 1..].trim_start_matches(['/', '\\']);
    if rest.is_empty() {
        return None;
    }
    let mut parts: Vec<String> = Vec::new();
    for segment in rest.split(['/', '\\']) {
        if segment.is_empty() {
            continue;
        }
        if segment
            .bytes()
            .any(|b| b < 0x20 || b == 0x7F || b == b':')
        {
            return None;
        }
        if segment == "." {
            continue;
        }
        if segment == ".." {
            return None;
        }
        parts.push(ascii_lower(segment));
    }
    if parts.is_empty() {
        return None;
    }
    Some(format!("{}:/{}", ascii_lower(mount), parts.join("/")))
}

fn valid_selector_path(path: &str) -> bool {
    if path.is_empty() || path.len() > 4096 {
        return false;
    }
    let bytes = path.as_bytes();
    let len = bytes.len();
    let mut segments = 0usize;
    let mut index = 0usize;
    while index < len {
        if bytes[index] == b'/' {
            return false;
        }
        let start = index;
        while index < len && bytes[index] != b'/' && bytes[index] != b'[' {
            index += 1;
        }
        let tag = &path[start..index];
        if tag.is_empty() || tag.chars().count() > 1024 {
            return false;
        }
        if index < len && bytes[index] == b'[' {
            let Some(rel_end) = path[index + 1..].find(']') else {
                return false;
            };
            let end = index + 1 + rel_end;
            let body = &path[index + 1..end];
            index = end + 1;
            if body.is_empty() {
                return false;
            }
            if body.bytes().all(|b| b.is_ascii_digit()) {
                if body.len() > 1 && body.starts_with('0') {
                    return false;
                }
                if parse_u64_strict(body, 10).is_none() {
                    return false;
                }
            } else if body.starts_with("text()=") {
                // valid
            } else if body.starts_with('@') {
                match body.find('=') {
                    Some(pos) if pos > 1 => {}
                    _ => return false,
                }
            } else {
                match body.find('=') {
                    Some(pos) if pos > 0 => {}
                    _ => return false,
                }
            }
        }
        segments += 1;
        if index == len {
            break;
        }
        if bytes[index] != b'/' {
            return false;
        }
        index += 1;
        if index >= len {
            return false;
        }
    }
    (1..=MAX_XML_DEPTH).contains(&segments)
}

enum TopLevelNode {
    Text(String),
    Element,
    Other,
}

struct XmlFragmentValidator {
    chars: Vec<char>,
    index: usize,
    nodes: usize,
    top_level: Vec<TopLevelNode>,
    self_closing: bool,
    pending_name: String,
}

impl XmlFragmentValidator {
    fn new(text: &str) -> Self {
        Self {
            chars: text.chars().collect(),
            index: 0,
            nodes: 0,
            top_level: Vec::new(),
            self_closing: false,
            pending_name: String::new(),
        }
    }

    fn bump(&mut self) -> bool {
        self.nodes += 1;
        self.nodes <= MAX_XML_NODES
    }

    fn starts_with(&self, prefix: &str) -> bool {
        let mut i = self.index;
        for ch in prefix.chars() {
            if i >= self.chars.len() || self.chars[i] != ch {
                return false;
            }
            i += 1;
        }
        true
    }

    fn find_subseq(&self, needle: &str, from: usize) -> Option<usize> {
        let pat: Vec<char> = needle.chars().collect();
        if pat.is_empty() || from + pat.len() > self.chars.len() {
            return None;
        }
        for pos in from..=(self.chars.len() - pat.len()) {
            if self.chars[pos..pos + pat.len()] == pat[..] {
                return Some(pos);
            }
        }
        None
    }

    fn skip_ws(&mut self) {
        while self.index < self.chars.len()
            && matches!(self.chars[self.index], ' ' | '\t' | '\r' | '\n')
        {
            self.index += 1;
        }
    }

    fn read_name(&mut self) -> Option<String> {
        if self.index >= self.chars.len() {
            return None;
        }
        let ch = self.chars[self.index];
        let code = ch as u32;
        if !(ch.is_ascii_alphabetic() || ch == '_' || ch == ':' || code >= 0x80) {
            return None;
        }
        let start = self.index;
        self.index += 1;
        while self.index < self.chars.len() {
            let cur = self.chars[self.index];
            let cur_code = cur as u32;
            if !(cur.is_ascii_alphanumeric()
                || matches!(cur, '_' | ':' | '.' | '-')
                || cur_code >= 0x80)
            {
                break;
            }
            self.index += 1;
        }
        if self.index - start > 1024 {
            return None;
        }
        Some(self.chars[start..self.index].iter().collect())
    }

    fn read_entity(&mut self) -> Option<char> {
        let semi = self.find_subseq(";", self.index)?;
        if semi - self.index > 16 {
            return None;
        }
        let body: String = self.chars[self.index..semi].iter().collect();
        self.index = semi + 1;
        match body.as_str() {
            "amp" => return Some('&'),
            "lt" => return Some('<'),
            "gt" => return Some('>'),
            "quot" => return Some('"'),
            "apos" => return Some('\''),
            _ => {}
        }
        let rest = body.strip_prefix('#')?;
        let code = if let Some(hex) = rest.strip_prefix('x').or_else(|| rest.strip_prefix('X')) {
            parse_u64_strict(hex, 16)?
        } else {
            parse_u64_strict(rest, 10)?
        };
        if code == 0 || code > 0x10_FFFF || (0xD800..=0xDFFF).contains(&code) {
            return None;
        }
        char::from_u32(code as u32)
    }

    fn read_decoded(&mut self, terminator: char) -> Option<String> {
        let mut out = String::new();
        while self.index < self.chars.len() {
            let ch = self.chars[self.index];
            if ch == terminator {
                return Some(out);
            }
            if ch == '<' {
                return None;
            }
            if ch == '&' {
                self.index += 1;
                let decoded = self.read_entity()?;
                out.push(decoded);
                continue;
            }
            out.push(ch);
            self.index += 1;
        }
        if terminator == '<' {
            Some(out)
        } else {
            None
        }
    }

    fn parse_start_tag(&mut self) -> bool {
        if self.index >= self.chars.len() || self.chars[self.index] != '<' {
            return false;
        }
        self.index += 1;
        let Some(name) = self.read_name() else {
            return false;
        };
        self.pending_name = name;
        let mut attrs: Vec<String> = Vec::new();
        while self.index < self.chars.len() {
            self.skip_ws();
            if self.index >= self.chars.len() {
                return false;
            }
            let ch = self.chars[self.index];
            if ch == '>' {
                self.index += 1;
                self.self_closing = false;
                return true;
            }
            if ch == '/' {
                self.index += 1;
                if self.index >= self.chars.len() || self.chars[self.index] != '>' {
                    return false;
                }
                self.index += 1;
                self.self_closing = true;
                return true;
            }
            if attrs.len() >= MAX_ATTRS {
                return false;
            }
            let Some(attr_name) = self.read_name() else {
                return false;
            };
            if attrs.iter().any(|existing| existing == &attr_name) {
                return false;
            }
            attrs.push(attr_name);
            self.skip_ws();
            if self.index >= self.chars.len() || self.chars[self.index] != '=' {
                return false;
            }
            self.index += 1;
            self.skip_ws();
            if self.index >= self.chars.len()
                || (self.chars[self.index] != '"' && self.chars[self.index] != '\'')
            {
                return false;
            }
            let quote = self.chars[self.index];
            self.index += 1;
            if self.read_decoded(quote).is_none() {
                return false;
            }
            if self.index >= self.chars.len() || self.chars[self.index] != quote {
                return false;
            }
            self.index += 1;
        }
        false
    }

    fn parse(&mut self) -> bool {
        if self.chars.first() == Some(&'\u{FEFF}') || self.chars.contains(&'\0') {
            return false;
        }
        let mut stack: Vec<String> = Vec::new();
        self.top_level.clear();
        while self.index < self.chars.len() {
            if self.chars[self.index] != '<' {
                let Some(decoded) = self.read_decoded('<') else {
                    return false;
                };
                if !decoded.is_empty() {
                    if !self.bump() {
                        return false;
                    }
                    if stack.is_empty() {
                        self.top_level.push(TopLevelNode::Text(decoded));
                    }
                }
                continue;
            }
            if self.starts_with("<!--") {
                self.index += 4;
                let Some(end) = self.find_subseq("-->", self.index) else {
                    return false;
                };
                self.index = end + 3;
                if !self.bump() {
                    return false;
                }
                if stack.is_empty() {
                    self.top_level.push(TopLevelNode::Other);
                }
                continue;
            }
            if self.starts_with("<![CDATA[") {
                self.index += 9;
                let Some(end) = self.find_subseq("]]>", self.index) else {
                    return false;
                };
                self.index = end + 3;
                if !self.bump() {
                    return false;
                }
                if stack.is_empty() {
                    self.top_level.push(TopLevelNode::Other);
                }
                continue;
            }
            if self.starts_with("<?") {
                self.index += 2;
                let Some(end) = self.find_subseq("?>", self.index) else {
                    return false;
                };
                self.index = end + 2;
                if !self.bump() {
                    return false;
                }
                if stack.is_empty() {
                    self.top_level.push(TopLevelNode::Other);
                }
                continue;
            }
            if self.starts_with("</") {
                self.index += 2;
                let Some(name) = self.read_name() else {
                    return false;
                };
                self.skip_ws();
                if self.index >= self.chars.len() || self.chars[self.index] != '>' {
                    return false;
                }
                self.index += 1;
                if stack.last().map(|s| s.as_str()) != Some(name.as_str()) {
                    return false;
                }
                stack.pop();
                if stack.is_empty() {
                    self.top_level.push(TopLevelNode::Element);
                }
                continue;
            }
            if self.starts_with("<!") {
                let Some(end) = self.find_subseq(">", self.index) else {
                    return false;
                };
                self.index = end + 1;
                if !self.bump() {
                    return false;
                }
                if stack.is_empty() {
                    self.top_level.push(TopLevelNode::Other);
                }
                continue;
            }
            if !self.parse_start_tag() {
                return false;
            }
            if !self.bump() {
                return false;
            }
            if self.self_closing {
                if stack.is_empty() {
                    self.top_level.push(TopLevelNode::Element);
                }
                continue;
            }
            if stack.len() >= MAX_XML_DEPTH {
                return false;
            }
            stack.push(self.pending_name.clone());
        }
        stack.is_empty()
    }
}

fn valid_xml_fragment(fragment: &str) -> bool {
    if fragment.len() > MAX_DOCUMENT_BYTES {
        return false;
    }
    let mut validator = XmlFragmentValidator::new(fragment);
    if !validator.parse() {
        return false;
    }
    let mut found = false;
    for node in &validator.top_level {
        match node {
            TopLevelNode::Text(content) if trim_ws(content).is_empty() => continue,
            TopLevelNode::Element if !found => found = true,
            _ => return false,
        }
    }
    found
}

struct PatchOp {
    op: String,
    path: String,
    attr: String,
    has_attr: bool,
    has_value: bool,
    xml: String,
    has_xml: bool,
    mask: String,
    has_mask: bool,
    match_child: String,
    has_factor: bool,
    has_delta: bool,
    min_value: f64,
    has_min: bool,
    max_value: f64,
    has_max: bool,
}

struct PatchDocument {
    mod_name: String,
    priority: i32,
    target: String,
    source_path: String,
    ops: Vec<PatchOp>,
}

fn check_patch_json_tree(value: &Value, depth: usize) -> bool {
    match value {
        Value::Object(map) => {
            if depth >= MAX_JSON_DEPTH {
                return false;
            }
            map.values().all(|v| check_patch_json_tree(v, depth + 1))
        }
        Value::Array(arr) => {
            if depth >= MAX_JSON_DEPTH {
                return false;
            }
            arr.iter().all(|v| check_patch_json_tree(v, depth + 1))
        }
        Value::Number(num) => num.as_f64().map(|f| f.is_finite()).unwrap_or(false),
        _ => true,
    }
}

fn parse_op(val: &Value) -> Option<PatchOp> {
    let obj = val.as_object()?;
    for &key in STRING_OP_FIELDS {
        if let Some(field) = obj.get(key) {
            if !field.is_string() {
                return None;
            }
        }
    }

    let mut numbers: HashMap<&str, f64> = HashMap::new();
    for &key in NUMBER_OP_FIELDS {
        if let Some(field) = obj.get(key) {
            if field.is_boolean() {
                return None;
            }
            let num = field.as_f64()?;
            if !num.is_finite() {
                return None;
            }
            numbers.insert(key, num);
        }
    }

    let op_name = obj.get("op")?.as_str()?;
    let path = obj.get("path")?.as_str()?;
    if !PATCH_OPS.contains(&op_name) || !valid_selector_path(path) {
        return None;
    }

    let mut op = PatchOp {
        op: op_name.to_string(),
        path: path.to_string(),
        attr: String::new(),
        has_attr: false,
        has_value: false,
        xml: String::new(),
        has_xml: false,
        mask: String::new(),
        has_mask: false,
        match_child: String::new(),
        has_factor: false,
        has_delta: false,
        min_value: 0.0,
        has_min: false,
        max_value: 0.0,
        has_max: false,
    };

    if let Some(s) = obj.get("attr").and_then(Value::as_str) {
        op.has_attr = true;
        op.attr = s.to_string();
    }
    if obj.get("value").and_then(Value::as_str).is_some() {
        op.has_value = true;
    }
    if let Some(s) = obj.get("xml").and_then(Value::as_str) {
        op.has_xml = true;
        op.xml = s.to_string();
    }
    if let Some(s) = obj.get("mask").and_then(Value::as_str) {
        op.has_mask = true;
        op.mask = s.to_string();
    }
    if let Some(s) = obj.get("match_child").and_then(Value::as_str) {
        op.match_child = s.to_string();
    }
    if numbers.contains_key("factor") {
        op.has_factor = true;
    }
    if numbers.contains_key("delta") {
        op.has_delta = true;
    }
    if let Some(&v) = numbers.get("min") {
        op.min_value = v;
        op.has_min = true;
    }
    if let Some(&v) = numbers.get("max") {
        op.max_value = v;
        op.has_max = true;
    }

    match op_name {
        "set_attr" => {
            if !op.has_attr || op.attr.is_empty() || !op.has_value {
                return None;
            }
        }
        "scale_attr" => {
            if op.attr.is_empty() || !op.has_factor {
                return None;
            }
        }
        "add_attr" => {
            if op.attr.is_empty() || !op.has_delta {
                return None;
            }
        }
        "set_text" => {
            if !op.has_value {
                return None;
            }
        }
        "bitset_set" | "bitset_clear" => {
            if !op.has_mask || parse_mask(&op.mask).is_none() {
                return None;
            }
        }
        "append_child" => {
            if !op.has_xml || !valid_xml_fragment(&op.xml) {
                return None;
            }
        }
        "upsert_item" => {
            if op.match_child.is_empty() || !op.has_xml || !valid_xml_fragment(&op.xml) {
                return None;
            }
        }
        "remove_node" => {}
        _ => return None,
    }

    if op.has_min && op.has_max && op.min_value > op.max_value {
        return None;
    }
    Some(op)
}

fn parse_patch_document(source: &str, obj_val: &Value) -> Option<PatchDocument> {
    if source.contains('\0') || source.len() > 4096 {
        return None;
    }
    let obj = obj_val.as_object()?;
    if !check_patch_json_tree(obj_val, 0) {
        return None;
    }

    if obj.get("schema").and_then(Value::as_str) != Some(XML_PATCH_SCHEMA) {
        return None;
    }
    let mod_name = obj.get("mod")?.as_str()?;
    if mod_name.is_empty() || mod_name.len() > 256 {
        return None;
    }
    let target_raw = obj.get("target")?.as_str()?;
    let target = normalize_vfs_path(target_raw)?;

    let mut priority: i32 = 0;
    if let Some(raw_priority) = obj.get("priority") {
        if raw_priority.is_boolean() {
            return None;
        }
        let n = raw_priority.as_i64()?;
        if !(INT_MIN..=INT_MAX).contains(&n) {
            return None;
        }
        priority = n as i32;
    }

    let ops_arr = obj.get("ops")?.as_array()?;
    if ops_arr.len() > MAX_OPS {
        return None;
    }
    let mut ops = Vec::with_capacity(ops_arr.len());
    for item in ops_arr {
        ops.push(parse_op(item)?);
    }

    Some(PatchDocument {
        mod_name: mod_name.to_string(),
        priority,
        target,
        source_path: source.to_string(),
        ops,
    })
}

fn load_patch_file(path: &Path) -> Option<Value> {
    let data = fs::read(path).ok()?;
    if data.len() > MAX_DOCUMENT_BYTES {
        return None;
    }
    if data.starts_with(&[0xEF]) || data.contains(&0) {
        return None;
    }
    let text = String::from_utf8(data).ok()?;
    if text.starts_with('\u{FEFF}') || text.len() > MAX_DOCUMENT_BYTES {
        return None;
    }
    let root: Value = serde_json::from_str(&text).ok()?;
    if !root.is_object() {
        return None;
    }
    Some(root)
}

// ---------------------------------------------------------------------------
// Conflict detection (exact port of tools/vpatch_check.py find_conflicts)
// ---------------------------------------------------------------------------

struct BitTouch {
    mod_name: String,
    source: String,
    sets: u64,
    clears: u64,
    set_parts: Vec<(u64, String)>,
    clear_parts: Vec<(u64, String)>,
}

#[allow(clippy::too_many_arguments)]
fn note_destructive(
    conflicts: &mut Vec<PresetConflict>,
    writers: &mut HashMap<(String, String), (String, String)>,
    target: &str,
    path: &str,
    field_name: &str,
    mod_name: &str,
    source: &str,
    detail: &str,
) {
    let key = (path.to_string(), field_name.to_string());
    if let Some((prev_mod, prev_src)) = writers.get(&key) {
        if prev_mod != mod_name {
            conflicts.push(PresetConflict {
                target: target.to_string(),
                path: path.to_string(),
                field: field_name.to_string(),
                mod_a: prev_mod.clone(),
                mod_b: mod_name.to_string(),
                detail: detail.to_string(),
                source_a: prev_src.clone(),
                source_b: source.to_string(),
            });
        }
    }
    writers.insert(key, (mod_name.to_string(), source.to_string()));
}

#[allow(clippy::too_many_arguments)]
fn note_bits(
    conflicts: &mut Vec<PresetConflict>,
    touches_map: &mut HashMap<(String, String), Vec<BitTouch>>,
    target: &str,
    path: &str,
    field_name: &str,
    mod_name: &str,
    source: &str,
    setting: bool,
    mask: u64,
) {
    let key = (path.to_string(), field_name.to_string());
    let touches = touches_map.entry(key).or_default();

    for touch in touches.iter() {
        if touch.mod_name == mod_name {
            continue;
        }
        let overlap = if setting {
            mask & touch.clears
        } else {
            mask & touch.sets
        };
        if overlap != 0 {
            let parts = if setting {
                &touch.clear_parts
            } else {
                &touch.set_parts
            };
            let mut source_a = touch.source.clone();
            for (part_mask, part_source) in parts {
                if (part_mask & overlap) != 0 {
                    source_a = part_source.clone();
                    break;
                }
            }
            conflicts.push(PresetConflict {
                target: target.to_string(),
                path: path.to_string(),
                field: field_name.to_string(),
                mod_a: touch.mod_name.clone(),
                mod_b: mod_name.to_string(),
                detail: "bitset overlap".to_string(),
                source_a,
                source_b: source.to_string(),
            });
        }
    }

    for touch in touches.iter_mut() {
        if touch.mod_name == mod_name {
            if setting {
                touch.sets |= mask;
                touch.set_parts.push((mask, source.to_string()));
            } else {
                touch.clears |= mask;
                touch.clear_parts.push((mask, source.to_string()));
            }
            return;
        }
    }

    let mut created = BitTouch {
        mod_name: mod_name.to_string(),
        source: source.to_string(),
        sets: 0,
        clears: 0,
        set_parts: Vec::new(),
        clear_parts: Vec::new(),
    };
    if setting {
        created.sets = mask;
        created.set_parts.push((mask, source.to_string()));
    } else {
        created.clears = mask;
        created.clear_parts.push((mask, source.to_string()));
    }
    touches.push(created);
}

fn find_conflicts(docs: Vec<PatchDocument>) -> Vec<PresetConflict> {
    let mut grouped: BTreeMap<String, Vec<PatchDocument>> = BTreeMap::new();
    for doc in docs {
        grouped.entry(doc.target.clone()).or_default().push(doc);
    }

    let mut conflicts = Vec::new();
    for (target, mut target_docs) in grouped {
        let mut writers: HashMap<(String, String), (String, String)> = HashMap::new();
        let mut bits: HashMap<(String, String), Vec<BitTouch>> = HashMap::new();
        target_docs.sort_by(|a, b| {
            a.priority
                .cmp(&b.priority)
                .then_with(|| a.mod_name.cmp(&b.mod_name))
                .then_with(|| a.source_path.cmp(&b.source_path))
        });

        for doc in &target_docs {
            for op in &doc.ops {
                match op.op.as_str() {
                    "set_attr" => {
                        let field_name = format!("@{}", op.attr);
                        note_destructive(
                            &mut conflicts,
                            &mut writers,
                            &target,
                            &op.path,
                            &field_name,
                            &doc.mod_name,
                            &doc.source_path,
                            "set_attr",
                        );
                    }
                    "set_text" => {
                        note_destructive(
                            &mut conflicts,
                            &mut writers,
                            &target,
                            &op.path,
                            "#text",
                            &doc.mod_name,
                            &doc.source_path,
                            "set_text",
                        );
                    }
                    "remove_node" => {
                        note_destructive(
                            &mut conflicts,
                            &mut writers,
                            &target,
                            &op.path,
                            "#node",
                            &doc.mod_name,
                            &doc.source_path,
                            "remove_node",
                        );
                    }
                    "bitset_set" | "bitset_clear" => {
                        let field_name = if op.has_attr && !op.attr.is_empty() {
                            format!("@{}", op.attr)
                        } else {
                            "#text".to_string()
                        };
                        let Some(mask) = parse_mask(&op.mask) else {
                            continue;
                        };
                        note_bits(
                            &mut conflicts,
                            &mut bits,
                            &target,
                            &op.path,
                            &field_name,
                            &doc.mod_name,
                            &doc.source_path,
                            op.op == "bitset_set",
                            mask,
                        );
                    }
                    _ => {}
                }
            }
        }
    }
    conflicts
}

/// Report destructive multi-mod overlaps for parsed `.vpatch.json` documents.
pub fn patch_conflicts(documents: &[(String, Value)]) -> Vec<PresetConflict> {
    let mut parsed = Vec::new();
    for (source, payload) in documents {
        if let Some(doc) = parse_patch_document(source, payload) {
            parsed.push(doc);
        }
    }
    find_conflicts(parsed)
}

fn normalize_rel(rel: &str) -> String {
    let mut out = rel.replace('\\', "/");
    while out.starts_with('/') {
        out.remove(0);
    }
    if let Some(stripped) = out.strip_prefix("./") {
        out = stripped.to_string();
    }
    out
}

fn rel_has_dotdot_or_control(rel: &str) -> bool {
    if rel.is_empty() || contains_control(rel) {
        return true;
    }
    rel.split('/').any(|seg| matches!(seg, "" | "." | ".."))
}

fn is_patch_enabled(rel_path: &str, presets: &[PresetInfo]) -> bool {
    let normalized = normalize_rel(rel_path);
    if rel_has_dotdot_or_control(&normalized) {
        return false;
    }
    let mut owned = false;
    let mut enabled = false;
    for preset in presets {
        for file_name in &preset.patches {
            let full = if preset.relative_dir.is_empty() {
                file_name.clone()
            } else {
                format!("{}/{}", preset.relative_dir, file_name)
            };
            if full == normalized {
                owned = true;
                if preset.enabled {
                    enabled = true;
                }
            }
        }
    }
    if !owned {
        return true;
    }
    enabled
}

fn walk_vpatch_files(
    dir: &Path,
    base: &Path,
    skip_dot_dirs: bool,
    skip_link_files: bool,
    prefix: Option<&str>,
    out: &mut Vec<(String, PathBuf)>,
) {
    let Ok(rd) = fs::read_dir(dir) else {
        return;
    };
    let mut dir_entries: Vec<(String, PathBuf)> = Vec::new();
    let mut file_entries: Vec<(String, PathBuf)> = Vec::new();

    for entry_res in rd {
        let Ok(entry) = entry_res else {
            continue;
        };
        let path = entry.path();
        let name = entry.file_name().to_string_lossy().into_owned();
        let Ok(meta) = fs::symlink_metadata(&path) else {
            continue;
        };
        if meta.file_type().is_dir() && !is_link(&path) {
            if skip_dot_dirs && name.starts_with('.') {
                continue;
            }
            dir_entries.push((name, path));
        } else if meta.file_type().is_file() || (!skip_link_files && path.is_file()) {
            if skip_link_files && is_link(&path) {
                continue;
            }
            if name.ends_with(".vpatch.json") {
                file_entries.push((name, path));
            }
        }
    }

    dir_entries.sort_by(|a, b| a.0.cmp(&b.0));
    file_entries.sort_by(|a, b| a.0.cmp(&b.0));

    for (_name, full) in file_entries {
        let rel_inside = full
            .strip_prefix(base)
            .map(path_to_posix)
            .unwrap_or_else(|_| path_to_posix(&full));
        let relative = match prefix {
            Some(pfx) => format!("{}/{}", pfx, rel_inside),
            None => rel_inside,
        };
        out.push((relative, full));
    }

    for (_name, subdir) in dir_entries {
        walk_vpatch_files(&subdir, base, skip_dot_dirs, skip_link_files, prefix, out);
    }
}

/// Scan `mods_root` and optional active `packages/<id>/patches/**` for
/// destructive `.vpatch.json` conflicts.
pub fn detect_patch_conflicts(
    mods_root: &Path,
    enabled_only: bool,
    packages_root: Option<&Path>,
) -> Vec<PresetConflict> {
    let has_mods = !is_link(mods_root) && mods_root.is_dir();
    let pkg_patch_dirs = iter_active_package_patch_dirs(packages_root);
    if !has_mods && pkg_patch_dirs.is_empty() {
        return Vec::new();
    }

    let mut found_entries: Vec<(String, PathBuf)> = Vec::new();
    if has_mods {
        walk_vpatch_files(mods_root, mods_root, false, false, None, &mut found_entries);
    }
    for (pkg_id, patches_dir) in &pkg_patch_dirs {
        let prefix = format!("@pkg/{}/patches", pkg_id);
        walk_vpatch_files(
            patches_dir,
            patches_dir,
            true,
            true,
            Some(&prefix),
            &mut found_entries,
        );
    }
    if found_entries.is_empty() {
        return Vec::new();
    }

    let presets = if enabled_only {
        scan_presets(mods_root, packages_root)
    } else {
        Vec::new()
    };

    let mut documents: Vec<(String, Value)> = Vec::new();
    for (relative, path) in found_entries {
        if enabled_only && !is_patch_enabled(&relative, &presets) {
            continue;
        }
        if let Some(payload) = load_patch_file(&path) {
            documents.push((relative, payload));
        }
    }
    patch_conflicts(&documents)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn patch_doc(mod_name: &str, target: &str, ops: Value, priority: i32) -> Value {
        json!({
            "schema": XML_PATCH_SCHEMA,
            "mod": mod_name,
            "priority": priority,
            "target": target,
            "ops": ops,
        })
    }

    fn write_preset(
        root: &Path,
        rel_dir: &str,
        manifest: &Value,
        patches: &[(&str, Value)],
    ) -> PathBuf {
        let folder = if rel_dir.is_empty() {
            root.to_path_buf()
        } else {
            root.join(rel_dir)
        };
        fs::create_dir_all(&folder).unwrap();
        fs::write(folder.join("preset.json"), manifest.to_string()).unwrap();
        for (name, doc) in patches {
            fs::write(folder.join(name), doc.to_string()).unwrap();
        }
        folder
    }

    fn preset_manifest(id: &str, group: &str, default_enabled: bool, patches: &[&str]) -> Value {
        let mut obj = json!({
            "schema": PRESET_MANIFEST_SCHEMA,
            "id": id,
            "title": format!("Title {}", id),
            "default_enabled": default_enabled,
            "patches": patches,
        });
        if !group.is_empty() {
            obj.as_object_mut()
                .unwrap()
                .insert("group".into(), json!(group));
        }
        obj
    }

    #[test]
    fn scan_state_overlay_and_radio_exclusion() {
        let tmp = tempfile::tempdir().unwrap();
        let mods = tmp.path().join("mods");
        write_preset(
            &mods,
            "patches/alpha",
            &preset_manifest("alpha", "g", true, &["p.vpatch.json"]),
            &[],
        );
        write_preset(
            &mods,
            "patches/beta",
            &preset_manifest("beta", "g", true, &["p.vpatch.json"]),
            &[],
        );
        write_preset(
            &mods,
            "patches/gamma",
            &preset_manifest("gamma", "g", false, &["p.vpatch.json"]),
            &[],
        );
        write_preset(
            &mods,
            "patches/solo",
            &preset_manifest("solo", "", true, &["p.vpatch.json"]),
            &[],
        );

        let enabled_map = || -> BTreeMap<String, bool> {
            scan_presets(&mods, None)
                .into_iter()
                .map(|p| (p.id, p.enabled))
                .collect()
        };

        // Default: lowest id wins in group g
        assert_eq!(
            enabled_map(),
            BTreeMap::from([
                ("alpha".into(), true),
                ("beta".into(), false),
                ("gamma".into(), false),
                ("solo".into(), true),
            ])
        );

        // Explicit-on beta beats default-on alpha
        fs::write(
            mods.join(PRESET_STATE_NAME),
            json!({"schema": PRESET_STATE_SCHEMA, "enabled": {"beta": true}}).to_string(),
        )
        .unwrap();
        assert_eq!(
            enabled_map(),
            BTreeMap::from([
                ("alpha".into(), false),
                ("beta".into(), true),
                ("gamma".into(), false),
                ("solo".into(), true),
            ])
        );

        // Multiple explicit-on -> lowest id wins
        fs::write(
            mods.join(PRESET_STATE_NAME),
            json!({"schema": PRESET_STATE_SCHEMA, "enabled": {"alpha": true, "beta": true}})
                .to_string(),
        )
        .unwrap();
        assert_eq!(enabled_map()["alpha"], true);
        assert_eq!(enabled_map()["beta"], false);

        // Duplicate keys in state file -> ignored, falls back to defaults
        fs::write(
            mods.join(PRESET_STATE_NAME),
            r#"{"schema":"vise.xml_preset_state.v1","enabled":{"solo":true,"solo":false}}"#,
        )
        .unwrap();
        assert_eq!(enabled_map()["solo"], true);
    }

    #[test]
    fn manifest_validation_bom_depth_and_duplicates() {
        let tmp = tempfile::tempdir().unwrap();
        let mods = tmp.path().join("mods");
        let good_patch = patch_doc("good", "common:/data/x.meta", json!([]), 0);

        write_preset(
            &mods,
            "patches/good",
            &preset_manifest("good", "", true, &["patch.vpatch.json"]),
            &[("patch.vpatch.json", good_patch.clone())],
        );
        // BOM manifest allowed
        let bom_dir = mods.join("patches/bom");
        fs::create_dir_all(&bom_dir).unwrap();
        let mut bom_bytes = b"\xEF\xBB\xBF".to_vec();
        bom_bytes.extend_from_slice(
            preset_manifest("bom", "", true, &["patch.vpatch.json"])
                .to_string()
                .as_bytes(),
        );
        fs::write(bom_dir.join("preset.json"), bom_bytes).unwrap();
        fs::write(bom_dir.join("patch.vpatch.json"), good_patch.to_string()).unwrap();

        // Duplicate id: dup_a wins over dup_z
        write_preset(
            &mods,
            "patches/dup_a",
            &preset_manifest("dupid", "", true, &["patch.vpatch.json"]),
            &[],
        );
        write_preset(
            &mods,
            "patches/dup_z",
            &preset_manifest("dupid", "", true, &["patch.vpatch.json"]),
            &[],
        );

        // Duplicate JSON key rejected
        let dup_key_dir = mods.join("patches/invalid_dup_key");
        fs::create_dir_all(&dup_key_dir).unwrap();
        fs::write(
            dup_key_dir.join("preset.json"),
            r#"{"schema":"vise.xml_preset.v1","id":"dup-key","id":"dup-key","title":"T","patches":["a.vpatch.json"]}"#,
        )
        .unwrap();

        // Dot dir skipped
        write_preset(
            &mods,
            "patches/.hidden",
            &preset_manifest("dot-hidden", "", true, &["p.vpatch.json"]),
            &[],
        );

        // Depth 8 ok, depth 9 skipped
        let deep_ok = "patches/l1/l2/l3/l4/l5/l6/l7";
        let deep_no = "patches/m1/m2/m3/m4/m5/m6/m7/m8";
        write_preset(
            &mods,
            deep_ok,
            &preset_manifest("deep-ok", "", true, &["p.vpatch.json"]),
            &[],
        );
        write_preset(
            &mods,
            deep_no,
            &preset_manifest("deep-no", "", true, &["p.vpatch.json"]),
            &[],
        );

        let presets = scan_presets(&mods, None);
        let ids: Vec<String> = presets.iter().map(|p| p.id.clone()).collect();
        assert_eq!(ids, vec!["bom", "dupid", "good", "deep-ok"]);
        assert_eq!(presets[1].relative_dir, "patches/dup_a");
        assert_eq!(presets[1].missing_patches, vec!["patch.vpatch.json"]);
        assert!(presets[2].missing_patches.is_empty());
    }

    #[test]
    fn save_state_compact_exact_bytes_and_toggle_preset() {
        let tmp = tempfile::tempdir().unwrap();
        let runner = tmp.path();
        let mods = runner.join("mods");
        write_preset(
            &mods,
            "patches/hardcore",
            &preset_manifest("hardcore-police", "wanted", false, &["p.vpatch.json"]),
            &[(
                "p.vpatch.json",
                patch_doc(
                    "hardcore",
                    "common:/data/wanted.meta",
                    json!([{"op": "set_text", "path": "MinLevel", "value": "5"}]),
                    10,
                ),
            )],
        );
        write_preset(
            &mods,
            "patches/stealth",
            &preset_manifest("stealth-witness", "wanted", true, &["w.vpatch.json"]),
            &[(
                "w.vpatch.json",
                patch_doc(
                    "stealth",
                    "common:/data/wanted.meta",
                    json!([{"op": "set_text", "path": "MinLevel", "value": "1"}]),
                    5,
                ),
            )],
        );

        // Unknown id fails without writing state file
        assert!(toggle_preset(runner, "unknown-id", true).is_err());
        assert!(!mods.join(PRESET_STATE_NAME).exists());

        let (updated, conflicts) = toggle_preset(runner, "hardcore-police", true).unwrap();
        let map: BTreeMap<String, bool> = updated.into_iter().map(|p| (p.id, p.enabled)).collect();
        assert_eq!(map["hardcore-police"], true);
        assert_eq!(map["stealth-witness"], false);
        assert_eq!(conflicts.len(), 1);
        assert_eq!(conflicts[0].mod_a, "stealth");
        assert_eq!(conflicts[0].mod_b, "hardcore");

        let raw = fs::read_to_string(mods.join(PRESET_STATE_NAME)).unwrap();
        assert_eq!(
            raw,
            r#"{"schema":"vise.xml_preset_state.v1","enabled":{"hardcore-police":true,"stealth-witness":false}}"#
        );
        assert!(!mods.join(PRESET_STATE_TMP_NAME).exists());

        // Enabled-only conflicts should be empty because radio group disabled stealth-witness
        assert!(detect_enabled_conflicts(runner).unwrap().is_empty());
    }

    #[test]
    fn patch_conflicts_op_rules_and_bitsets() {
        let target = "common:/data/x.meta";
        let docs = vec![
            (
                "modA.vpatch.json".to_string(),
                patch_doc(
                    "modA",
                    target,
                    json!([
                        {"op": "set_attr", "path": "Node", "attr": "value", "value": "1"},
                        {"op": "set_text", "path": "TextNode", "value": "1"},
                        {"op": "bitset_set", "path": "Flags", "mask": "0x01"},
                        {"op": "bitset_set", "path": "Flags", "mask": "0x02"},
                        {"op": "bitset_clear", "path": "Bits", "attr": "mask", "mask": "0x01"},
                        {"op": "scale_attr", "path": "Scaled", "attr": "value", "factor": 2},
                        {"op": "append_child", "path": "Parent", "xml": "<Item>x</Item>"},
                        {"op": "remove_node", "path": "Gone"}
                    ]),
                    1,
                ),
            ),
            (
                "modB.vpatch.json".to_string(),
                patch_doc(
                    "modB",
                    target,
                    json!([
                        {"op": "set_attr", "path": "Node", "attr": "value", "value": "2"},
                        {"op": "set_text", "path": "TextNode", "value": "2"},
                        {"op": "bitset_set", "path": "Flags", "mask": "0x02"},
                        {"op": "bitset_clear", "path": "Flags", "mask": "0x01"},
                        {"op": "bitset_set", "path": "Bits", "attr": "mask", "mask": "0x01"},
                        {"op": "scale_attr", "path": "Scaled", "attr": "value", "factor": 2},
                        {"op": "append_child", "path": "Parent", "xml": "<Item>z</Item>"},
                        {"op": "remove_node", "path": "Gone"}
                    ]),
                    2,
                ),
            ),
        ];

        let conflicts = patch_conflicts(&docs);
        let summary: Vec<(&str, &str, &str, &str, &str)> = conflicts
            .iter()
            .map(|c| {
                (
                    c.path.as_str(),
                    c.field.as_str(),
                    c.mod_a.as_str(),
                    c.mod_b.as_str(),
                    c.detail.as_str(),
                )
            })
            .collect();
        assert_eq!(
            summary,
            vec![
                ("Node", "@value", "modA", "modB", "set_attr"),
                ("TextNode", "#text", "modA", "modB", "set_text"),
                ("Flags", "#text", "modA", "modB", "bitset overlap"),
                ("Bits", "@mask", "modA", "modB", "bitset overlap"),
                ("Gone", "#node", "modA", "modB", "remove_node"),
            ]
        );
    }

    #[test]
    fn package_presets_and_conflicts_with_pkg_prefix() {
        let tmp = tempfile::tempdir().unwrap();
        let runner = tmp.path();
        let mods = runner.join("mods");
        let packages = runner.join("packages");

        let pkg_patches = packages.join("vice_tuning").join("patches");
        write_preset(
            &pkg_patches,
            "handling",
            &preset_manifest("pkg-drift", "", false, &["drift.vpatch.json"]),
            &[(
                "drift.vpatch.json",
                patch_doc(
                    "pkgDrift",
                    "common:/data/handling.meta",
                    json!([{"op": "set_text", "path": "TopSpeed", "value": "200"}]),
                    0,
                ),
            )],
        );

        // Disabled sub-patch inside active package ignored
        let disabled_sub = pkg_patches.join(".disabled");
        fs::create_dir_all(&disabled_sub).unwrap();
        fs::write(
            disabled_sub.join("off.vpatch.json"),
            patch_doc(
                "offSub",
                "common:/data/handling.meta",
                json!([{"op": "set_text", "path": "TopSpeed", "value": "999"}]),
                0,
            )
            .to_string(),
        )
        .unwrap();

        // Disabled package ignored completely
        write_preset(
            &packages.join(".disabled").join("off_pkg").join("patches"),
            "ignored",
            &preset_manifest("off-preset", "", true, &["ig.vpatch.json"]),
            &[(
                "ig.vpatch.json",
                patch_doc(
                    "offPkg",
                    "common:/data/handling.meta",
                    json!([{"op": "set_text", "path": "TopSpeed", "value": "500"}]),
                    0,
                ),
            )],
        );

        let presets = list_presets(runner).unwrap();
        assert_eq!(presets.len(), 1);
        assert_eq!(presets[0].id, "pkg-drift");
        assert_eq!(presets[0].relative_dir, "@pkg/vice_tuning/patches/handling");
        assert!(!presets[0].enabled);

        // Add conflicting loose patch
        fs::create_dir_all(mods.join("patches")).unwrap();
        fs::write(
            mods.join("patches").join("loose.vpatch.json"),
            patch_doc(
                "looseMod",
                "common:/data/handling.meta",
                json!([{"op": "set_text", "path": "TopSpeed", "value": "150"}]),
                0,
            )
            .to_string(),
        )
        .unwrap();

        let all_conflicts = detect_conflicts(runner).unwrap();
        assert_eq!(all_conflicts.len(), 1);
        assert!(detect_enabled_conflicts(runner).unwrap().is_empty());

        let (after, _) = toggle_preset(runner, "pkg-drift", true).unwrap();
        assert!(after[0].enabled);
        let en = detect_enabled_conflicts(runner).unwrap();
        assert_eq!(en.len(), 1);
    }

    #[test]
    fn xml_fragment_and_selector_validation() {
        assert!(valid_xml_fragment("  <Item a='1'>&amp;&#65;&#x42;</Item>  "));
        assert!(!valid_xml_fragment(""));
        assert!(!valid_xml_fragment("<Item>"));
        assert!(!valid_xml_fragment("<Item/><Item/>"));
        assert!(!valid_xml_fragment("<Item x='1' x='2'/>"));
        assert!(!valid_xml_fragment("<Item>&bogus;</Item>"));
        assert!(!valid_xml_fragment("<Item>&#0;</Item>"));
        assert!(!valid_xml_fragment("<Item>&#xD800;</Item>"));
        assert!(!valid_xml_fragment("<!-- c --><Item/>"));

        assert!(valid_selector_path("Item[text()=]"));
        assert!(valid_selector_path("A/Item[@type=WITNESS]/Value[0]"));
        assert!(!valid_selector_path("/Node"));
        assert!(!valid_selector_path("Node/"));
        assert!(!valid_selector_path("Node//Child"));
        assert!(!valid_selector_path("Node[01]"));
        assert!(!valid_selector_path("Node[@=x]"));
        assert!(!valid_selector_path("Item[@a=b][0]"));
    }

    #[test]
    fn priority_target_ordering_cross_writes_and_bitset_source_tracking() {
        let docs = vec![
            (
                "p/zeta.vpatch.json".into(),
                patch_doc(
                    "zeta",
                    "common:/data/b.meta",
                    json!([{"op": "set_text", "path": "P", "value": "1"}]),
                    1,
                ),
            ),
            (
                "p/alpha.vpatch.json".into(),
                patch_doc(
                    "alpha",
                    "common:/data/b.meta",
                    json!([{"op": "set_text", "path": "P", "value": "1"}]),
                    10,
                ),
            ),
            (
                "p/beta.vpatch.json".into(),
                patch_doc(
                    "beta",
                    "common:/data/b.meta",
                    json!([{"op": "set_text", "path": "P", "value": "1"}]),
                    1,
                ),
            ),
            (
                "p/aaa.vpatch.json".into(),
                patch_doc(
                    "aaa",
                    "common:/data/a.meta",
                    json!([{"op": "set_text", "path": "Q", "value": "1"}]),
                    0,
                ),
            ),
            (
                "p/bbb.vpatch.json".into(),
                patch_doc(
                    "bbb",
                    "common:/data/a.meta",
                    json!([{"op": "set_text", "path": "Q", "value": "1"}]),
                    0,
                ),
            ),
        ];
        let conflicts = patch_conflicts(&docs);
        let triples: Vec<(&str, &str, &str)> = conflicts
            .iter()
            .map(|c| (c.target.as_str(), c.mod_a.as_str(), c.mod_b.as_str()))
            .collect();
        assert_eq!(
            triples,
            vec![
                ("common:/data/a.meta", "aaa", "bbb"),
                ("common:/data/b.meta", "beta", "zeta"),
                ("common:/data/b.meta", "zeta", "alpha"),
            ]
        );

        // Same mod across two files: source_a must pinpoint the file touching the overlapping bit
        let bit_docs = vec![
            (
                "a1.vpatch.json".into(),
                patch_doc(
                    "modA",
                    "common:/data/bits.meta",
                    json!([{"op": "bitset_set", "path": "Flags", "mask": "0x01"}]),
                    0,
                ),
            ),
            (
                "a2.vpatch.json".into(),
                patch_doc(
                    "modA",
                    "common:/data/bits.meta",
                    json!([{"op": "bitset_set", "path": "Flags", "mask": "0x02"}]),
                    0,
                ),
            ),
            (
                "b.vpatch.json".into(),
                patch_doc(
                    "modB",
                    "common:/data/bits.meta",
                    json!([
                        {"op": "bitset_clear", "path": "Flags", "mask": "0x02"},
                        {"op": "bitset_clear", "path": "Flags", "mask": "0x04"}
                    ]),
                    0,
                ),
            ),
        ];
        let bit_conflicts = patch_conflicts(&bit_docs);
        assert_eq!(bit_conflicts.len(), 1);
        assert_eq!(bit_conflicts[0].source_a, "a2.vpatch.json");
        assert_eq!(bit_conflicts[0].source_b, "b.vpatch.json");
    }

    #[test]
    fn skips_bom_nul_and_invalid_vpatch_files_and_parses_conflicts_with() {
        let tmp = tempfile::tempdir().unwrap();
        let runner = tmp.path();
        let patch_dir = runner.join("mods/patches");
        fs::create_dir_all(&patch_dir).unwrap();

        let mut manifest = preset_manifest("p1", "grp", true, &["a.vpatch.json"]);
        manifest
            .as_object_mut()
            .unwrap()
            .insert("conflicts_with".into(), json!(["p2", 123]));
        fs::write(patch_dir.join("preset.json"), manifest.to_string()).unwrap();

        let a_doc = patch_doc(
            "modA",
            "common:/data/x.meta",
            json!([{"op": "set_text", "path": "N", "value": "1"}]),
            0,
        );
        let b_doc = patch_doc(
            "modB",
            "common:/data/x.meta",
            json!([{"op": "set_text", "path": "N", "value": "2"}]),
            0,
        );
        fs::write(patch_dir.join("a.vpatch.json"), a_doc.to_string()).unwrap();
        fs::write(patch_dir.join("b.vpatch.json"), b_doc.to_string()).unwrap();
        fs::write(patch_dir.join("broken.vpatch.json"), "{not json").unwrap();
        let mut bom = b"\xEF\xBB\xBF".to_vec();
        bom.extend_from_slice(b_doc.to_string().as_bytes());
        fs::write(patch_dir.join("bom.vpatch.json"), bom).unwrap();
        fs::write(patch_dir.join("nul.vpatch.json"), b"{\"a\":\"\0\"}").unwrap();
        fs::write(
            patch_dir.join("bad_prio.vpatch.json"),
            json!({
                "schema": XML_PATCH_SCHEMA,
                "mod": "modC",
                "priority": 1.5,
                "target": "common:/data/x.meta",
                "ops": [{"op": "set_text", "path": "N", "value": "3"}]
            })
            .to_string(),
        )
        .unwrap();

        let presets = list_presets(runner).unwrap();
        assert_eq!(presets.len(), 1);
        assert_eq!(presets[0].conflicts_with, vec!["p2"]);

        let conflicts = detect_conflicts(runner).unwrap();
        assert_eq!(conflicts.len(), 1);
        assert_eq!(conflicts[0].mod_a, "modA");
        assert_eq!(conflicts[0].mod_b, "modB");
    }
}
