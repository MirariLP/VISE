//! Plugin, script, asset, package, proxy, and smart mod archive management.
//!
//! 1-to-1 Rust port of `vise_manager/mods.py` following `docs/launcher-integration.md`:
//!
//! * Plugins live in `plugins/*.asi` and `plugins/.disabled/*.asi`.
//! * Scripts live in `scripts/*.luau` and `scripts/.disabled/*.luau` (`scripts/lib` is ignored).
//! * Assets cover `mods/stream/**`, `mods/textures/**/*.dgtex`, `packages/<id>/`, and
//!   loose VFS overrides under `mods/<mount>/**` (all supporting `.disabled/`).
//! * The VISE proxy is enabled by `xinput1_4.dll` and disabled as `xinput1_4.dll.off`.
//! * Smart mod installation handles single files and `.zip`/`.vmod` archives across
//!   VISE packages, structured layouts, ViceHook `mods/*.asi` migration, launcher wrappers,
//!   XML preset packs, and flat/loose archives with strict security validation.

use crate::models::{
    format_size, is_core_plugin_name, AssetItem, ExistingModsSummary, PluginItem, ScriptItem,
    ViseError, ViseResult, MOD_PACKAGE_SCHEMA,
};
use serde_json::{json, Map, Value};
use std::collections::{HashMap, HashSet};
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use walkdir::WalkDir;
use zip::ZipArchive;

pub const DISABLED_DIR_NAME: &str = ".disabled";
pub const PROXY_NAME: &str = "xinput1_4.dll";
pub const PROXY_DISABLED_NAME: &str = "xinput1_4.dll.off";
pub const MAX_MOD_ARCHIVE_ENTRIES: usize = 4096;
pub const MAX_MOD_ARCHIVE_BYTES: u64 = 512 * 1024 * 1024;

pub const PLUGIN_EXTENSIONS: &[&str] = &[".asi"];
pub const SCRIPT_EXTENSIONS: &[&str] = &[".luau"];
pub const TEXTURE_EXTENSIONS: &[&str] = &[".dgtex"];
pub const MODEL_STREAM_EXTENSIONS: &[&str] = &[".zdr", ".zdd", ".zft"];
pub const TEXTURE_STREAM_EXTENSIONS: &[&str] = &[".ztd"];
pub const ANIM_STREAM_EXTENSIONS: &[&str] = &[".zcd", ".mrf", ".zfd", ".zmmd"];
pub const STREAM_EXTENSIONS: &[&str] = &[
    ".zft", ".zdr", ".ztd", ".zcd", ".zdd", ".zbn", ".zmap", ".ztyp", ".zmt", ".zvr", ".zpt",
    ".mrf", ".zfd", ".zmmd",
];

const STREAM_IGNORED_EXTENSIONS: &[&str] = &[".txt", ".md", ".ini"];
const RESERVED_MODS_SUBDIRS: &[&str] = &[
    "stream",
    "textures",
    "patches",
    ".disabled",
    ".vise_cache",
    "bogdymenu",
];
const PROTECTED_CORE_NAMES: &[&str] = &[
    "xinput1_4.dll",
    "xinput1_4.dll.off",
    "vise_core.dll",
    "vicehook.dll",
    "vise.ini",
    "vise-bundle.json",
    "sha256sums.txt",
    "dinput8.dll",
    "version.dll",
    "winmm.dll",
];
const BLOCKED_EXECUTABLE_EXTENSIONS: &[&str] = &[
    ".exe", ".bat", ".cmd", ".ps1", ".psm1", ".vbs", ".vbe", ".jse", ".wsf", ".wsh", ".msi",
    ".msp", ".scr", ".com", ".jar", ".hta", ".pif",
];
const SKIP_JUNK_DIRS: &[&str] = &[
    "__macosx",
    ".git",
    ".github",
    ".vscode",
    ".vs",
    "__pycache__",
];
const SKIP_EXACT_NAMES: &[&str] = &[
    ".ds_store",
    "thumbs.db",
    "desktop.ini",
    "cmakelists.txt",
    "makefile",
    ".gitignore",
    ".gitattributes",
    ".editorconfig",
    ".clang-format",
    ".clang-tidy",
    "manifest.json",
];
const SKIP_DOC_STEMS: &[&str] = &[
    "readme",
    "license",
    "licence",
    "changelog",
    "notice",
    "authors",
    "copying",
    "credits",
];
const SKIP_DOC_EXTS: &[&str] = &["", ".txt", ".md", ".markdown", ".rst", ".rtf"];
const SKIP_DEV_EXTENSIONS: &[&str] = &[
    ".md",
    ".markdown",
    ".rst",
    ".py",
    ".pyc",
    ".pyo",
    ".sh",
    ".pdb",
    ".map",
    ".exp",
    ".lib",
    ".obj",
    ".o",
    ".a",
    ".cpp",
    ".cc",
    ".cxx",
    ".c",
    ".h",
    ".hpp",
    ".hxx",
    ".inl",
    ".cs",
    ".csproj",
    ".sln",
    ".vcxproj",
    ".filters",
    ".user",
    ".cmake",
    ".ilk",
    ".iobj",
    ".ipdb",
    ".log",
];
const COMPANION_CONFIG_EXTENSIONS: &[&str] = &[
    ".ini", ".cfg", ".json", ".toml", ".xml", ".yaml", ".yml",
];
const KNOWN_ROOTS: &[&str] = &["plugins", "scripts", "mods", "packages"];
const LAUNCHER_WRAPPER_DIRS: &[&str] = &[
    "larp", "vodka", "vicehook", "bin", "game", "root", "release", "dist",
];
const RESERVED_PACKAGE_IDS: &[&str] = &["lib", "examples", ".data", ".disabled"];
const PACKAGE_TOGGLE_SUBCATS: &[&str] = &["stream", "textures", "patches", "overrides"];
const PACKAGE_ASSET_DIRS: &[&str] = &["stream", "textures", "patches", "overrides"];

// ---------------------------------------------------------------------------
// Low-level filesystem & string helpers
// ---------------------------------------------------------------------------

fn is_windows_reserved_name(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    let stem = low.split('.').next().unwrap_or("").trim_end_matches(' ');
    is_reserved_token(&low) || is_reserved_token(stem)
}

fn is_reserved_token(token: &str) -> bool {
    matches!(
        token,
        "con"
            | "prn"
            | "aux"
            | "nul"
            | "conin$"
            | "conout$"
            | "com1"
            | "com2"
            | "com3"
            | "com4"
            | "com5"
            | "com6"
            | "com7"
            | "com8"
            | "com9"
            | "lpt1"
            | "lpt2"
            | "lpt3"
            | "lpt4"
            | "lpt5"
            | "lpt6"
            | "lpt7"
            | "lpt8"
            | "lpt9"
            | "com\u{00b9}"
            | "com\u{00b2}"
            | "com\u{00b3}"
            | "lpt\u{00b9}"
            | "lpt\u{00b2}"
            | "lpt\u{00b3}"
    )
}

fn safe_size(path: &Path) -> u64 {
    fs::metadata(path).map(|m| m.len()).unwrap_or(0)
}

fn absolute_path(path: &Path) -> PathBuf {
    if path.is_absolute() {
        path.to_path_buf()
    } else if let Ok(cwd) = std::env::current_dir() {
        cwd.join(path)
    } else {
        path.to_path_buf()
    }
}

fn ext_with_dot_lower(name: &str) -> String {
    match Path::new(name).extension().and_then(|s| s.to_str()) {
        Some(ext) if !ext.is_empty() => format!(".{}", ext.to_ascii_lowercase()),
        _ => String::new(),
    }
}

fn file_stem_lower(name: &str) -> String {
    Path::new(name)
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_ascii_lowercase()
}

fn join_parts<S: AsRef<str>>(base: &Path, parts: &[S]) -> PathBuf {
    let mut out = base.to_path_buf();
    for p in parts {
        out.push(p.as_ref());
    }
    out
}

/// Returns `true` when `path` is a symlink or NTFS junction/reparse link,
/// or when metadata inspection fails with a non-NotFound OS error (fail-closed).
pub fn is_reparse_point(path: &Path) -> bool {
    match fs::symlink_metadata(path) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return true;
            }
            #[cfg(windows)]
            {
                use std::os::windows::fs::MetadataExt;
                const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x0400;
                if (meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT) != 0 {
                    return windows_is_link_reparse_tag(path);
                }
            }
            false
        }
        Err(e) if e.kind() == io::ErrorKind::NotFound => false,
        Err(_) => true,
    }
}

#[cfg(windows)]
fn windows_is_link_reparse_tag(path: &Path) -> bool {
    use std::os::windows::ffi::OsStrExt;
    use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
    use windows_sys::Win32::Storage::FileSystem::{FindClose, FindFirstFileW, WIN32_FIND_DATAW};

    const IO_REPARSE_TAG_MOUNT_POINT: u32 = 0xA000_0003;
    const IO_REPARSE_TAG_SYMLINK: u32 = 0xA000_000C;

    // Trim trailing separators so FindFirstFileW queries the directory itself.
    let raw = path.as_os_str();
    let mut wide: Vec<u16> = raw.encode_wide().collect();
    while wide.len() > 1 && (*wide.last().unwrap() == b'\\' as u16 || *wide.last().unwrap() == b'/' as u16) {
        if wide.len() == 3 && wide[1] == b':' as u16 {
            break;
        }
        wide.pop();
    }
    wide.push(0);

    let mut data: WIN32_FIND_DATAW = unsafe { std::mem::zeroed() };
    let handle = unsafe { FindFirstFileW(wide.as_ptr(), &mut data) };
    if handle == INVALID_HANDLE_VALUE {
        // Fail closed when a reparse point's tag cannot be inspected.
        return true;
    }
    unsafe { FindClose(handle) };
    matches!(
        data.dwReserved0,
        IO_REPARSE_TAG_SYMLINK | IO_REPARSE_TAG_MOUNT_POINT
    )
}

fn path_exists_or_reparse(path: &Path) -> bool {
    fs::symlink_metadata(path).is_ok() || is_reparse_point(path)
}

fn dir_size(directory: &Path) -> u64 {
    if is_reparse_point(directory) || !directory.is_dir() {
        return 0;
    }
    let mut total: u64 = 0;
    for entry in WalkDir::new(directory)
        .follow_links(false)
        .into_iter()
        .filter_entry(|e| !is_reparse_point(e.path()))
    {
        let Ok(entry) = entry else {
            continue;
        };
        if entry.file_type().is_file() {
            total = total.saturating_add(safe_size(entry.path()));
        }
    }
    total
}

fn list_files(directory: &Path, extensions: &[&str]) -> Vec<PathBuf> {
    if is_reparse_point(directory) || !directory.is_dir() {
        return Vec::new();
    }
    let Ok(rd) = fs::read_dir(directory) else {
        return Vec::new();
    };
    let mut entries: Vec<(String, PathBuf)> = Vec::new();
    for item in rd.flatten() {
        let path = item.path();
        if is_reparse_point(&path) || !path.is_file() {
            continue;
        }
        let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        let ext = ext_with_dot_lower(name);
        if !extensions.iter().any(|&e| e == ext) {
            continue;
        }
        entries.push((name.to_ascii_lowercase(), path));
    }
    entries.sort_by(|a, b| a.0.cmp(&b.0));
    entries.into_iter().map(|(_, p)| p).collect()
}

fn walk_asset_files(root: &Path, skip_top_dirs: &[&str]) -> Vec<(String, PathBuf)> {
    let mut results = Vec::new();
    if is_reparse_point(root) || !root.is_dir() {
        return results;
    }
    walk_asset_files_inner(root, root, skip_top_dirs, true, &mut results);
    results
}

fn walk_asset_files_inner(
    root: &Path,
    current: &Path,
    skip_top_dirs: &[&str],
    is_root: bool,
    out: &mut Vec<(String, PathBuf)>,
) {
    let Ok(rd) = fs::read_dir(current) else {
        return;
    };
    let mut dirs: Vec<(String, PathBuf)> = Vec::new();
    let mut files: Vec<(String, PathBuf)> = Vec::new();

    for entry in rd.flatten() {
        let path = entry.path();
        let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
            continue;
        };
        let low = name.to_ascii_lowercase();
        if low.starts_with('.') {
            continue;
        }
        if is_reparse_point(&path) {
            continue;
        }
        if path.is_dir() {
            if low == DISABLED_DIR_NAME {
                continue;
            }
            if is_root && skip_top_dirs.iter().any(|&s| s == low) {
                continue;
            }
            dirs.push((low, path));
        } else if path.is_file() {
            files.push((low, path));
        }
    }

    files.sort_by(|a, b| a.0.cmp(&b.0));
    dirs.sort_by(|a, b| a.0.cmp(&b.0));

    for (_, full) in files {
        if let Ok(rel) = full.strip_prefix(root) {
            let rel_posix = rel
                .components()
                .map(|c| c.as_os_str().to_string_lossy())
                .collect::<Vec<_>>()
                .join("/");
            out.push((rel_posix, full));
        }
    }
    for (_, sub) in dirs {
        walk_asset_files_inner(root, &sub, skip_top_dirs, false, out);
    }
}

pub fn prune_empty_parents(start: &Path, stop: &Path) {
    let mut cur = start.to_path_buf();
    while cur != stop {
        let Some(parent) = cur.parent().map(Path::to_path_buf) else {
            break;
        };
        if parent == cur {
            break;
        }
        let is_empty = match fs::read_dir(&cur) {
            Ok(mut it) => it.next().is_none(),
            Err(_) => break,
        };
        if !is_empty {
            break;
        }
        if fs::remove_dir(&cur).is_err() {
            break;
        }
        cur = parent;
    }
}

fn move_path(src: &Path, dst: &Path) -> io::Result<()> {
    match fs::rename(src, dst) {
        Ok(()) => Ok(()),
        Err(err) => {
            // Fallback for cross-device moves (unlikely inside a single runner dir).
            let is_cross_device = err.raw_os_error() == Some(17) || err.raw_os_error() == Some(18);
            if !is_cross_device {
                return Err(err);
            }
            if src.is_dir() {
                copy_dir_recursive(src, dst)?;
                fs::remove_dir_all(src)?;
            } else {
                fs::copy(src, dst)?;
                fs::remove_file(src)?;
            }
            Ok(())
        }
    }
}

fn copy_dir_recursive(src: &Path, dst: &Path) -> io::Result<()> {
    fs::create_dir_all(dst)?;
    for entry in fs::read_dir(src)? {
        let entry = entry?;
        let s = entry.path();
        let d = dst.join(entry.file_name());
        if is_reparse_point(&s) {
            continue;
        }
        if s.is_dir() {
            copy_dir_recursive(&s, &d)?;
        } else if s.is_file() {
            fs::copy(&s, &d)?;
        }
    }
    Ok(())
}

fn capitalize_first(s: &str) -> String {
    let mut chars = s.chars();
    match chars.next() {
        Some(c) => c.to_uppercase().collect::<String>() + chars.as_str(),
        None => String::new(),
    }
}

fn title_case(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut prev_cased = false;
    for ch in text.chars() {
        if ch.is_alphabetic() {
            if !prev_cased {
                for up in ch.to_uppercase() {
                    out.push(up);
                }
            } else {
                for lo in ch.to_lowercase() {
                    out.push(lo);
                }
            }
            prev_cased = true;
        } else {
            out.push(ch);
            prev_cased = false;
        }
    }
    out
}

fn humanize_title(stem: &str, fallback: &str) -> String {
    let replaced: String = stem
        .trim()
        .chars()
        .map(|c| if c == '-' || c == '_' { ' ' } else { c })
        .collect();
    let collapsed = replaced
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ");
    if collapsed.is_empty() {
        return fallback.to_string();
    }
    if collapsed == collapsed.to_lowercase() {
        title_case(&collapsed)
    } else {
        collapsed
    }
}

// ---------------------------------------------------------------------------
// Path & name validators
// ---------------------------------------------------------------------------

fn validate_basename(raw_name: &str, kind: &str, extensions: &[&str]) -> ViseResult<String> {
    let mut name = raw_name.trim().to_string();
    if name.is_empty() {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name: name must not be empty",
            kind
        )));
    }
    if name.chars().any(|ch| (ch as u32) < 0x20 || (ch as u32) == 0x7F) {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name '{}': control characters are not allowed",
            kind, raw_name
        )));
    }
    if name.chars().any(|ch| matches!(ch, '/' | '\\' | ':')) {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name '{}': path separators and drive letters are not allowed",
            kind, raw_name
        )));
    }
    if name == "." || name == ".." || name == DISABLED_DIR_NAME || name.contains("..") {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name '{}': path traversal segments are not allowed",
            kind, raw_name
        )));
    }
    if name.starts_with('.') {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name '{}': hidden filenames are not allowed",
            kind, raw_name
        )));
    }
    if name.ends_with('.') || name.ends_with(' ') {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name '{}': trailing dots or spaces are not allowed",
            kind, raw_name
        )));
    }
    if is_windows_reserved_name(&name) {
        return Err(ViseError::mod_err(format!(
            "Invalid {} name '{}': reserved filename",
            kind, raw_name
        )));
    }

    let lowered = name.to_ascii_lowercase();
    if !extensions.iter().any(|ext| lowered.ends_with(ext)) {
        if !name.contains('.') {
            name.push_str(extensions[0]);
        } else {
            let allowed = extensions.join(", ");
            return Err(ViseError::mod_err(format!(
                "Invalid {} name '{}': expected extension {}",
                kind, raw_name, allowed
            )));
        }
    }
    Ok(name)
}

fn check_toggle_dirs(src_dir: &Path, dst_dir: &Path, kind: &str) -> ViseResult<()> {
    for directory in [src_dir, dst_dir] {
        if is_reparse_point(directory) {
            return Err(ViseError::mod_err(format!(
                "Refusing to operate on symlinked {} directory: '{}'",
                kind,
                directory.display()
            )));
        }
    }
    Ok(())
}

fn check_no_reparse_chain<S: AsRef<str>>(base: &Path, parts: &[S], kind: &str) -> ViseResult<()> {
    let mut cur = base.to_path_buf();
    for part in parts {
        cur.push(part.as_ref());
        if path_exists_or_reparse(&cur) && is_reparse_point(&cur) {
            return Err(ViseError::mod_err(format!(
                "Refusing to traverse symlinked {} path: '{}'",
                kind,
                cur.display()
            )));
        }
    }
    Ok(())
}

fn validate_relative_asset_path(raw_rel: &str, kind: &str) -> ViseResult<Vec<String>> {
    let cleaned = raw_rel.trim().replace('\\', "/");
    if cleaned.is_empty() || cleaned.starts_with('/') || cleaned.contains('\0') {
        return Err(ViseError::mod_err(format!(
            "Invalid {} path: {:?}",
            kind, raw_rel
        )));
    }
    let bytes = cleaned.as_bytes();
    if bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic() {
        return Err(ViseError::mod_err(format!(
            "Invalid {} path: drive letters are not allowed",
            kind
        )));
    }
    let mut parts = Vec::new();
    for part in cleaned.split('/') {
        if part.is_empty() || part == "." {
            continue;
        }
        if part == ".."
            || part == DISABLED_DIR_NAME
            || part.contains(':')
            || part.starts_with('.')
        {
            return Err(ViseError::mod_err(format!(
                "Invalid {} path segment: {:?}",
                kind, part
            )));
        }
        if part.chars().any(|ch| (ch as u32) < 0x20 || (ch as u32) == 0x7F) {
            return Err(ViseError::mod_err(format!(
                "Invalid {} path: control characters are not allowed",
                kind
            )));
        }
        if part.ends_with('.') || part.ends_with(' ') {
            return Err(ViseError::mod_err(format!(
                "Invalid {} path segment: {:?}",
                kind, part
            )));
        }
        if is_windows_reserved_name(part) {
            return Err(ViseError::mod_err(format!(
                "Invalid {} path: reserved name {:?}",
                kind, part
            )));
        }
        parts.push(part.to_string());
    }
    if parts.is_empty() {
        return Err(ViseError::mod_err(format!("Invalid {} path: empty", kind)));
    }
    Ok(parts)
}

/// Match `core/include/vise/mod_package.hpp::valid_package_id`.
pub fn is_valid_package_id(candidate: &str) -> bool {
    if candidate.is_empty() || candidate.len() > 64 {
        return false;
    }
    let bytes = candidate.as_bytes();
    if !bytes[0].is_ascii_alphanumeric() {
        return false;
    }
    if !candidate
        .chars()
        .all(|ch| ch.is_ascii_alphanumeric() || matches!(ch, '.' | '_' | '-'))
    {
        return false;
    }
    if candidate.ends_with('.') || candidate.contains("..") {
        return false;
    }
    let low = candidate.to_ascii_lowercase();
    if RESERVED_PACKAGE_IDS.iter().any(|&r| r == low) {
        return false;
    }
    if is_windows_reserved_name(&low) {
        return false;
    }
    true
}

/// Sanitize a package id matching `mod_package.hpp` (allowing `.`).
pub fn sanitize_package_id(raw: &str, replace_sep: Option<char>, fallback: &str) -> String {
    let text = raw.trim();
    let mut cleaned = String::with_capacity(text.len());
    for ch in text.chars() {
        if ch.is_ascii_alphanumeric() || matches!(ch, '.' | '_' | '-') {
            cleaned.push(ch);
        } else if let Some(sep) = replace_sep {
            cleaned.push(sep);
        }
    }
    while cleaned.contains("..") {
        cleaned = cleaned.replace("..", ".");
    }
    if let Some(sep) = replace_sep {
        let mut collapsed = String::with_capacity(cleaned.len());
        let mut prev_sep = false;
        for ch in cleaned.chars() {
            if ch == sep {
                if !prev_sep {
                    collapsed.push(ch);
                }
                prev_sep = true;
            } else {
                collapsed.push(ch);
                prev_sep = false;
            }
        }
        cleaned = collapsed;
    }
    let trimmed = cleaned
        .trim_start_matches(['.', '_', '-'])
        .trim_end_matches(['.', '-']);
    let mut final_id = if trimmed.len() > 64 {
        trimmed[..64].trim_end_matches(['.', '-']).to_string()
    } else {
        trimmed.to_string()
    };
    if is_valid_package_id(&final_id) {
        return final_id;
    }
    final_id.clear();
    if is_valid_package_id(fallback) {
        fallback.to_string()
    } else {
        "mod".to_string()
    }
}

// ---------------------------------------------------------------------------
// Plugins & Scripts
// ---------------------------------------------------------------------------

fn move_plugin_or_script(
    runner_dir: &Path,
    name: &str,
    enabled: bool,
    kind: &str,
    folder: &str,
    extensions: &[&str],
) -> ViseResult<(PathBuf, String)> {
    let safe_name = validate_basename(name, kind, extensions)?;
    let active_dir = runner_dir.join(folder);
    let disabled_dir = active_dir.join(DISABLED_DIR_NAME);
    let (src_dir, dst_dir) = if enabled {
        (disabled_dir, active_dir)
    } else {
        (active_dir, disabled_dir)
    };

    check_toggle_dirs(&src_dir, &dst_dir, kind)?;
    let src = src_dir.join(&safe_name);
    let dst = dst_dir.join(&safe_name);
    if is_reparse_point(&src) {
        return Err(ViseError::mod_err(format!(
            "Refusing to move symlinked {}: '{}'",
            kind,
            src.display()
        )));
    }
    if !src.is_file() {
        let state = if enabled { "disabled" } else { "enabled" };
        return Err(ViseError::mod_err(format!(
            "{} '{}' was not found among {} {}s in '{}'",
            capitalize_first(kind),
            safe_name,
            state,
            kind,
            src_dir.display()
        )));
    }
    if path_exists_or_reparse(&dst) {
        return Err(ViseError::mod_err(format!(
            "Cannot move {} '{}': destination already exists: '{}'",
            kind,
            safe_name,
            dst.display()
        )));
    }
    fs::create_dir_all(&dst_dir).map_err(|e| {
        ViseError::mod_err(format!("Failed to move {} '{}': {}", kind, safe_name, e))
    })?;
    move_path(&src, &dst).map_err(|e| {
        ViseError::mod_err(format!("Failed to move {} '{}': {}", kind, safe_name, e))
    })?;
    Ok((dst, safe_name))
}

/// List `plugins/*.asi` (enabled) and `plugins/.disabled/*.asi` (disabled).
pub fn list_plugins(runner_dir: &Path) -> Vec<PluginItem> {
    let mut items = Vec::new();
    let dirs = [
        (runner_dir.join("plugins"), true),
        (runner_dir.join("plugins").join(DISABLED_DIR_NAME), false),
    ];
    for (dir, enabled) in dirs {
        for path in list_files(&dir, PLUGIN_EXTENSIONS) {
            let name = path
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("")
                .to_string();
            items.push(PluginItem {
                name,
                path: absolute_path(&path),
                enabled,
                size: safe_size(&path),
            });
        }
    }
    items
}

/// Enable or disable one plugin by moving it to/from `plugins/.disabled/`.
pub fn toggle_plugin(runner_dir: &Path, name: &str, enabled: bool) -> ViseResult<PluginItem> {
    let (dst, safe_name) =
        move_plugin_or_script(runner_dir, name, enabled, "plugin", "plugins", PLUGIN_EXTENSIONS)?;
    let out_name = dst
        .file_name()
        .and_then(|s| s.to_str())
        .filter(|s| !s.is_empty())
        .map(String::from)
        .unwrap_or(safe_name);
    Ok(PluginItem {
        name: out_name,
        path: absolute_path(&dst),
        enabled,
        size: safe_size(&dst),
    })
}

/// List `scripts/*.luau` (enabled) and `scripts/.disabled/*.luau` (disabled).
/// Nested module trees such as `scripts/lib/**` are intentionally ignored.
pub fn list_scripts(runner_dir: &Path) -> Vec<ScriptItem> {
    let mut items = Vec::new();
    let dirs = [
        (runner_dir.join("scripts"), true),
        (runner_dir.join("scripts").join(DISABLED_DIR_NAME), false),
    ];
    for (dir, enabled) in dirs {
        for path in list_files(&dir, SCRIPT_EXTENSIONS) {
            let name = path
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("")
                .to_string();
            items.push(ScriptItem {
                name: name.clone(),
                path: absolute_path(&path),
                enabled,
                relative: name,
                size: safe_size(&path),
                is_module: false,
            });
        }
    }
    items
}

/// Enable or disable one script by moving it to/from `scripts/.disabled/`.
pub fn toggle_script(runner_dir: &Path, name: &str, enabled: bool) -> ViseResult<ScriptItem> {
    let (dst, safe_name) =
        move_plugin_or_script(runner_dir, name, enabled, "script", "scripts", SCRIPT_EXTENSIONS)?;
    let out_name = dst
        .file_name()
        .and_then(|s| s.to_str())
        .filter(|s| !s.is_empty())
        .map(String::from)
        .unwrap_or(safe_name);
    Ok(ScriptItem {
        name: out_name.clone(),
        path: absolute_path(&dst),
        enabled,
        relative: out_name,
        size: safe_size(&dst),
        is_module: false,
    })
}

// ---------------------------------------------------------------------------
// Assets, Packages, Grouping, and Inspection
// ---------------------------------------------------------------------------

fn classify_stream_ext(ext: &str) -> &'static str {
    let low = ext.to_ascii_lowercase();
    if MODEL_STREAM_EXTENSIONS.iter().any(|&e| e == low) {
        "model"
    } else if TEXTURE_STREAM_EXTENSIONS.iter().any(|&e| e == low) {
        "texture"
    } else if ANIM_STREAM_EXTENSIONS.iter().any(|&e| e == low) {
        "anim"
    } else {
        "stream"
    }
}

fn stream_badge(cat: &str) -> &'static str {
    match cat {
        "model" => "MODEL",
        "texture" => "TEXTURE",
        "anim" => "ANIM",
        _ => "STREAM",
    }
}

fn stream_count_key(cat: &str) -> &'static str {
    match cat {
        "model" => "models",
        "texture" => "textures",
        "anim" => "anims",
        _ => "stream",
    }
}

/// List installed models, textures, packages, and loose VFS overrides.
pub fn list_assets(runner_dir: &Path) -> Vec<AssetItem> {
    let mut items = Vec::new();

    // 1. Streamed models, drawables, animations, and streaming add-ons (mods/stream/)
    let stream_root = runner_dir.join("mods").join("stream");
    for (base, enabled) in [
        (stream_root.clone(), true),
        (stream_root.join(DISABLED_DIR_NAME), false),
    ] {
        for (rel, full) in walk_asset_files(&base, &[]) {
            let Some(fname) = full.file_name().and_then(|s| s.to_str()) else {
                continue;
            };
            let ext = ext_with_dot_lower(fname);
            if ext.is_empty() || STREAM_IGNORED_EXTENSIONS.iter().any(|&e| e == ext) {
                continue;
            }
            let cat = classify_stream_ext(&ext);
            items.push(AssetItem {
                name: rel.clone(),
                category: cat.to_string(),
                path: absolute_path(&full),
                relative: rel,
                enabled,
                size: safe_size(&full),
                detail: "mods/stream".to_string(),
                toggleable: true,
            });
        }
    }

    // 2. DirectStorage textures (mods/textures/**/*.dgtex)
    let tex_root = runner_dir.join("mods").join("textures");
    for (base, enabled) in [
        (tex_root.clone(), true),
        (tex_root.join(DISABLED_DIR_NAME), false),
    ] {
        for (rel, full) in walk_asset_files(&base, &[]) {
            let Some(fname) = full.file_name().and_then(|s| s.to_str()) else {
                continue;
            };
            if ext_with_dot_lower(fname) != ".dgtex" {
                continue;
            }
            items.push(AssetItem {
                name: rel.clone(),
                category: "texture".to_string(),
                path: absolute_path(&full),
                relative: rel,
                enabled,
                size: safe_size(&full),
                detail: "mods/textures".to_string(),
                toggleable: true,
            });
        }
    }

    // 3. One-folder VISE mod packages (packages/<id>/)
    let pkg_root = runner_dir.join("packages");
    for (base, enabled) in [
        (pkg_root.clone(), true),
        (pkg_root.join(DISABLED_DIR_NAME), false),
    ] {
        if is_reparse_point(&base) || !base.is_dir() {
            continue;
        }
        let Ok(rd) = fs::read_dir(&base) else {
            continue;
        };
        let mut children: Vec<(String, String, PathBuf)> = Vec::new();
        for entry in rd.flatten() {
            let child = entry.path();
            let Some(cname) = child.file_name().and_then(|s| s.to_str()) else {
                continue;
            };
            if cname.starts_with('.') || is_reparse_point(&child) || !child.is_dir() {
                continue;
            }
            children.push((cname.to_ascii_lowercase(), cname.to_string(), child));
        }
        children.sort_by(|a, b| a.0.cmp(&b.0));

        for (_, child_name, child) in children {
            let mut manifest_path = child.join("vise.mod.json");
            if !manifest_path.is_file() {
                manifest_path = child.join("vise-package.json");
            }
            let mut display_name = child_name.clone();
            let mut version_tag = "packages/".to_string();
            if manifest_path.is_file() && !is_reparse_point(&manifest_path) {
                if let Ok(raw) = fs::read_to_string(&manifest_path) {
                    let cleaned = raw.trim_start_matches('\u{FEFF}');
                    if let Ok(Value::Object(meta)) = serde_json::from_str::<Value>(cleaned) {
                        if let Some(n) = meta.get("name").and_then(Value::as_str) {
                            let t = n.trim();
                            if !t.is_empty() {
                                display_name = t.to_string();
                            }
                        }
                        if let Some(v) = meta.get("version").and_then(Value::as_str) {
                            let t = v.trim();
                            if !t.is_empty() {
                                version_tag = format!("v{}", t);
                            }
                        }
                    }
                }
            }
            items.push(AssetItem {
                name: display_name,
                category: "package".to_string(),
                path: absolute_path(&child),
                relative: child_name,
                enabled,
                size: dir_size(&child),
                detail: version_tag,
                toggleable: true,
            });
        }
    }

    // 4. Loose VFS overrides (mods/<mount>/...)
    let mods_root = runner_dir.join("mods");
    for (base, enabled) in [
        (mods_root.clone(), true),
        (mods_root.join(DISABLED_DIR_NAME), false),
    ] {
        for (rel, full) in walk_asset_files(&base, RESERVED_MODS_SUBDIRS) {
            let parts: Vec<&str> = rel.split('/').collect();
            if parts.len() < 2 {
                continue;
            }
            let Some(fname) = full.file_name().and_then(|s| s.to_str()) else {
                continue;
            };
            let low_name = fname.to_ascii_lowercase();
            if low_name.ends_with(".vpatch.json")
                || low_name.ends_with(".asi")
                || low_name == "vicehook.dll"
            {
                continue;
            }
            let detail = format!("{}:/", parts[0]);
            items.push(AssetItem {
                name: rel.clone(),
                category: "override".to_string(),
                path: absolute_path(&full),
                relative: rel,
                enabled,
                size: safe_size(&full),
                detail,
                toggleable: true,
            });
        }
    }

    items
}

fn loose_asset_bucket_key(asset: &AssetItem) -> Option<String> {
    let rel = asset.relative.replace('\\', "/");
    let parts: Vec<&str> = rel.split('/').filter(|p| !p.is_empty()).collect();
    if asset.category == "override" {
        if parts.len() < 3 {
            return None;
        }
        return Some(format!(
            "override:{}/{}",
            parts[0].to_ascii_lowercase(),
            parts[1].to_ascii_lowercase()
        ));
    }
    if asset.detail == "mods/stream" {
        if parts.len() < 2 {
            return None;
        }
        if parts[0].eq_ignore_ascii_case("addon") && parts.len() >= 3 {
            return Some(format!("mods/stream/addon/{}", parts[1].to_ascii_lowercase()));
        }
        return Some(format!("mods/stream/{}", parts[0].to_ascii_lowercase()));
    }
    if asset.detail == "mods/textures" {
        if parts.len() < 2 {
            return None;
        }
        return Some(format!("mods/textures/{}", parts[0].to_ascii_lowercase()));
    }
    None
}

/// Count logical loose-asset items (folder groups collapsed to 1, excluding packages).
pub fn count_grouped_loose_assets(assets: &[AssetItem]) -> usize {
    let mut buckets: HashSet<String> = HashSet::new();
    let mut standalone: usize = 0;
    for asset in assets {
        if asset.category == "package" {
            continue;
        }
        match loose_asset_bucket_key(asset) {
            Some(key) => {
                buckets.insert(key);
            }
            None => {
                standalone += 1;
            }
        }
    }
    buckets.len() + standalone
}

fn safe_package_member(pkg_dir: &Path, raw_rel: &str) -> Option<(String, PathBuf)> {
    let parts = validate_relative_asset_path(raw_rel, "package member").ok()?;
    let mut cur = pkg_dir.to_path_buf();
    for part in &parts {
        cur.push(part);
        if is_reparse_point(&cur) {
            return None;
        }
    }
    if !cur.is_file() {
        return None;
    }
    let resolved_root = fs::canonicalize(pkg_dir).ok()?;
    let resolved_file = fs::canonicalize(&cur).ok()?;
    if !resolved_file.starts_with(&resolved_root) {
        return None;
    }
    Some((parts.join("/"), cur))
}

fn make_child_json(
    name: &str,
    relative: &str,
    full: &Path,
    category: &str,
    sub_category: &str,
    badge: &str,
    enabled: bool,
    toggleable: bool,
    undeclared: bool,
    warning: &str,
) -> Value {
    let size = safe_size(full);
    json!({
        "name": name,
        "relative": relative,
        "path": absolute_path(full).to_string_lossy().to_string(),
        "category": category,
        "sub_category": sub_category,
        "badge": badge,
        "size": size,
        "size_label": format_size(size),
        "enabled": enabled,
        "toggleable": toggleable,
        "undeclared": undeclared,
        "warning": warning,
    })
}

/// Inspect a one-folder VISE package directory for manifest metadata and children.
pub fn inspect_package_contents(pkg_dir: &Path, enabled: bool) -> Value {
    let mut counts: HashMap<&'static str, usize> = HashMap::from([
        ("scripts", 0),
        ("plugins", 0),
        ("models", 0),
        ("textures", 0),
        ("anims", 0),
        ("stream", 0),
        ("patches", 0),
        ("overrides", 0),
        ("assets", 0),
        ("total", 0),
    ]);

    let default_id = pkg_dir
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_string();

    let mut pkg_id = default_id.clone();
    let mut pkg_name = default_id;
    let mut version = String::new();
    let mut author = String::new();
    let mut description = String::new();
    let mut entry_rel = String::new();
    let mut declared_plugins: Vec<String> = Vec::new();
    let mut load_order: i64 = 0;
    let mut has_manifest = false;
    let mut children: Vec<Value> = Vec::new();

    if !is_reparse_point(pkg_dir) && pkg_dir.is_dir() {
        let mut manifest_path = pkg_dir.join("vise.mod.json");
        if !manifest_path.is_file() {
            manifest_path = pkg_dir.join("vise-package.json");
        }
        if manifest_path.is_file() && !is_reparse_point(&manifest_path) {
            if let Ok(raw) = fs::read_to_string(&manifest_path) {
                let cleaned = raw.trim_start_matches('\u{FEFF}');
                if let Ok(Value::Object(meta)) = serde_json::from_str::<Value>(cleaned) {
                    has_manifest = true;
                    if let Some(s) = meta.get("id").and_then(Value::as_str) {
                        let t = s.trim();
                        if !t.is_empty() {
                            pkg_id = t.to_string();
                        }
                    }
                    if let Some(s) = meta.get("name").and_then(Value::as_str) {
                        let t = s.trim();
                        if !t.is_empty() {
                            pkg_name = t.to_string();
                        } else {
                            pkg_name = pkg_id.clone();
                        }
                    } else {
                        pkg_name = pkg_id.clone();
                    }
                    if let Some(s) = meta.get("version").and_then(Value::as_str) {
                        let t = s.trim();
                        if !t.is_empty() {
                            version = t.to_string();
                        }
                    }
                    if let Some(s) = meta.get("author").and_then(Value::as_str) {
                        let t = s.trim();
                        if !t.is_empty() {
                            author = t.to_string();
                        }
                    }
                    if let Some(s) = meta.get("description").and_then(Value::as_str) {
                        let t = s.trim();
                        if !t.is_empty() {
                            description = t.to_string();
                        }
                    }
                    if let Some(s) = meta.get("entry").and_then(Value::as_str) {
                        let t = s.trim().replace('\\', "/");
                        if !t.is_empty() {
                            entry_rel = t;
                        }
                    }
                    if let Some(arr) = meta.get("plugins").and_then(Value::as_array) {
                        declared_plugins = arr
                            .iter()
                            .filter_map(Value::as_str)
                            .map(|s| s.trim().replace('\\', "/"))
                            .filter(|s| !s.is_empty())
                            .collect();
                    }
                    if let Some(v) = meta.get("load_order").and_then(Value::as_i64) {
                        load_order = v;
                    }
                }
            }
        }

        // 1. Scripts (declared entry + scripts/**/*.luau)
        let mut seen_scripts: HashSet<String> = HashSet::new();
        if !entry_rel.is_empty() {
            if let Some((norm_rel, full)) = safe_package_member(pkg_dir, &entry_rel) {
                let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
                let ext = ext_with_dot_lower(fname);
                if SCRIPT_EXTENSIONS.iter().any(|&e| e == ext) {
                    seen_scripts.insert(norm_rel.to_ascii_lowercase());
                    children.push(make_child_json(
                        fname,
                        &norm_rel,
                        &full,
                        "script",
                        "scripts",
                        "LUAU",
                        enabled,
                        false,
                        false,
                        "",
                    ));
                    *counts.get_mut("scripts").unwrap() += 1;
                }
            }
        }
        let scripts_dir = pkg_dir.join("scripts");
        for (rel, full) in walk_asset_files(&scripts_dir, &[]) {
            let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
            let ext = ext_with_dot_lower(fname);
            if !SCRIPT_EXTENSIONS.iter().any(|&e| e == ext) {
                continue;
            }
            let pkg_rel = format!("scripts/{}", rel);
            let key = pkg_rel.to_ascii_lowercase();
            if seen_scripts.contains(&key) {
                continue;
            }
            seen_scripts.insert(key);
            children.push(make_child_json(
                fname,
                &pkg_rel,
                &full,
                "script",
                "scripts",
                "LUAU",
                enabled,
                false,
                false,
                "",
            ));
            *counts.get_mut("scripts").unwrap() += 1;
        }

        // 2. Plugins (declared .asi/.so + undeclared .asi warning)
        let mut seen_plugins: HashSet<String> = HashSet::new();
        for decl in &declared_plugins {
            if let Some((norm_rel, full)) = safe_package_member(pkg_dir, decl) {
                let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
                let ext = ext_with_dot_lower(fname);
                let key = norm_rel.to_ascii_lowercase();
                if (ext != ".asi" && ext != ".so") || seen_plugins.contains(&key) {
                    continue;
                }
                seen_plugins.insert(key);
                let badge = if ext == ".asi" { "ASI" } else { "SO" };
                children.push(make_child_json(
                    fname,
                    &norm_rel,
                    &full,
                    "plugin",
                    "plugins",
                    badge,
                    enabled,
                    false,
                    false,
                    "",
                ));
                *counts.get_mut("plugins").unwrap() += 1;
            }
        }
        for (rel, full) in walk_asset_files(pkg_dir, &[]) {
            let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
            if ext_with_dot_lower(fname) != ".asi" {
                continue;
            }
            let key = rel.to_ascii_lowercase();
            if seen_plugins.contains(&key) {
                continue;
            }
            seen_plugins.insert(key);
            children.push(make_child_json(
                fname,
                &rel,
                &full,
                "plugin",
                "plugins",
                "ASI",
                false,
                false,
                true,
                "Undeclared in vise.mod.json plugins list (not loaded by VISE)",
            ));
            *counts.get_mut("plugins").unwrap() += 1;
        }

        // 3. Stream (stream/** and stream/.disabled/**)
        let stream_dir = pkg_dir.join("stream");
        let mut stream_children: Vec<(String, Value)> = Vec::new();
        for (base, sub_enabled) in [
            (stream_dir.clone(), true),
            (stream_dir.join(DISABLED_DIR_NAME), false),
        ] {
            for (rel, full) in walk_asset_files(&base, &[]) {
                let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
                let ext = ext_with_dot_lower(fname);
                if ext.is_empty() || STREAM_IGNORED_EXTENSIONS.iter().any(|&e| e == ext) {
                    continue;
                }
                let cat = classify_stream_ext(&ext);
                *counts.get_mut(stream_count_key(cat)).unwrap() += 1;
                stream_children.push((
                    rel.to_ascii_lowercase(),
                    make_child_json(
                        fname,
                        &rel,
                        &full,
                        cat,
                        "stream",
                        stream_badge(cat),
                        sub_enabled,
                        true,
                        false,
                        "",
                    ),
                ));
            }
        }
        stream_children.sort_by(|a, b| a.0.cmp(&b.0));
        children.extend(stream_children.into_iter().map(|(_, v)| v));

        // 4. Textures (textures/**/*.dgtex and textures/.disabled/**/*.dgtex)
        let tex_dir = pkg_dir.join("textures");
        let mut tex_children: Vec<(String, Value)> = Vec::new();
        for (base, sub_enabled) in [
            (tex_dir.clone(), true),
            (tex_dir.join(DISABLED_DIR_NAME), false),
        ] {
            for (rel, full) in walk_asset_files(&base, &[]) {
                let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
                let ext = ext_with_dot_lower(fname);
                if !TEXTURE_EXTENSIONS.iter().any(|&e| e == ext) {
                    continue;
                }
                *counts.get_mut("textures").unwrap() += 1;
                tex_children.push((
                    rel.to_ascii_lowercase(),
                    make_child_json(
                        fname,
                        &rel,
                        &full,
                        "texture",
                        "textures",
                        "TEXTURE",
                        sub_enabled,
                        true,
                        false,
                        "",
                    ),
                ));
            }
        }
        tex_children.sort_by(|a, b| a.0.cmp(&b.0));
        children.extend(tex_children.into_iter().map(|(_, v)| v));

        // 5. Patches (patches/**/*.vpatch.json and patches/.disabled/**/*.vpatch.json)
        let patch_dir = pkg_dir.join("patches");
        let mut patch_children: Vec<(String, Value)> = Vec::new();
        for (base, sub_enabled) in [
            (patch_dir.clone(), true),
            (patch_dir.join(DISABLED_DIR_NAME), false),
        ] {
            for (rel, full) in walk_asset_files(&base, &[]) {
                let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
                if !fname.to_ascii_lowercase().ends_with(".vpatch.json") {
                    continue;
                }
                *counts.get_mut("patches").unwrap() += 1;
                patch_children.push((
                    rel.to_ascii_lowercase(),
                    make_child_json(
                        fname,
                        &rel,
                        &full,
                        "patch",
                        "patches",
                        "PATCH",
                        sub_enabled,
                        true,
                        false,
                        "",
                    ),
                ));
            }
        }
        patch_children.sort_by(|a, b| a.0.cmp(&b.0));
        children.extend(patch_children.into_iter().map(|(_, v)| v));

        // 6. Overrides (overrides/<mount>/** and overrides/.disabled/<mount>/**)
        let ov_dir = pkg_dir.join("overrides");
        let mut ov_children: Vec<(String, Value)> = Vec::new();
        for (base, sub_enabled) in [
            (ov_dir.clone(), true),
            (ov_dir.join(DISABLED_DIR_NAME), false),
        ] {
            for (rel, full) in walk_asset_files(&base, &[]) {
                if rel.split('/').count() < 2 {
                    continue;
                }
                let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
                let low_name = fname.to_ascii_lowercase();
                if low_name.ends_with(".vpatch.json")
                    || low_name.ends_with(".asi")
                    || low_name == "vicehook.dll"
                {
                    continue;
                }
                *counts.get_mut("overrides").unwrap() += 1;
                ov_children.push((
                    rel.to_ascii_lowercase(),
                    make_child_json(
                        fname,
                        &rel,
                        &full,
                        "override",
                        "overrides",
                        "VFS",
                        sub_enabled,
                        true,
                        false,
                        "",
                    ),
                ));
            }
        }
        ov_children.sort_by(|a, b| a.0.cmp(&b.0));
        children.extend(ov_children.into_iter().map(|(_, v)| v));

        // 7. Assets (assets/**)
        let assets_dir = pkg_dir.join("assets");
        for (rel, full) in walk_asset_files(&assets_dir, &[]) {
            let fname = full.file_name().and_then(|s| s.to_str()).unwrap_or("");
            children.push(make_child_json(
                fname,
                &format!("assets/{}", rel),
                &full,
                "asset",
                "assets",
                "ASSET",
                enabled,
                false,
                false,
                "",
            ));
            *counts.get_mut("assets").unwrap() += 1;
        }
    }

    *counts.get_mut("total").unwrap() = children.len();

    json!({
        "id": pkg_id,
        "name": pkg_name,
        "version": version,
        "author": author,
        "description": description,
        "entry": entry_rel,
        "plugins": declared_plugins,
        "load_order": load_order,
        "has_manifest": has_manifest,
        "enabled": enabled,
        "counts": {
            "scripts": counts["scripts"],
            "plugins": counts["plugins"],
            "models": counts["models"],
            "textures": counts["textures"],
            "anims": counts["anims"],
            "stream": counts["stream"],
            "patches": counts["patches"],
            "overrides": counts["overrides"],
            "assets": counts["assets"],
            "total": counts["total"],
        },
        "children": children,
    })
}

/// Enable or disable one toggleable asset (`stream`, `textures`, `patches`, `overrides`)
/// inside either an active (`packages/<id>/`) or disabled (`packages/.disabled/<id>/`) package.
pub fn toggle_package_subitem(
    runner_dir: &Path,
    pkg_id: &str,
    sub_category: &str,
    sub_relative: &str,
    enabled: bool,
) -> ViseResult<Value> {
    let pkg_parts = validate_relative_asset_path(pkg_id, "package")?;
    if pkg_parts.len() != 1 {
        return Err(ViseError::mod_err(
            "Package sub-item toggle expects a single package directory id.",
        ));
    }
    let pkg_name = &pkg_parts[0];

    let sub_cat = sub_category.trim().to_ascii_lowercase();
    if !PACKAGE_TOGGLE_SUBCATS.iter().any(|&c| c == sub_cat) {
        return Err(ViseError::mod_err(format!(
            "Unsupported package sub-category {:?} (only stream, textures, patches, and overrides can be toggled individually).",
            sub_category
        )));
    }

    let rel_parts = validate_relative_asset_path(sub_relative, &sub_cat)?;
    let last_low = rel_parts.last().unwrap().to_ascii_lowercase();
    if sub_cat == "overrides" && rel_parts.len() < 2 {
        return Err(ViseError::mod_err(format!(
            "Invalid package override path: {:?}",
            sub_relative
        )));
    }
    if sub_cat == "textures" && !TEXTURE_EXTENSIONS.iter().any(|ext| last_low.ends_with(ext)) {
        return Err(ViseError::mod_err(format!(
            "Invalid package texture path: {:?}",
            sub_relative
        )));
    }
    if sub_cat == "patches" && !last_low.ends_with(".vpatch.json") {
        return Err(ViseError::mod_err(format!(
            "Invalid package patch path: {:?}",
            sub_relative
        )));
    }

    let packages_base = runner_dir.join("packages");
    let disabled_packages = packages_base.join(DISABLED_DIR_NAME);
    check_toggle_dirs(&packages_base, &disabled_packages, "package")?;

    let active_pkg = packages_base.join(pkg_name);
    let disabled_pkg = disabled_packages.join(pkg_name);
    if is_reparse_point(&active_pkg) || is_reparse_point(&disabled_pkg) {
        return Err(ViseError::mod_err(format!(
            "Refusing to operate on symlinked package '{}'.",
            pkg_name
        )));
    }

    let (pkg_root, pkg_enabled) = if active_pkg.is_dir() {
        (active_pkg, true)
    } else if disabled_pkg.is_dir() {
        (disabled_pkg, false)
    } else {
        return Err(ViseError::mod_err(format!(
            "Package '{}' was not found.",
            pkg_name
        )));
    };

    let sub_root = pkg_root.join(&sub_cat);
    let sub_disabled = sub_root.join(DISABLED_DIR_NAME);
    check_toggle_dirs(&sub_root, &sub_disabled, &sub_cat)?;

    let (src_root, dst_root) = if enabled {
        (&sub_disabled, &sub_root)
    } else {
        (&sub_root, &sub_disabled)
    };
    check_no_reparse_chain(src_root, &rel_parts, &sub_cat)?;
    check_no_reparse_chain(dst_root, &rel_parts, &sub_cat)?;

    let src = join_parts(src_root, &rel_parts);
    let dst = join_parts(dst_root, &rel_parts);
    let rel_posix = rel_parts.join("/");
    if is_reparse_point(&src) {
        return Err(ViseError::mod_err(format!(
            "Refusing to move symlinked package item: '{}'",
            src.display()
        )));
    }
    if !src.is_file() {
        return Err(ViseError::mod_err(format!(
            "Package item '{}/{}' was not found in '{}'.",
            sub_cat,
            rel_posix,
            src_root.display()
        )));
    }
    if path_exists_or_reparse(&dst) {
        return Err(ViseError::mod_err(format!(
            "Destination already exists: '{}'",
            dst.display()
        )));
    }

    if let Some(parent) = dst.parent() {
        fs::create_dir_all(parent).map_err(|e| {
            ViseError::mod_err(format!(
                "Failed to toggle package item '{}/{}': {}",
                sub_cat, rel_posix, e
            ))
        })?;
    }
    move_path(&src, &dst).map_err(|e| {
        ViseError::mod_err(format!(
            "Failed to toggle package item '{}/{}': {}",
            sub_cat, rel_posix, e
        ))
    })?;
    if let Some(src_parent) = src.parent() {
        prune_empty_parents(src_parent, &sub_root);
    }

    let dst_name = dst
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_string();
    let size = safe_size(&dst);

    Ok(json!({
        "pkg_id": pkg_name,
        "pkg_enabled": pkg_enabled,
        "sub_category": sub_cat,
        "relative": rel_posix,
        "name": dst_name,
        "path": absolute_path(&dst).to_string_lossy().to_string(),
        "enabled": enabled,
        "size": size,
    }))
}

struct ResolvedAssetTarget {
    cat: String,
    parts: Vec<String>,
    base_dir: PathBuf,
    is_dir_asset: bool,
    detail: String,
}

fn resolve_asset_target(
    root: &Path,
    category: &str,
    relative: &str,
) -> ViseResult<ResolvedAssetTarget> {
    let cat = category.trim().to_ascii_lowercase();
    let kind = if cat.is_empty() { "asset" } else { cat.as_str() };
    let parts = validate_relative_asset_path(relative, kind)?;

    let (base_dir, is_dir_asset, detail) = match cat.as_str() {
        "model" | "anim" | "stream" => (
            root.join("mods").join("stream"),
            false,
            "mods/stream".to_string(),
        ),
        "texture" => {
            if parts.last().unwrap().to_ascii_lowercase().ends_with(".dgtex") {
                (
                    root.join("mods").join("textures"),
                    false,
                    "mods/textures".to_string(),
                )
            } else {
                (
                    root.join("mods").join("stream"),
                    false,
                    "mods/stream".to_string(),
                )
            }
        }
        "package" => {
            if parts.len() != 1 {
                return Err(ViseError::mod_err(
                    "Package toggle expects a single package directory id.",
                ));
            }
            (root.join("packages"), true, "packages/".to_string())
        }
        "override" => {
            let first_low = parts[0].to_ascii_lowercase();
            if parts.len() < 2 || RESERVED_MODS_SUBDIRS.iter().any(|&r| r == first_low) {
                return Err(ViseError::mod_err(format!(
                    "Invalid override path: {:?}",
                    relative
                )));
            }
            (root.join("mods"), false, format!("{}:/", parts[0]))
        }
        _ => {
            return Err(ViseError::mod_err(format!(
                "Unsupported asset category: {:?}",
                category
            )));
        }
    };

    Ok(ResolvedAssetTarget {
        cat,
        parts,
        base_dir,
        is_dir_asset,
        detail,
    })
}

/// Enable or disable a model, texture, package, or loose VFS override.
pub fn toggle_asset(
    runner_dir: &Path,
    category: &str,
    relative: &str,
    enabled: bool,
) -> ViseResult<AssetItem> {
    let target = resolve_asset_target(runner_dir, category, relative)?;
    let disabled_dir = target.base_dir.join(DISABLED_DIR_NAME);
    let (src_root, dst_root) = if enabled {
        (&disabled_dir, &target.base_dir)
    } else {
        (&target.base_dir, &disabled_dir)
    };
    check_toggle_dirs(src_root, dst_root, &target.cat)?;
    check_no_reparse_chain(src_root, &target.parts, &target.cat)?;
    check_no_reparse_chain(dst_root, &target.parts, &target.cat)?;

    let src = join_parts(src_root, &target.parts);
    let dst = join_parts(dst_root, &target.parts);
    let rel_posix = target.parts.join("/");

    if is_reparse_point(&src) {
        return Err(ViseError::mod_err(format!(
            "Refusing to move symlinked asset: '{}'",
            src.display()
        )));
    }
    if target.is_dir_asset {
        if !src.is_dir() {
            return Err(ViseError::mod_err(format!(
                "Package '{}' was not found in '{}'",
                target.parts[0],
                src_root.display()
            )));
        }
    } else if !src.is_file() {
        return Err(ViseError::mod_err(format!(
            "Asset '{}' was not found in '{}'",
            rel_posix,
            src_root.display()
        )));
    }
    if path_exists_or_reparse(&dst) {
        return Err(ViseError::mod_err(format!(
            "Destination already exists: '{}'",
            dst.display()
        )));
    }

    if let Some(parent) = dst.parent() {
        fs::create_dir_all(parent).map_err(|e| {
            ViseError::mod_err(format!("Failed to move asset '{}': {}", rel_posix, e))
        })?;
    }
    move_path(&src, &dst).map_err(|e| {
        ViseError::mod_err(format!("Failed to move asset '{}': {}", rel_posix, e))
    })?;
    if let Some(src_parent) = src.parent() {
        prune_empty_parents(src_parent, src_root);
    }

    let size = if target.is_dir_asset {
        dir_size(&dst)
    } else {
        safe_size(&dst)
    };
    Ok(AssetItem {
        name: if target.is_dir_asset {
            target.parts[0].clone()
        } else {
            rel_posix.clone()
        },
        category: target.cat,
        path: absolute_path(&dst),
        relative: rel_posix,
        enabled,
        size,
        detail: target.detail,
        toggleable: true,
    })
}

struct GroupPlanItem {
    already: bool,
    src_root: PathBuf,
    dst_root: PathBuf,
    src: PathBuf,
    dst: PathBuf,
}

fn toggle_asset_group_with_mover<F>(
    runner_dir: &Path,
    items: &[(String, String)],
    enabled: bool,
    mut mover: F,
) -> ViseResult<usize>
where
    F: FnMut(&Path, &Path) -> io::Result<()>,
{
    if items.is_empty() {
        return Err(ViseError::mod_err("No assets provided for group toggle."));
    }

    let mut plan: Vec<GroupPlanItem> = Vec::new();
    let mut seen: HashSet<(String, String)> = HashSet::new();

    for (raw_cat, raw_rel) in items {
        let target = resolve_asset_target(runner_dir, raw_cat, raw_rel)?;
        let rel_posix = target.parts.join("/");
        let dedup_key = (target.cat.clone(), rel_posix.to_ascii_lowercase());
        if !seen.insert(dedup_key) {
            continue;
        }

        let disabled_dir = target.base_dir.join(DISABLED_DIR_NAME);
        check_toggle_dirs(&target.base_dir, &disabled_dir, &target.cat)?;
        check_no_reparse_chain(&target.base_dir, &target.parts, &target.cat)?;
        check_no_reparse_chain(&disabled_dir, &target.parts, &target.cat)?;

        let active_path = join_parts(&target.base_dir, &target.parts);
        let disabled_path = join_parts(&disabled_dir, &target.parts);
        if is_reparse_point(&active_path) || is_reparse_point(&disabled_path) {
            return Err(ViseError::mod_err(format!(
                "Refusing to move symlinked asset: '{}'",
                rel_posix
            )));
        }

        let active_ok = if target.is_dir_asset {
            active_path.is_dir()
        } else {
            active_path.is_file()
        };
        let disabled_ok = if target.is_dir_asset {
            disabled_path.is_dir()
        } else {
            disabled_path.is_file()
        };

        if active_ok && disabled_ok {
            return Err(ViseError::mod_err(format!(
                "Cannot toggle asset '{}': exists in both active and disabled folders.",
                rel_posix
            )));
        }
        if !active_ok && !disabled_ok {
            return Err(ViseError::mod_err(format!(
                "Asset '{}' was not found.",
                rel_posix
            )));
        }

        let already_in_state = (enabled && active_ok) || (!enabled && disabled_ok);
        let (src_root, dst_root, src, dst) = if enabled {
            (
                disabled_dir,
                target.base_dir,
                disabled_path,
                active_path,
            )
        } else {
            (
                target.base_dir,
                disabled_dir,
                active_path,
                disabled_path,
            )
        };
        if !already_in_state && path_exists_or_reparse(&dst) {
            return Err(ViseError::mod_err(format!(
                "Destination already exists: '{}'",
                dst.display()
            )));
        }

        plan.push(GroupPlanItem {
            already: already_in_state,
            src_root,
            dst_root,
            src,
            dst,
        });
    }

    let mut completed: Vec<(PathBuf, PathBuf, PathBuf)> = Vec::new();
    for entry in &plan {
        if entry.already {
            continue;
        }
        let move_res: io::Result<()> = (|| {
            if let Some(parent) = entry.dst.parent() {
                fs::create_dir_all(parent)?;
            }
            mover(&entry.src, &entry.dst)?;
            Ok(())
        })();

        if let Err(err) = move_res {
            for (orig_src, moved_dst, moved_dst_root) in completed.into_iter().rev() {
                if let Some(parent) = orig_src.parent() {
                    let _ = fs::create_dir_all(parent);
                }
                let _ = move_path(&moved_dst, &orig_src);
                if let Some(moved_parent) = moved_dst.parent() {
                    prune_empty_parents(moved_parent, &moved_dst_root);
                }
            }
            return Err(ViseError::mod_err(format!(
                "Failed to toggle asset group: {}",
                err
            )));
        }

        completed.push((
            entry.src.clone(),
            entry.dst.clone(),
            entry.dst_root.clone(),
        ));
        if let Some(src_parent) = entry.src.parent() {
            prune_empty_parents(src_parent, &entry.src_root);
        }
    }

    Ok(plan.len())
}

/// Validate and atomically toggle a group of assets to `enabled`.
///
/// Returns the number of logical assets in the group (matching `mods.py` `len(toggled)`).
/// Items already in the requested state are left untouched; any mid-batch move error
/// rolls back previously moved files atomically.
pub fn toggle_asset_group(
    runner_dir: &Path,
    items: &[(String, String)],
    enabled: bool,
) -> ViseResult<usize> {
    toggle_asset_group_with_mover(runner_dir, items, enabled, move_path)
}

// ---------------------------------------------------------------------------
// Summary & Proxy toggle
// ---------------------------------------------------------------------------

/// Return read-only counts of all existing user mods, scripts, models, and assets.
pub fn summarize_existing_mods(runner_dir: &Path) -> ExistingModsSummary {
    let mut summary = ExistingModsSummary::default();
    if !runner_dir.is_dir() {
        return summary;
    }

    let plugins = list_plugins(runner_dir);
    summary.user_plugins = plugins
        .iter()
        .filter(|p| !is_core_plugin_name(&p.name))
        .count();
    summary.scripts = list_scripts(runner_dir).len();

    let assets = list_assets(runner_dir);
    for asset in &assets {
        match asset.category.as_str() {
            "model" => summary.models += 1,
            "texture" => summary.textures += 1,
            "anim" => summary.anims += 1,
            "stream" => summary.stream += 1,
            "package" => summary.packages += 1,
            "override" => summary.overrides += 1,
            _ => {}
        }
    }
    summary.grouped_loose_assets = count_grouped_loose_assets(&assets);

    let patches_dir = runner_dir.join("mods").join("patches");
    if patches_dir.is_dir() && !is_reparse_point(&patches_dir) {
        summary.patches = walk_asset_files(&patches_dir, &[])
            .into_iter()
            .filter(|(_, p)| {
                p.file_name()
                    .and_then(|s| s.to_str())
                    .map(|n| n.to_ascii_lowercase().ends_with(".vpatch.json"))
                    .unwrap_or(false)
            })
            .count();
    }

    let mods_dir = runner_dir.join("mods");
    if mods_dir.is_dir() && !is_reparse_point(&mods_dir) {
        for entry in list_files(&mods_dir, PLUGIN_EXTENSIONS) {
            if let Some(name) = entry.file_name().and_then(|s| s.to_str()) {
                let low = name.to_ascii_lowercase();
                if low != "bogdymenu.asi" && !low.starts_with("vise-") {
                    summary.legacy_mods_asi += 1;
                }
            }
        }
    }

    summary.total = summary.user_plugins
        + summary.scripts
        + summary.models
        + summary.textures
        + summary.anims
        + summary.stream
        + summary.packages
        + summary.overrides
        + summary.patches
        + summary.legacy_mods_asi;
    summary.grouped_total = summary.user_plugins
        + summary.scripts
        + summary.packages
        + summary.grouped_loose_assets
        + summary.patches
        + summary.legacy_mods_asi;
    summary
}

/// True when `xinput1_4.dll` is active and no `xinput1_4.dll.off` lingers.
pub fn is_proxy_enabled(runner_dir: &Path) -> bool {
    let active = runner_dir.join(PROXY_NAME);
    let disabled = runner_dir.join(PROXY_DISABLED_NAME);
    active.is_file() && !disabled.exists()
}

/// Enable or disable the VISE proxy and return the resulting enabled state.
pub fn set_proxy_enabled(runner_dir: &Path, enabled: bool) -> ViseResult<bool> {
    let active = runner_dir.join(PROXY_NAME);
    let disabled = runner_dir.join(PROXY_DISABLED_NAME);
    if !runner_dir.is_dir() {
        return Err(ViseError::mod_err(format!(
            "Runner directory does not exist: '{}'",
            runner_dir.display()
        )));
    }

    for candidate in [&active, &disabled] {
        if is_reparse_point(candidate) {
            return Err(ViseError::mod_err(format!(
                "Refusing to toggle symlinked proxy file: '{}'",
                candidate.display()
            )));
        }
        if candidate.exists() && !candidate.is_file() {
            return Err(ViseError::mod_err(format!(
                "Proxy path is not a regular file: '{}'",
                candidate.display()
            )));
        }
    }

    if enabled {
        if active.exists() && disabled.exists() {
            return Err(ViseError::mod_err(
                "Both xinput1_4.dll and xinput1_4.dll.off exist; refusing to clobber xinput1_4.dll",
            ));
        }
        if active.is_file() {
            return Ok(true);
        }
        if !disabled.is_file() {
            return Err(ViseError::mod_err(format!(
                "No {} found in '{}' to enable VISE",
                PROXY_DISABLED_NAME,
                runner_dir.display()
            )));
        }
        fs::rename(&disabled, &active)
            .map_err(|e| ViseError::mod_err(format!("Failed to enable VISE proxy: {}", e)))?;
        return Ok(is_proxy_enabled(runner_dir));
    }

    if active.exists() && disabled.exists() {
        return Err(ViseError::mod_err(
            "Both xinput1_4.dll and xinput1_4.dll.off exist; refusing to overwrite xinput1_4.dll.off",
        ));
    }
    if disabled.exists() && !active.exists() {
        return Ok(false);
    }
    if !active.is_file() {
        return Err(ViseError::mod_err(format!(
            "No {} found in '{}' to disable VISE",
            PROXY_NAME,
            runner_dir.display()
        )));
    }
    fs::rename(&active, &disabled)
        .map_err(|e| ViseError::mod_err(format!("Failed to disable VISE proxy: {}", e)))?;
    Ok(is_proxy_enabled(runner_dir))
}

// ---------------------------------------------------------------------------
// Security filters, archive planner & smart mod installer
// ---------------------------------------------------------------------------

/// True for VISE core runtime files and foreign ASI loaders.
pub fn is_protected_runtime_name(filename: &str) -> bool {
    let low = filename.to_ascii_lowercase();
    if PROTECTED_CORE_NAMES.iter().any(|&p| p == low) {
        return true;
    }
    low.starts_with("scripthook") && low.ends_with(".dll")
}

/// True for dangerous executable / script extensions refused everywhere.
pub fn is_blocked_executable_name(filename: &str) -> bool {
    let ext = ext_with_dot_lower(filename);
    !ext.is_empty() && BLOCKED_EXECUTABLE_EXTENSIONS.iter().any(|&e| e == ext)
}

fn is_doc_filename(filename: &str) -> bool {
    let ext = ext_with_dot_lower(filename);
    if !SKIP_DOC_EXTS.iter().any(|&e| e == ext) {
        return false;
    }
    let stem = if ext.is_empty() {
        filename.to_ascii_lowercase()
    } else {
        file_stem_lower(filename)
    };
    for &prefix in SKIP_DOC_STEMS {
        if stem == prefix
            || stem.starts_with(&format!("{}-", prefix))
            || stem.starts_with(&format!("{}_", prefix))
            || stem.starts_with(&format!("{}.", prefix))
        {
            return true;
        }
    }
    false
}

fn is_always_skipped_entry(parts: &[String]) -> bool {
    if parts.len() > 1 {
        for seg in &parts[..parts.len() - 1] {
            let low = seg.to_ascii_lowercase();
            if SKIP_JUNK_DIRS.iter().any(|&d| d == low) {
                return true;
            }
        }
    }
    let leaf = match parts.last() {
        Some(l) => l,
        None => return false,
    };
    let low = leaf.to_ascii_lowercase();
    if low.starts_with("._") || SKIP_EXACT_NAMES.iter().any(|&n| n == low) {
        return true;
    }
    if is_doc_filename(leaf) {
        return true;
    }
    let ext = ext_with_dot_lower(leaf);
    !ext.is_empty() && SKIP_DEV_EXTENSIONS.iter().any(|&e| e == ext)
}

fn validate_zip_rel(name: &str) -> ViseResult<Vec<String>> {
    if name.is_empty() || name.contains('\0') || name.contains('\\') || name.starts_with('/') {
        return Err(ViseError::mod_err(format!("Unsafe archive entry: {:?}", name)));
    }
    let bytes = name.as_bytes();
    if bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic() {
        return Err(ViseError::mod_err(format!(
            "Unsafe archive entry (drive letter): {:?}",
            name
        )));
    }
    let mut parts = Vec::new();
    for part in name.split('/') {
        if part.is_empty() || part == "." {
            continue;
        }
        if part == ".." || part.contains(':') {
            return Err(ViseError::mod_err(format!(
                "Unsafe archive entry (traversal): {:?}",
                name
            )));
        }
        if part.chars().any(|ch| (ch as u32) < 0x20 || (ch as u32) == 0x7F) {
            return Err(ViseError::mod_err(format!(
                "Unsafe archive entry (control char): {:?}",
                name
            )));
        }
        parts.push(part.to_string());
    }
    if parts.is_empty() {
        return Err(ViseError::mod_err(format!("Unsafe archive entry: {:?}", name)));
    }
    Ok(parts)
}

/// Validate an archive or ledger path segment-by-segment for Windows/POSIX safety.
pub fn validate_archive_parts(name: &str) -> ViseResult<Vec<String>> {
    let parts = validate_zip_rel(name)?;
    for part in &parts {
        if part.ends_with(' ')
            || part.ends_with('.')
            || is_windows_reserved_name(part)
            || part
                .chars()
                .any(|c| matches!(c, '<' | '>' | '?' | '"' | '*' | '|' | '~'))
        {
            return Err(ViseError::mod_err(format!("Unsafe package path: {}", name)));
        }
    }
    Ok(parts)
}

/// Route a single bare mod filename to its canonical runner-relative destination.
pub fn route_single_mod_name(filename: &str) -> ViseResult<Option<String>> {
    let low = filename.to_ascii_lowercase();
    if is_protected_runtime_name(filename) {
        return Err(ViseError::mod_err(format!(
            "Refusing to overwrite protected VISE runtime file: {}",
            filename
        )));
    }
    if is_blocked_executable_name(filename) {
        return Err(ViseError::mod_err(format!(
            "Blocked executable file is not allowed: {}",
            filename
        )));
    }
    if low.ends_with(".asi") {
        return Ok(Some(format!("plugins/{}", filename)));
    }
    if low.ends_with(".luau") {
        return Ok(Some(format!("scripts/{}", filename)));
    }
    if low.ends_with(".dgtex") {
        return Ok(Some(format!("mods/textures/{}", filename)));
    }
    if low.ends_with(".vpatch.json") {
        return Ok(Some(format!("mods/patches/{}", filename)));
    }
    let ext = ext_with_dot_lower(filename);
    if !ext.is_empty() && STREAM_EXTENSIONS.iter().any(|&e| e == ext) {
        return Ok(Some(format!("mods/stream/{}", filename)));
    }
    Ok(None)
}

/// Validate a canonical runner-relative destination path.
pub fn validate_routed_dest(dest: &str, allow_disabled: bool) -> ViseResult<PathBuf> {
    let parts = validate_archive_parts(dest)?;
    let leaf = parts.last().unwrap();
    if is_protected_runtime_name(leaf) {
        return Err(ViseError::mod_err(format!(
            "Protected runtime file is not allowed: {}",
            dest
        )));
    }
    if is_blocked_executable_name(leaf) {
        return Err(ViseError::mod_err(format!(
            "Blocked executable file is not allowed: {}",
            dest
        )));
    }
    if !allow_disabled
        && parts
            .iter()
            .any(|p| p.eq_ignore_ascii_case(DISABLED_DIR_NAME))
    {
        return Err(ViseError::mod_err(format!(
            "Packages cannot manage disabled files directly: {}",
            dest
        )));
    }
    if parts.len() < 2 {
        return Err(ViseError::mod_err(format!(
            "Unsupported mod destination: {}",
            dest
        )));
    }
    match parts[0].as_str() {
        "plugins" | "scripts" | "mods" => Ok(join_parts(Path::new(""), &parts)),
        "packages" if parts.len() >= 3 => {
            if parts[1] == DISABLED_DIR_NAME {
                if allow_disabled && parts.len() >= 4 && is_valid_package_id(&parts[2]) {
                    return Ok(join_parts(Path::new(""), &parts));
                }
                return Err(ViseError::mod_err(format!(
                    "Unsupported mod destination: {}",
                    dest
                )));
            }
            if is_valid_package_id(&parts[1]) {
                return Ok(join_parts(Path::new(""), &parts));
            }
            Err(ViseError::mod_err(format!(
                "Unsupported mod destination: {}",
                dest
            )))
        }
        _ => Err(ViseError::mod_err(format!(
            "Unsupported mod destination: {}",
            dest
        ))),
    }
}

/// One destination file produced by `plan_mod_archive`.
#[derive(Debug, Clone)]
pub struct PlannedModEntry {
    pub dest: String,
    pub zip_index: Option<usize>,
    pub content: Option<Vec<u8>>,
    pub is_metadata_only: bool,
}

/// Validated destination plan and skipped non-runtime files for a mod ZIP.
#[derive(Debug, Clone)]
pub struct ModArchivePlan {
    pub entries: Vec<PlannedModEntry>,
    pub skipped_files: Vec<String>,
    pub skipped_protected: Vec<String>,
}

fn strip_leading_dir(parts: &[String], dirname: &str) -> Vec<String> {
    if parts.len() >= 2 && parts[0].eq_ignore_ascii_case(dirname) {
        parts[1..].to_vec()
    } else {
        parts.to_vec()
    }
}

fn stream_subpath(parts: &[String]) -> String {
    let clean = strip_leading_dir(parts, "stream");
    if clean.len() >= 2 && clean[clean.len() - 2].eq_ignore_ascii_case("addon") {
        format!("addon/{}", clean.last().unwrap())
    } else {
        clean.join("/")
    }
}

fn is_direct_mod_file(filename: &str) -> bool {
    let low = filename.to_ascii_lowercase();
    if low.ends_with(".asi")
        || low.ends_with(".luau")
        || low.ends_with(".dgtex")
        || low.ends_with(".vpatch.json")
    {
        return true;
    }
    let ext = ext_with_dot_lower(filename);
    !ext.is_empty() && STREAM_EXTENSIONS.iter().any(|&e| e == ext)
}

fn is_companion_config_ext(filename: &str) -> bool {
    let ext = ext_with_dot_lower(filename);
    !ext.is_empty() && COMPANION_CONFIG_EXTENSIONS.iter().any(|&e| e == ext)
}

fn is_stream_file(filename: &str) -> bool {
    let ext = ext_with_dot_lower(filename);
    !ext.is_empty() && STREAM_EXTENSIONS.iter().any(|&e| e == ext)
}

struct KeptEntry {
    zip_index: usize,
    orig_posix: String,
    parts: Vec<String>,
}

/// Inspect a mod ZIP archive and build a validated runner-relative install plan.
pub fn plan_mod_archive<R: Read + io::Seek>(
    archive: &mut ZipArchive<R>,
    archive_name: &str,
    preferred_slug: Option<&str>,
    max_entries: usize,
    max_bytes: u64,
) -> ViseResult<ModArchivePlan> {
    let entry_count = archive.len();
    if entry_count > max_entries {
        return Err(ViseError::mod_err("Archive exceeds installation limits."));
    }

    let mut total_uncompressed: u64 = 0;
    let mut skipped_files: Vec<String> = Vec::new();
    let mut skipped_protected: Vec<String> = Vec::new();
    let mut kept: Vec<KeptEntry> = Vec::new();

    // Step 1: Hard security scan + universal skip rules.
    for idx in 0..entry_count {
        let file = archive.by_index(idx).map_err(|e| {
            ViseError::mod_err(format!("Invalid mod archive '{}': {}", archive_name, e))
        })?;
        total_uncompressed = total_uncompressed
            .checked_add(file.size())
            .ok_or_else(|| ViseError::mod_err("Archive exceeds installation limits."))?;
        if total_uncompressed > max_bytes {
            return Err(ViseError::mod_err("Archive exceeds installation limits."));
        }

        let orig = file.name().to_string();
        let is_dir = file.is_dir() || orig.ends_with('/');
        let unix_mode = file.unix_mode();
        drop(file);

        let parts = validate_archive_parts(&orig)?;
        if let Some(mode) = unix_mode {
            if (mode & 0o170000) == 0o120000 {
                return Err(ViseError::mod_err(format!(
                    "Archive links are unsupported: {:?}",
                    orig
                )));
            }
        }
        if parts
            .iter()
            .any(|p| p.eq_ignore_ascii_case(DISABLED_DIR_NAME))
        {
            return Err(ViseError::mod_err(
                "Packages cannot manage disabled files directly.",
            ));
        }
        if is_dir {
            continue;
        }

        let leaf = parts.last().unwrap();
        if is_blocked_executable_name(leaf) {
            return Err(ViseError::mod_err(format!(
                "Blocked executable file is not allowed in mod archive: {}",
                orig
            )));
        }
        let orig_posix = parts.join("/");
        if is_protected_runtime_name(leaf) {
            skipped_files.push(orig_posix.clone());
            skipped_protected.push(orig_posix);
            continue;
        }
        if is_always_skipped_entry(&parts) {
            skipped_files.push(orig_posix);
            continue;
        }
        kept.push(KeptEntry {
            zip_index: idx,
            orig_posix,
            parts,
        });
    }

    // Step 2: Strip wrapper directories (single outer dir, Larp/, VODKA/, ViceHook/, etc.)
    // while skipping stray root-level .txt documentation files at each unwrapped level.
    let mut logical = kept;
    let mut wrapper_name: Option<String> = None;

    while !logical.is_empty() {
        let mut next_logical = Vec::with_capacity(logical.len());
        let mut dropped_txt = false;
        for item in logical {
            if item.parts.len() == 1 && item.parts[0].to_ascii_lowercase().ends_with(".txt") {
                skipped_files.push(item.orig_posix);
                dropped_txt = true;
            } else {
                next_logical.push(item);
            }
        }
        logical = next_logical;
        if logical.is_empty() {
            break;
        }

        let tops: HashSet<&str> = logical.iter().map(|i| i.parts[0].as_str()).collect();
        if tops.len() == 1 && logical.iter().all(|i| i.parts.len() > 1) {
            let top = (*tops.iter().next().unwrap()).to_string();
            let top_low = top.to_ascii_lowercase();
            let is_preserved_outer = KNOWN_ROOTS.iter().any(|&k| k == top_low)
                || PACKAGE_ASSET_DIRS.iter().any(|&k| k == top_low)
                || top_low == "addon";
            if !is_preserved_outer {
                if wrapper_name.is_none()
                    && !LAUNCHER_WRAPPER_DIRS.iter().any(|&d| d == top_low)
                {
                    wrapper_name = Some(top);
                }
                for item in &mut logical {
                    item.parts.remove(0);
                }
                continue;
            }
        }

        let top_files_now: HashSet<String> = logical
            .iter()
            .filter(|i| i.parts.len() == 1)
            .map(|i| i.parts[0].to_ascii_lowercase())
            .collect();
        let top_dirs_now: HashSet<String> = logical
            .iter()
            .filter(|i| i.parts.len() > 1)
            .map(|i| i.parts[0].to_ascii_lowercase())
            .collect();

        let has_known_root = top_dirs_now
            .iter()
            .any(|d| KNOWN_ROOTS.iter().any(|&k| k == d));
        if !has_known_root
            && !top_files_now.contains("vise.mod.json")
            && !top_files_now.contains("vise-package.json")
            && !top_files_now.contains("preset.json")
        {
            let launcher_candidates: Vec<String> = top_dirs_now
                .iter()
                .filter(|d| {
                    LAUNCHER_WRAPPER_DIRS.iter().any(|&w| w == d.as_str())
                        && logical.iter().any(|item| {
                            item.parts.len() >= 2
                                && item.parts[0].eq_ignore_ascii_case(d)
                                && ((item.parts.len() > 2
                                    && KNOWN_ROOTS
                                        .iter()
                                        .any(|&k| k == item.parts[1].to_ascii_lowercase()))
                                    || (item.parts.len() == 2
                                        && (item.parts[1].eq_ignore_ascii_case("vise.mod.json")
                                            || item.parts[1]
                                                .eq_ignore_ascii_case("vise-package.json"))))
                        })
                })
                .cloned()
                .collect();

            if launcher_candidates.len() == 1 {
                let wrap_dir = &launcher_candidates[0];
                let outside_has_direct_mod = logical
                    .iter()
                    .filter(|item| !item.parts[0].eq_ignore_ascii_case(wrap_dir))
                    .any(|item| is_direct_mod_file(item.parts.last().unwrap()));
                if !outside_has_direct_mod {
                    let mut unwrapped = Vec::new();
                    for mut item in logical {
                        if item.parts[0].eq_ignore_ascii_case(wrap_dir) {
                            item.parts.remove(0);
                            unwrapped.push(item);
                        } else {
                            skipped_files.push(item.orig_posix);
                        }
                    }
                    logical = unwrapped;
                    continue;
                }
            }
        }

        if !dropped_txt {
            break;
        }
    }

    let top_files: HashSet<String> = logical
        .iter()
        .filter(|i| i.parts.len() == 1)
        .map(|i| i.parts[0].to_ascii_lowercase())
        .collect();
    let top_dirs: HashSet<String> = logical
        .iter()
        .filter(|i| i.parts.len() > 1)
        .map(|i| i.parts[0].to_ascii_lowercase())
        .collect();

    let archive_stem = Path::new(archive_name)
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("mod");
    let slug_source = preferred_slug
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .unwrap_or(archive_stem);
    let slug = sanitize_package_id(slug_source, Some('-'), "mod");

    let mut planned: Vec<PlannedModEntry> = Vec::new();
    let mut add_entry = |dest: String,
                         zip_index: Option<usize>,
                         content: Option<Vec<u8>>,
                         is_metadata_only: bool|
     -> ViseResult<()> {
        validate_routed_dest(&dest, false)?;
        planned.push(PlannedModEntry {
            dest,
            zip_index,
            content,
            is_metadata_only,
        });
        Ok(())
    };

    // Step 3: Layout detection and routing.
    if top_files.contains("vise.mod.json") || top_files.contains("vise-package.json") {
        // Layout 1: Unified VISE Package with manifest at logical root.
        let fallback_id = sanitize_package_id(
            wrapper_name.as_deref().unwrap_or(slug_source),
            Some('-'),
            "mod",
        );
        let mut pkg_id = fallback_id.clone();
        for item in &logical {
            if item.parts.len() == 1
                && (item.parts[0].eq_ignore_ascii_case("vise.mod.json")
                    || item.parts[0].eq_ignore_ascii_case("vise-package.json"))
            {
                if let Ok(mut f) = archive.by_index(item.zip_index) {
                    let mut buf = Vec::new();
                    if f.by_ref().take(2 * 1024 * 1024).read_to_end(&mut buf).is_ok() {
                        if let Ok(text) = std::str::from_utf8(&buf) {
                            let cleaned = text.trim_start_matches('\u{FEFF}');
                            if let Ok(Value::Object(meta)) = serde_json::from_str::<Value>(cleaned) {
                                if let Some(raw_id) = meta.get("id").and_then(Value::as_str) {
                                    if !raw_id.trim().is_empty() {
                                        pkg_id = sanitize_package_id(raw_id, None, &fallback_id);
                                    }
                                }
                            }
                        }
                    }
                }
                break;
            }
        }
        for item in &logical {
            let is_meta = item.parts.len() == 1
                && (item.parts[0].eq_ignore_ascii_case("vise.mod.json")
                    || item.parts[0].eq_ignore_ascii_case("vise-package.json"));
            add_entry(
                format!("packages/{}/{}", pkg_id, item.parts.join("/")),
                Some(item.zip_index),
                None,
                is_meta,
            )?;
        }
    } else if top_files.contains("preset.json") {
        // Layout 4: XML Preset Pack -> mods/patches/<slug>/**
        for item in &logical {
            let is_meta = item.parts.len() == 1 && item.parts[0].eq_ignore_ascii_case("preset.json");
            add_entry(
                format!("mods/patches/{}/{}", slug, item.parts.join("/")),
                Some(item.zip_index),
                None,
                is_meta,
            )?;
        }
    } else if top_dirs.iter().any(|d| KNOWN_ROOTS.iter().any(|&k| k == d)) {
        // Layout 2: Standard VISE structured archive with ViceHook mods/*.asi migration.
        let mods_asi_stems: HashSet<String> = logical
            .iter()
            .filter(|i| {
                i.parts.len() == 2
                    && i.parts[0].eq_ignore_ascii_case("mods")
                    && i.parts[1].to_ascii_lowercase().ends_with(".asi")
            })
            .map(|i| file_stem_lower(&i.parts[1]))
            .collect();
        let root_asi_present = logical
            .iter()
            .any(|i| i.parts.len() == 1 && i.parts[0].to_ascii_lowercase().ends_with(".asi"));

        for item in &logical {
            let first = item.parts[0].to_ascii_lowercase();
            if item.parts.len() >= 2 && (first == "plugins" || first == "scripts") {
                add_entry(
                    format!("{}/{}", first, item.parts[1..].join("/")),
                    Some(item.zip_index),
                    None,
                    false,
                )?;
            } else if item.parts.len() >= 2 && first == "mods" {
                if item.parts.len() == 2 && item.parts[1].to_ascii_lowercase().ends_with(".asi") {
                    add_entry(
                        format!("plugins/{}", item.parts[1]),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                } else if item.parts.len() == 2
                    && mods_asi_stems.contains(&file_stem_lower(&item.parts[1]))
                    && is_companion_config_ext(&item.parts[1])
                {
                    add_entry(
                        format!("plugins/{}", item.parts[1]),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                } else {
                    let sub_low = item.parts[1].to_ascii_lowercase();
                    let sub = if matches!(sub_low.as_str(), "stream" | "textures" | "patches") {
                        sub_low
                    } else {
                        item.parts[1].clone()
                    };
                    let dest = if item.parts.len() == 2 {
                        format!("mods/{}", sub)
                    } else {
                        format!("mods/{}/{}", sub, item.parts[2..].join("/"))
                    };
                    add_entry(dest, Some(item.zip_index), None, false)?;
                }
            } else if item.parts.len() >= 3 && first == "packages" {
                let is_meta = item.parts.len() == 3
                    && (item.parts[2].eq_ignore_ascii_case("vise.mod.json")
                        || item.parts[2].eq_ignore_ascii_case("vise-package.json"));
                add_entry(
                    format!("packages/{}", item.parts[1..].join("/")),
                    Some(item.zip_index),
                    None,
                    is_meta,
                )?;
            } else if item.parts.len() == 1 {
                if let Some(routed) = route_single_mod_name(&item.parts[0])? {
                    add_entry(routed, Some(item.zip_index), None, false)?;
                } else if root_asi_present && is_companion_config_ext(&item.parts[0]) {
                    add_entry(
                        format!("plugins/{}", item.parts[0]),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                } else {
                    skipped_files.push(item.orig_posix.clone());
                }
            } else if item.parts.len() >= 2
                && matches!(first.as_str(), "stream" | "textures" | "patches")
            {
                add_entry(
                    format!("mods/{}/{}", first, item.parts[1..].join("/")),
                    Some(item.zip_index),
                    None,
                    false,
                )?;
            } else if item.parts.len() >= 3 && first == "overrides" {
                add_entry(
                    format!("mods/{}", item.parts[1..].join("/")),
                    Some(item.zip_index),
                    None,
                    false,
                )?;
            } else {
                skipped_files.push(item.orig_posix.clone());
            }
        }
    } else {
        // Layout 5 (and auto-wrapped asset/script packages): Flat / loose-file archives.
        let asi_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| i.parts.last().unwrap().to_ascii_lowercase().ends_with(".asi"))
            .map(|(idx, _)| idx)
            .collect();
        let luau_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| i.parts.last().unwrap().to_ascii_lowercase().ends_with(".luau"))
            .map(|(idx, _)| idx)
            .collect();
        let stream_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| is_stream_file(i.parts.last().unwrap()))
            .map(|(idx, _)| idx)
            .collect();
        let tex_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| i.parts.last().unwrap().to_ascii_lowercase().ends_with(".dgtex"))
            .map(|(idx, _)| idx)
            .collect();
        let patch_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| {
                i.parts
                    .last()
                    .unwrap()
                    .to_ascii_lowercase()
                    .ends_with(".vpatch.json")
            })
            .map(|(idx, _)| idx)
            .collect();

        let has_asi = !asi_indices.is_empty();
        let has_luau = !luau_indices.is_empty();
        let asset_type_count = (!stream_indices.is_empty() as usize)
            + (!tex_indices.is_empty() as usize)
            + (!patch_indices.is_empty() as usize);
        let has_pkg_asset_dirs = top_dirs
            .iter()
            .any(|d| PACKAGE_ASSET_DIRS.iter().any(|&k| k == d));

        if (!has_asi && has_pkg_asset_dirs) || (!has_asi && !has_luau && asset_type_count >= 2) {
            // Auto-wrapped asset package -> packages/<slug>/ with generated vise.mod.json
            let title = humanize_title(slug_source, &slug);
            let mut manifest = Map::new();
            manifest.insert("schema".into(), Value::String(MOD_PACKAGE_SCHEMA.into()));
            manifest.insert("id".into(), Value::String(slug.clone()));
            manifest.insert("name".into(), Value::String(title));
            manifest.insert("version".into(), Value::String("1.0.0".into()));

            let root_luaus: Vec<&str> = luau_indices
                .iter()
                .filter_map(|&idx| {
                    let p = &logical[idx].parts;
                    if p.len() == 1 {
                        Some(p[0].as_str())
                    } else {
                        None
                    }
                })
                .collect();
            if !root_luaus.is_empty() {
                let preferred = root_luaus
                    .iter()
                    .copied()
                    .find(|n| {
                        n.eq_ignore_ascii_case("main.luau") || n.eq_ignore_ascii_case("init.luau")
                    })
                    .unwrap_or(root_luaus[0]);
                manifest.insert("entry".into(), Value::String(format!("scripts/{}", preferred)));
            }
            let manifest_bytes =
                format!("{}\n", serde_json::to_string_pretty(&Value::Object(manifest))?).into_bytes();
            let pkg_base = format!("packages/{}", slug);
            add_entry(
                format!("{}/vise.mod.json", pkg_base),
                None,
                Some(manifest_bytes),
                true,
            )?;

            if has_pkg_asset_dirs {
                for item in &logical {
                    let first = item.parts[0].to_ascii_lowercase();
                    if item.parts.len() > 1
                        && (PACKAGE_ASSET_DIRS.iter().any(|&k| k == first) || first == "assets")
                    {
                        add_entry(
                            format!("{}/{}/{}", pkg_base, first, item.parts[1..].join("/")),
                            Some(item.zip_index),
                            None,
                            false,
                        )?;
                    } else {
                        let leaf = item.parts.last().unwrap();
                        let low = leaf.to_ascii_lowercase();
                        if low.ends_with(".dgtex") {
                            add_entry(
                                format!("{}/textures/{}", pkg_base, leaf),
                                Some(item.zip_index),
                                None,
                                false,
                            )?;
                        } else if low.ends_with(".vpatch.json") {
                            add_entry(
                                format!("{}/patches/{}", pkg_base, item.parts.join("/")),
                                Some(item.zip_index),
                                None,
                                false,
                            )?;
                        } else if is_stream_file(leaf) {
                            add_entry(
                                format!("{}/stream/{}", pkg_base, stream_subpath(&item.parts)),
                                Some(item.zip_index),
                                None,
                                false,
                            )?;
                        } else if low.ends_with(".luau") {
                            add_entry(
                                format!("{}/scripts/{}", pkg_base, item.parts.join("/")),
                                Some(item.zip_index),
                                None,
                                false,
                            )?;
                        } else {
                            add_entry(
                                format!("{}/{}", pkg_base, item.parts.join("/")),
                                Some(item.zip_index),
                                None,
                                false,
                            )?;
                        }
                    }
                }
            } else {
                let mut handled: HashSet<usize> = HashSet::new();
                for &idx in &stream_indices {
                    let item = &logical[idx];
                    add_entry(
                        format!("{}/stream/{}", pkg_base, stream_subpath(&item.parts)),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                    handled.insert(idx);
                }
                for &idx in &tex_indices {
                    let item = &logical[idx];
                    add_entry(
                        format!("{}/textures/{}", pkg_base, item.parts.join("/")),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                    handled.insert(idx);
                }
                for &idx in &patch_indices {
                    let item = &logical[idx];
                    add_entry(
                        format!("{}/patches/{}", pkg_base, item.parts.join("/")),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                    handled.insert(idx);
                }
                for (idx, item) in logical.iter().enumerate() {
                    if !handled.contains(&idx) {
                        skipped_files.push(item.orig_posix.clone());
                    }
                }
            }
        } else if has_asi {
            // Flat .asi plugin archive (+ configs, subfolders, accompanying assets/scripts).
            let mut handled: HashSet<usize> = HashSet::new();
            route_grouped_loose_assets(
                &logical,
                &stream_indices,
                &tex_indices,
                &patch_indices,
                &slug,
                false,
                &mut handled,
                &mut add_entry,
            )?;
            for (idx, item) in logical.iter().enumerate() {
                if handled.contains(&idx) {
                    continue;
                }
                let leaf = item.parts.last().unwrap();
                let low = leaf.to_ascii_lowercase();
                if low.ends_with(".luau") {
                    add_entry(
                        format!("scripts/{}", item.parts.join("/")),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                } else if low.ends_with(".asi") {
                    add_entry(
                        format!("plugins/{}", leaf),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                } else {
                    add_entry(
                        format!("plugins/{}", item.parts.join("/")),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                }
            }
        } else if has_luau {
            // Flat .luau script archive (optionally with lib/ or companion configs/assets).
            let root_luaus: Vec<&str> = luau_indices
                .iter()
                .filter_map(|&idx| {
                    let p = &logical[idx].parts;
                    if p.len() == 1 {
                        Some(p[0].as_str())
                    } else {
                        None
                    }
                })
                .collect();
            let has_non_luau_companions = logical.iter().any(|item| {
                let leaf = item.parts.last().unwrap();
                let low = leaf.to_ascii_lowercase();
                !low.ends_with(".luau")
                    && !is_stream_file(leaf)
                    && !low.ends_with(".dgtex")
                    && !low.ends_with(".vpatch.json")
            });
            let single_entry = root_luaus
                .iter()
                .copied()
                .find(|n| {
                    n.eq_ignore_ascii_case("main.luau") || n.eq_ignore_ascii_case("init.luau")
                })
                .or_else(|| {
                    if root_luaus.len() == 1 {
                        Some(root_luaus[0])
                    } else {
                        None
                    }
                });

            if has_non_luau_companions && single_entry.is_some() {
                let entry_name = single_entry.unwrap();
                let title = humanize_title(slug_source, &slug);
                let manifest = json!({
                    "schema": MOD_PACKAGE_SCHEMA,
                    "id": slug,
                    "name": title,
                    "version": "1.0.0",
                    "entry": format!("scripts/{}", entry_name),
                });
                let manifest_bytes =
                    format!("{}\n", serde_json::to_string_pretty(&manifest)?).into_bytes();
                let pkg_base = format!("packages/{}", slug);
                add_entry(
                    format!("{}/vise.mod.json", pkg_base),
                    None,
                    Some(manifest_bytes),
                    true,
                )?;
                for item in &logical {
                    let leaf = item.parts.last().unwrap();
                    let low = leaf.to_ascii_lowercase();
                    if low.ends_with(".luau") {
                        add_entry(
                            format!("{}/scripts/{}", pkg_base, item.parts.join("/")),
                            Some(item.zip_index),
                            None,
                            false,
                        )?;
                    } else if is_stream_file(leaf) {
                        add_entry(
                            format!("{}/stream/{}", pkg_base, stream_subpath(&item.parts)),
                            Some(item.zip_index),
                            None,
                            false,
                        )?;
                    } else if low.ends_with(".dgtex") {
                        add_entry(
                            format!("{}/textures/{}", pkg_base, leaf),
                            Some(item.zip_index),
                            None,
                            false,
                        )?;
                    } else if low.ends_with(".vpatch.json") {
                        add_entry(
                            format!("{}/patches/{}", pkg_base, item.parts.join("/")),
                            Some(item.zip_index),
                            None,
                            false,
                        )?;
                    } else {
                        add_entry(
                            format!("{}/{}", pkg_base, item.parts.join("/")),
                            Some(item.zip_index),
                            None,
                            false,
                        )?;
                    }
                }
            } else {
                let mut handled: HashSet<usize> = HashSet::new();
                route_grouped_loose_assets(
                    &logical,
                    &stream_indices,
                    &tex_indices,
                    &patch_indices,
                    &slug,
                    false,
                    &mut handled,
                    &mut add_entry,
                )?;
                for (idx, item) in logical.iter().enumerate() {
                    if handled.contains(&idx) {
                        continue;
                    }
                    add_entry(
                        format!("scripts/{}", item.parts.join("/")),
                        Some(item.zip_index),
                        None,
                        false,
                    )?;
                }
            }
        } else {
            // Pure stream / texture / patch loose-file archive.
            let mut handled: HashSet<usize> = HashSet::new();
            route_grouped_loose_assets(
                &logical,
                &stream_indices,
                &tex_indices,
                &patch_indices,
                &slug,
                true,
                &mut handled,
                &mut add_entry,
            )?;
            for (idx, item) in logical.iter().enumerate() {
                if !handled.contains(&idx) {
                    skipped_files.push(item.orig_posix.clone());
                }
            }
        }
    }

    // Step 4: Verify at least one real mod payload remains and destinations are unique.
    let has_real_mod_file = planned.iter().any(|e| !e.is_metadata_only);
    if planned.is_empty() || !has_real_mod_file {
        if !skipped_protected.is_empty() {
            let listed = skipped_protected[..skipped_protected.len().min(5)].join(", ");
            return Err(ViseError::mod_err(format!(
                "Refusing to install archive containing only protected runtime file(s): {}",
                listed
            )));
        }
        if !skipped_files.is_empty() {
            let preview = skipped_files[..skipped_files.len().min(5)].join(", ");
            return Err(ViseError::mod_err(format!(
                "No installable mod files found in '{}' (skipped {} non-runtime file(s): {}).",
                archive_name,
                skipped_files.len(),
                preview
            )));
        }
        return Err(ViseError::mod_err(format!(
            "No supported mod files found in '{}' (expected .asi, .luau, .dgtex, .vpatch.json, preset.json, vise.mod.json, or plugins/scripts/mods/packages).",
            archive_name
        )));
    }

    let mut seen_dests: HashSet<String> = HashSet::new();
    for entry in &planned {
        let key = entry.dest.to_ascii_lowercase();
        if !seen_dests.insert(key) {
            return Err(ViseError::mod_err(format!(
                "Duplicate destination in archive '{}': {}",
                archive_name, entry.dest
            )));
        }
    }

    Ok(ModArchivePlan {
        entries: planned,
        skipped_files,
        skipped_protected,
    })
}

#[allow(clippy::too_many_arguments)]
fn route_grouped_loose_assets<F>(
    logical: &[KeptEntry],
    stream_indices: &[usize],
    tex_indices: &[usize],
    patch_indices: &[usize],
    slug: &str,
    flatten_single_stream: bool,
    handled: &mut HashSet<usize>,
    add_entry: &mut F,
) -> ViseResult<()>
where
    F: FnMut(String, Option<usize>, Option<Vec<u8>>, bool) -> ViseResult<()>,
{
    if stream_indices.len() >= 2 {
        for &idx in stream_indices {
            let item = &logical[idx];
            add_entry(
                format!("mods/stream/{}/{}", slug, stream_subpath(&item.parts)),
                Some(item.zip_index),
                None,
                false,
            )?;
            handled.insert(idx);
        }
    } else if stream_indices.len() == 1 {
        let idx = stream_indices[0];
        let item = &logical[idx];
        let dest = if flatten_single_stream {
            if item.parts.len() == 1 {
                format!("mods/stream/{}", item.parts[0])
            } else if item.parts.len() >= 2
                && item.parts[item.parts.len() - 2].eq_ignore_ascii_case("addon")
            {
                format!("mods/stream/addon/{}", item.parts.last().unwrap())
            } else {
                format!("mods/stream/{}", item.parts.last().unwrap())
            }
        } else {
            format!("mods/stream/{}", stream_subpath(&item.parts))
        };
        add_entry(dest, Some(item.zip_index), None, false)?;
        handled.insert(idx);
    }

    if tex_indices.len() >= 2 {
        for &idx in tex_indices {
            let item = &logical[idx];
            let sub = strip_leading_dir(&item.parts, "textures").join("/");
            add_entry(
                format!("mods/textures/{}/{}", slug, sub),
                Some(item.zip_index),
                None,
                false,
            )?;
            handled.insert(idx);
        }
    } else if tex_indices.len() == 1 {
        let idx = tex_indices[0];
        let item = &logical[idx];
        add_entry(
            format!("mods/textures/{}", item.parts.last().unwrap()),
            Some(item.zip_index),
            None,
            false,
        )?;
        handled.insert(idx);
    }

    if patch_indices.len() >= 2 {
        for &idx in patch_indices {
            let item = &logical[idx];
            let sub = strip_leading_dir(&item.parts, "patches").join("/");
            add_entry(
                format!("mods/patches/{}/{}", slug, sub),
                Some(item.zip_index),
                None,
                false,
            )?;
            handled.insert(idx);
        }
    } else if patch_indices.len() == 1 {
        let idx = patch_indices[0];
        let item = &logical[idx];
        add_entry(
            format!("mods/patches/{}", item.parts.last().unwrap()),
            Some(item.zip_index),
            None,
            false,
        )?;
        handled.insert(idx);
    }

    Ok(())
}

/// Install a single mod file or `.zip`/`.vmod` archive into `runner_dir`.
///
/// Returns `(installed_relative_paths, skipped_entries)`.
pub fn install_mod_file(
    runner_dir: &Path,
    source_path: &Path,
    overwrite: bool,
    preferred_slug: Option<&str>,
) -> ViseResult<(Vec<String>, Vec<String>)> {
    if !runner_dir.is_dir() {
        return Err(ViseError::mod_err(format!(
            "Runner directory does not exist: {}",
            runner_dir.display()
        )));
    }
    if is_reparse_point(source_path) || !source_path.is_file() {
        return Err(ViseError::mod_err(format!(
            "Mod file does not exist: {}",
            source_path.display()
        )));
    }
    let src_name = source_path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or_else(|| ViseError::mod_err("Invalid mod filename."))?;
    let low_name = src_name.to_ascii_lowercase();

    if low_name.ends_with(".zip") || low_name.ends_with(".vmod") {
        let file = File::open(source_path).map_err(|e| {
            ViseError::mod_err(format!("Invalid mod archive '{}': {}", src_name, e))
        })?;
        let mut archive = ZipArchive::new(file).map_err(|e| {
            ViseError::mod_err(format!("Invalid mod archive '{}': {}", src_name, e))
        })?;
        let plan = plan_mod_archive(
            &mut archive,
            src_name,
            preferred_slug,
            MAX_MOD_ARCHIVE_ENTRIES,
            MAX_MOD_ARCHIVE_BYTES,
        )?;

        for entry in &plan.entries {
            let rel_parts: Vec<&str> = entry.dest.split('/').collect();
            check_no_reparse_chain(runner_dir, &rel_parts, "mod")?;
            let dest = join_parts(runner_dir, &rel_parts);
            if path_exists_or_reparse(&dest) && !overwrite {
                return Err(ViseError::mod_err(format!(
                    "Destination already exists: {} (enable overwrite to replace).",
                    entry.dest
                )));
            }
        }

        let mut written = Vec::with_capacity(plan.entries.len());
        let mut total_bytes_written: u64 = 0;
        let mut buf = [0u8; 64 * 1024];

        for entry in &plan.entries {
            let rel_parts: Vec<&str> = entry.dest.split('/').collect();
            let dest = join_parts(runner_dir, &rel_parts);
            if let Some(parent) = dest.parent() {
                fs::create_dir_all(parent)?;
            }
            if let Some(idx) = entry.zip_index {
                let mut stream_in = archive.by_index(idx).map_err(|e| {
                    ViseError::mod_err(format!("Failed to read archive entry '{}': {}", entry.dest, e))
                })?;
                let mut stream_out = File::create(&dest)?;
                loop {
                    let n = stream_in.read(&mut buf)?;
                    if n == 0 {
                        break;
                    }
                    total_bytes_written = total_bytes_written
                        .checked_add(n as u64)
                        .ok_or_else(|| ViseError::mod_err("Archive exceeds installation limits."))?;
                    if total_bytes_written > MAX_MOD_ARCHIVE_BYTES {
                        drop(stream_out);
                        let _ = fs::remove_file(&dest);
                        return Err(ViseError::mod_err("Archive exceeds installation limits."));
                    }
                    stream_out.write_all(&buf[..n])?;
                }
            } else {
                let bytes = entry.content.as_deref().unwrap_or(&[]);
                total_bytes_written = total_bytes_written
                    .checked_add(bytes.len() as u64)
                    .ok_or_else(|| ViseError::mod_err("Archive exceeds installation limits."))?;
                if total_bytes_written > MAX_MOD_ARCHIVE_BYTES {
                    return Err(ViseError::mod_err("Archive exceeds installation limits."));
                }
                fs::write(&dest, bytes)?;
            }
            written.push(entry.dest.clone());
        }

        return Ok((written, plan.skipped_files));
    }

    let Some(rel_dest) = route_single_mod_name(src_name)? else {
        return Err(ViseError::mod_err(format!(
            "Unsupported mod file '{}' (supported: .asi, .luau, .dgtex, .vpatch.json, streaming assets, or .zip/.vmod).",
            src_name
        )));
    };
    validate_routed_dest(&rel_dest, false)?;
    let rel_parts: Vec<&str> = rel_dest.split('/').collect();
    check_no_reparse_chain(runner_dir, &rel_parts, "mod")?;
    let dest = join_parts(runner_dir, &rel_parts);
    if path_exists_or_reparse(&dest) && !overwrite {
        return Err(ViseError::mod_err(format!(
            "Destination already exists: {}",
            rel_dest
        )));
    }
    if let Some(parent) = dest.parent() {
        fs::create_dir_all(parent)?;
    }
    fs::copy(source_path, &dest)?;
    Ok((vec![rel_dest], Vec::new()))
}

// ---------------------------------------------------------------------------
// Comprehensive Unit Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashSet;
    use tempfile::TempDir;
    use zip::write::SimpleFileOptions;
    use zip::ZipWriter;

    fn make_runner(enabled_proxy: bool) -> TempDir {
        let dir = TempDir::new().unwrap();
        let root = dir.path();
        fs::create_dir_all(root.join("plugins")).unwrap();
        fs::create_dir_all(root.join("scripts")).unwrap();
        fs::write(root.join("plugins").join("vise-menu.asi"), b"asi:vise-menu.asi").unwrap();
        fs::write(root.join("plugins").join("vise-luau.asi"), b"asi:vise-luau.asi").unwrap();
        fs::write(root.join("plugins").join("hello.asi"), b"asi:hello.asi").unwrap();
        fs::write(root.join("scripts").join("example.luau"), b"print('hi')\n").unwrap();
        if enabled_proxy {
            fs::write(root.join(PROXY_NAME), b"MZ-PROXY").unwrap();
        } else {
            fs::write(root.join(PROXY_DISABLED_NAME), b"MZ-PROXY").unwrap();
        }
        dir
    }

    fn write_zip(path: &Path, entries: &[(&str, &[u8])]) {
        let file = File::create(path).unwrap();
        let mut zw = ZipWriter::new(file);
        let opts = SimpleFileOptions::default();
        for (name, data) in entries {
            zw.start_file(*name, opts).unwrap();
            zw.write_all(data).unwrap();
        }
        zw.finish().unwrap();
    }

    #[test]
    fn list_plugins_enabled_and_disabled() {
        let dir = make_runner(true);
        let runner = dir.path();
        fs::create_dir_all(runner.join("plugins").join(".disabled")).unwrap();
        fs::write(runner.join("plugins").join(".disabled").join("old.asi"), b"asi:old").unwrap();
        fs::write(runner.join("plugins").join(".disabled").join("readme.txt"), b"x").unwrap();
        fs::write(runner.join("plugins").join("notes.json"), b"{}").unwrap();
        fs::create_dir_all(runner.join("plugins").join("sub")).unwrap();
        fs::write(runner.join("plugins").join("sub").join("nested.asi"), b"nested").unwrap();

        let items = list_plugins(runner);
        let pairs: Vec<(&str, bool)> = items.iter().map(|i| (i.name.as_str(), i.enabled)).collect();
        assert_eq!(
            pairs,
            vec![
                ("hello.asi", true),
                ("vise-luau.asi", true),
                ("vise-menu.asi", true),
                ("old.asi", false),
            ]
        );
        assert_eq!(items[0].path, runner.join("plugins").join("hello.asi"));
        assert_eq!(items[0].size, b"asi:hello.asi".len() as u64);
        assert_eq!(
            items.last().unwrap().path,
            runner.join("plugins").join(".disabled").join("old.asi")
        );
    }

    #[test]
    fn list_scripts_ignores_lib_and_other_folders() {
        let dir = make_runner(true);
        let runner = dir.path();
        fs::create_dir_all(runner.join("scripts").join("lib")).unwrap();
        fs::write(runner.join("scripts").join("lib").join("helper.luau"), b"return 1\n").unwrap();
        fs::create_dir_all(runner.join("scripts").join("examples")).unwrap();
        fs::write(runner.join("scripts").join("examples").join("demo.luau"), b"print(1)\n").unwrap();
        fs::create_dir_all(runner.join("scripts").join(".disabled")).unwrap();
        fs::write(runner.join("scripts").join(".disabled").join("off.luau"), b"print(0)\n").unwrap();
        fs::write(runner.join("scripts").join("readme.txt"), b"x").unwrap();

        let items = list_scripts(runner);
        let summary: Vec<(&str, bool, &str)> = items
            .iter()
            .map(|i| (i.name.as_str(), i.enabled, i.relative.as_str()))
            .collect();
        assert_eq!(
            summary,
            vec![
                ("example.luau", true, "example.luau"),
                ("off.luau", false, "off.luau"),
            ]
        );
        assert!(!items[0].is_module);
        assert_eq!(items[0].path, runner.join("scripts").join("example.luau"));
        assert_eq!(
            items[1].path,
            runner.join("scripts").join(".disabled").join("off.luau")
        );
    }

    #[test]
    fn list_missing_dirs_returns_empty() {
        let dir = TempDir::new().unwrap();
        assert!(list_plugins(&dir.path().join("nope")).is_empty());
        assert!(list_scripts(&dir.path().join("nope")).is_empty());
        assert!(list_assets(&dir.path().join("nope")).is_empty());
    }

    #[test]
    fn toggle_plugin_roundtrip_completion_and_refusals() {
        let dir = make_runner(true);
        let runner = dir.path();
        let original = fs::read(runner.join("plugins").join("hello.asi")).unwrap();

        let disabled = toggle_plugin(runner, "hello", false).unwrap();
        assert!(!disabled.enabled);
        assert_eq!(disabled.name, "hello.asi");
        assert_eq!(
            disabled.path,
            runner.join("plugins").join(".disabled").join("hello.asi")
        );
        assert!(!runner.join("plugins").join("hello.asi").exists());
        assert_eq!(
            fs::read(runner.join("plugins").join(".disabled").join("hello.asi")).unwrap(),
            original
        );

        let enabled = toggle_plugin(runner, "hello.asi", true).unwrap();
        assert!(enabled.enabled);
        assert_eq!(enabled.path, runner.join("plugins").join("hello.asi"));
        assert!(!runner.join("plugins").join(".disabled").join("hello.asi").exists());

        for bad in [
            "",
            "   ",
            "../evil.asi",
            "..\\evil.asi",
            "sub/evil.asi",
            "sub\\evil.asi",
            "C:evil.asi",
            "evil.txt",
            ".hidden.asi",
            "CON.asi",
            "nul.asi",
            "COM1.asi",
            "LPT9.asi",
            "a..b.asi",
            "evil.asi.",
            "bad\0.asi",
            "bad\n.asi",
        ] {
            assert!(toggle_plugin(runner, bad, false).is_err(), "expected err for {:?}", bad);
        }

        // Refuses missing source and clobbering
        assert!(toggle_plugin(runner, "missing.asi", false).is_err());
        assert!(toggle_plugin(runner, "hello.asi", true).is_err());
        fs::write(
            runner.join("plugins").join(".disabled").join("hello.asi"),
            b"disabled copy",
        )
        .unwrap();
        assert!(toggle_plugin(runner, "hello.asi", false).is_err());
        assert!(toggle_plugin(runner, "hello.asi", true).is_err());
    }

    #[test]
    fn toggle_script_roundtrip_and_refusals() {
        let dir = make_runner(true);
        let runner = dir.path();
        fs::create_dir_all(runner.join("scripts").join("lib")).unwrap();
        fs::write(runner.join("scripts").join("lib").join("helper.luau"), b"return 1\n").unwrap();

        let off = toggle_script(runner, "example.luau", false).unwrap();
        assert!(!off.enabled);
        assert_eq!(off.relative, "example.luau");
        assert!(runner.join("scripts").join(".disabled").join("example.luau").is_file());

        let on = toggle_script(runner, "example", true).unwrap();
        assert!(on.enabled);
        assert!(runner.join("scripts").join("example.luau").is_file());

        // scripts/lib is not toggleable directly
        assert!(toggle_script(runner, "helper.luau", false).is_err());
        assert!(toggle_script(runner, "../example.luau", false).is_err());
    }

    #[test]
    fn proxy_toggle_roundtrip_and_refusals() {
        let dir = make_runner(true);
        let runner = dir.path();
        assert!(is_proxy_enabled(runner));
        assert!(!set_proxy_enabled(runner, false).unwrap());
        assert!(!is_proxy_enabled(runner));
        // Idempotent disable
        assert!(!set_proxy_enabled(runner, false).unwrap());
        assert!(set_proxy_enabled(runner, true).unwrap());
        assert!(is_proxy_enabled(runner));
        // Idempotent enable
        assert!(set_proxy_enabled(runner, true).unwrap());

        // Refuses clobbering when both exist
        fs::write(runner.join(PROXY_DISABLED_NAME), b"off").unwrap();
        assert!(!is_proxy_enabled(runner));
        assert!(set_proxy_enabled(runner, true).is_err());
        assert!(set_proxy_enabled(runner, false).is_err());

        // Missing files / missing dir
        let empty = TempDir::new().unwrap();
        assert!(set_proxy_enabled(empty.path(), true).is_err());
        assert!(set_proxy_enabled(empty.path(), false).is_err());
        assert!(set_proxy_enabled(&empty.path().join("nope"), false).is_err());
    }

    #[test]
    fn list_toggle_and_summarize_assets() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path();
        fs::create_dir_all(runner.join("mods/stream/vehicles")).unwrap();
        fs::write(runner.join("mods/stream/vehicles/cheetah.zdr"), b"RSC8CAR").unwrap();
        fs::write(runner.join("mods/stream/custom_anim.zcd"), b"RSC8ANIM").unwrap();
        fs::write(runner.join("mods/stream/README.txt"), b"ignore").unwrap();
        fs::create_dir_all(runner.join("mods/textures")).unwrap();
        fs::write(runner.join("mods/textures/vice_roads.dgtex"), b"DGTEX").unwrap();
        fs::create_dir_all(runner.join("mods/common/data")).unwrap();
        fs::write(runner.join("mods/common/data/handling.meta"), b"<xml/>").unwrap();
        fs::create_dir_all(runner.join("packages/jason_rig")).unwrap();
        fs::write(
            runner.join("packages/jason_rig/vise.mod.json"),
            r#"{"schema":"vise.mod.v1","id":"jason_rig","name":"Jason Custom Rig","version":"1.2.0","entry":"scripts/main.luau"}"#,
        )
        .unwrap();
        fs::create_dir_all(runner.join("plugins")).unwrap();
        fs::write(runner.join("plugins/vise-menu.asi"), b"CORE").unwrap();
        fs::write(runner.join("plugins/custom_trainer.asi"), b"USER").unwrap();
        fs::create_dir_all(runner.join("scripts")).unwrap();
        fs::write(runner.join("scripts/freecam.luau"), b"print('ok')\n").unwrap();

        let assets = list_assets(runner);
        assert!(assets.iter().any(|a| a.category == "model" && a.relative == "vehicles/cheetah.zdr"));
        assert!(assets.iter().any(|a| a.category == "anim" && a.relative == "custom_anim.zcd"));
        assert!(assets.iter().any(|a| a.category == "texture" && a.relative == "vice_roads.dgtex"));
        let pkg = assets.iter().find(|a| a.category == "package" && a.relative == "jason_rig").unwrap();
        assert_eq!(pkg.name, "Jason Custom Rig");
        assert_eq!(pkg.detail, "v1.2.0");
        assert!(assets.iter().any(|a| a.category == "override" && a.relative == "common/data/handling.meta"));
        assert!(!assets.iter().any(|a| a.name.contains("README.txt")));

        let summary = summarize_existing_mods(runner);
        assert_eq!(summary.models, 1);
        assert_eq!(summary.anims, 1);
        assert_eq!(summary.textures, 1);
        assert_eq!(summary.packages, 1);
        assert_eq!(summary.overrides, 1);
        assert_eq!(summary.user_plugins, 1);
        assert_eq!(summary.scripts, 1);
        assert_eq!(summary.total, 7);

        let off = toggle_asset(runner, "model", "vehicles/cheetah.zdr", false).unwrap();
        assert!(!off.enabled);
        assert!(runner.join("mods/stream/.disabled/vehicles/cheetah.zdr").is_file());
        assert!(!runner.join("mods/stream/vehicles").exists()); // empty parent pruned

        let on = toggle_asset(runner, "model", "vehicles/cheetah.zdr", true).unwrap();
        assert!(on.enabled);
        assert!(runner.join("mods/stream/vehicles/cheetah.zdr").is_file());

        assert!(!toggle_asset(runner, "texture", "vice_roads.dgtex", false).unwrap().enabled);
        assert!(toggle_asset(runner, "texture", "vice_roads.dgtex", true).unwrap().enabled);

        assert!(!toggle_asset(runner, "package", "jason_rig", false).unwrap().enabled);
        assert!(runner.join("packages/.disabled/jason_rig/vise.mod.json").is_file());
        assert!(toggle_asset(runner, "package", "jason_rig", true).unwrap().enabled);

        assert!(toggle_asset(runner, "model", "../evil.zdr", false).is_err());
        assert!(toggle_asset(runner, "override", "stream/cheetah.zdr", false).is_err());
    }

    #[test]
    fn inspect_package_contents_and_toggle_subitems() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path();
        let pkg = runner.join("packages/com.vice.rig_pack");
        fs::create_dir_all(pkg.join("scripts/lib")).unwrap();
        fs::create_dir_all(pkg.join("plugins")).unwrap();
        fs::create_dir_all(pkg.join("stream/addon")).unwrap();
        fs::create_dir_all(pkg.join("stream/.disabled")).unwrap();
        fs::create_dir_all(pkg.join("textures")).unwrap();
        fs::create_dir_all(pkg.join("patches")).unwrap();
        fs::create_dir_all(pkg.join("overrides/common/data")).unwrap();
        fs::create_dir_all(pkg.join("assets")).unwrap();

        fs::write(
            pkg.join("vise.mod.json"),
            serde_json::to_string(&json!({
                "schema": "vise.mod.v1",
                "id": "com.vice.rig_pack",
                "name": "Vice Rig Pack",
                "version": "2.1.0",
                "author": "Leti",
                "description": "Custom rig pack",
                "entry": "scripts/main.luau",
                "plugins": ["plugins/rig_native.asi"],
                "load_order": 5
            }))
            .unwrap(),
        )
        .unwrap();
        fs::write(pkg.join("scripts/main.luau"), b"return true\n").unwrap();
        fs::write(pkg.join("scripts/lib/helpers.luau"), b"return {}\n").unwrap();
        fs::write(pkg.join("plugins/rig_native.asi"), b"MZ-DECLARED").unwrap();
        fs::write(pkg.join("plugins/sneaky.asi"), b"MZ-UNDECLARED").unwrap();
        fs::write(pkg.join("stream/addon/head.zdr"), b"RSC8HEAD").unwrap();
        fs::write(pkg.join("stream/.disabled/emote.zcd"), b"RSC8ANIM").unwrap();
        fs::write(pkg.join("textures/diff.dgtex"), b"DGTX1").unwrap();
        fs::write(pkg.join("patches/tune.vpatch.json"), b"{}").unwrap();
        fs::write(pkg.join("overrides/common/data/peds.meta"), b"<xml/>").unwrap();
        fs::write(pkg.join("assets/preview.png"), b"PNG").unwrap();

        let info = inspect_package_contents(&pkg, true);
        assert_eq!(info["has_manifest"], true);
        assert_eq!(info["id"], "com.vice.rig_pack");
        assert_eq!(info["name"], "Vice Rig Pack");
        assert_eq!(info["version"], "2.1.0");
        assert_eq!(info["author"], "Leti");
        assert_eq!(info["description"], "Custom rig pack");
        assert_eq!(info["entry"], "scripts/main.luau");
        assert_eq!(info["load_order"], 5);
        assert_eq!(info["counts"]["scripts"], 2);
        assert_eq!(info["counts"]["plugins"], 2);
        assert_eq!(info["counts"]["models"], 1);
        assert_eq!(info["counts"]["textures"], 1);
        assert_eq!(info["counts"]["anims"], 1);
        assert_eq!(info["counts"]["stream"], 0);
        assert_eq!(info["counts"]["patches"], 1);
        assert_eq!(info["counts"]["overrides"], 1);
        assert_eq!(info["counts"]["assets"], 1);
        assert_eq!(info["counts"]["total"], 10);

        let children = info["children"].as_array().unwrap();
        let sneaky = children
            .iter()
            .find(|c| c["relative"] == "plugins/sneaky.asi")
            .unwrap();
        assert_eq!(sneaky["undeclared"], true);
        assert!(!sneaky["warning"].as_str().unwrap().is_empty());
        assert!(!sneaky["size_label"].as_str().unwrap().is_empty());

        let t_stream =
            toggle_package_subitem(runner, "com.vice.rig_pack", "stream", "addon/head.zdr", false)
                .unwrap();
        assert_eq!(t_stream["enabled"], false);
        assert!(pkg.join("stream/.disabled/addon/head.zdr").is_file());
        assert!(!pkg.join("stream/addon").exists());

        assert_eq!(
            toggle_package_subitem(runner, "com.vice.rig_pack", "textures", "diff.dgtex", false)
                .unwrap()["enabled"],
            false
        );
        assert_eq!(
            toggle_package_subitem(
                runner,
                "com.vice.rig_pack",
                "patches",
                "tune.vpatch.json",
                false
            )
            .unwrap()["enabled"],
            false
        );
        assert_eq!(
            toggle_package_subitem(
                runner,
                "com.vice.rig_pack",
                "overrides",
                "common/data/peds.meta",
                false
            )
            .unwrap()["enabled"],
            false
        );

        // Disable whole package, then re-enable a sub-item inside packages/.disabled/<id>/
        toggle_asset(runner, "package", "com.vice.rig_pack", false).unwrap();
        let disabled_pkg = runner.join("packages/.disabled/com.vice.rig_pack");
        assert!(disabled_pkg.is_dir());
        let t_re =
            toggle_package_subitem(runner, "com.vice.rig_pack", "stream", "addon/head.zdr", true)
                .unwrap();
        assert_eq!(t_re["pkg_enabled"], false);
        assert_eq!(t_re["enabled"], true);
        assert!(disabled_pkg.join("stream/addon/head.zdr").is_file());

        // Refusals
        for (pid, subcat, subrel) in [
            ("com.vice.rig_pack", "scripts", "main.luau"),
            ("com.vice.rig_pack", "plugins", "rig_native.asi"),
            ("com.vice.rig_pack", "assets", "preview.png"),
            ("com.vice.rig_pack", "stream", "../escape.zdr"),
            ("../evil", "stream", "addon/head.zdr"),
            ("com.vice.rig_pack", "textures", "not_tex.png"),
            ("com.vice.rig_pack", "patches", "not_patch.json"),
            ("com.vice.rig_pack", "overrides", "flat.meta"),
        ] {
            assert!(toggle_package_subitem(runner, pid, subcat, subrel, false).is_err());
        }
    }

    #[test]
    fn toggle_asset_group_mixed_invalid_and_rollback() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path();
        fs::create_dir_all(runner.join("mods/stream/cars")).unwrap();
        fs::create_dir_all(runner.join("mods/stream/.disabled/cars")).unwrap();
        fs::write(runner.join("mods/stream/cars/adder.zdr"), b"A").unwrap();
        fs::write(runner.join("mods/stream/cars/cheetah.zdr"), b"C").unwrap();
        fs::write(runner.join("mods/stream/.disabled/cars/banshee.zdr"), b"B").unwrap();

        let group_items = vec![
            ("model".to_string(), "cars/adder.zdr".to_string()),
            ("model".to_string(), "cars/cheetah.zdr".to_string()),
            ("model".to_string(), "cars/banshee.zdr".to_string()),
        ];

        assert_eq!(toggle_asset_group(runner, &group_items, true).unwrap(), 3);
        assert!(runner.join("mods/stream/cars/banshee.zdr").is_file());
        assert!(!runner.join("mods/stream/.disabled/cars").exists());

        assert_eq!(toggle_asset_group(runner, &group_items, false).unwrap(), 3);
        assert!(!runner.join("mods/stream/cars").exists());
        assert!(runner.join("mods/stream/.disabled/cars/adder.zdr").is_file());

        // Invalid item fails upfront with zero changes
        assert!(toggle_asset_group(
            runner,
            &[
                ("model".into(), "cars/adder.zdr".into()),
                ("model".into(), "cars/missing.zdr".into()),
            ],
            true
        )
        .is_err());
        assert!(!runner.join("mods/stream/cars/adder.zdr").exists());
        assert!(toggle_asset_group(runner, &[], true).is_err());

        // Mid-batch move failure rolls back previously moved files atomically
        let mut calls = 0usize;
        let err = toggle_asset_group_with_mover(runner, &group_items, true, |s, d| {
            calls += 1;
            if calls == 2 {
                return Err(io::Error::new(io::ErrorKind::Other, "disk locked"));
            }
            move_path(s, d)
        });
        assert!(err.is_err());
        assert!(err.unwrap_err().message.contains("disk locked"));
        assert!(!runner.join("mods/stream/cars/adder.zdr").exists());
        assert_eq!(
            fs::read(runner.join("mods/stream/.disabled/cars/adder.zdr")).unwrap(),
            b"A"
        );
    }

    #[test]
    fn grouped_loose_asset_count_collapses_stream_addon_folders() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path();
        let addon = runner.join("mods/stream/addon");
        fs::create_dir_all(addon.join("car_pack")).unwrap();
        for i in 0..60 {
            fs::write(addon.join(format!("prop_{:03}.zdr", i)), b"RSC8").unwrap();
        }
        fs::write(addon.join("meta.zmap"), b"ZMAP").unwrap();
        for i in 0..5 {
            fs::write(addon.join("car_pack").join(format!("car_{}.zdr", i)), b"RSC8").unwrap();
        }
        fs::create_dir_all(runner.join("packages/parq")).unwrap();
        fs::write(
            runner.join("packages/parq/vise.mod.json"),
            r#"{"schema":"vise.mod.v1","id":"parq","name":"Parq","version":"0.4.4"}"#,
        )
        .unwrap();
        fs::create_dir_all(runner.join("plugins")).unwrap();
        fs::write(runner.join("plugins/Custom.asi"), b"MZ").unwrap();
        fs::create_dir_all(runner.join("scripts")).unwrap();
        fs::write(runner.join("scripts/hud.luau"), b"return true\n").unwrap();

        let assets = list_assets(runner);
        assert_eq!(count_grouped_loose_assets(&assets), 2);

        let summary = summarize_existing_mods(runner);
        assert_eq!(summary.models, 65);
        assert_eq!(summary.stream, 1);
        assert_eq!(summary.packages, 1);
        assert_eq!(summary.grouped_loose_assets, 2);
        assert_eq!(summary.grouped_total, 5);
    }

    #[test]
    fn install_mod_file_single_files_and_all_archive_layouts() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path().join("runner");
        let staging = dir.path().join("staging");
        fs::create_dir_all(&runner).unwrap();
        fs::create_dir_all(&staging).unwrap();

        // Single files
        let asi = staging.join("cool.asi");
        fs::write(&asi, b"MZ").unwrap();
        let luau = staging.join("radar.luau");
        fs::write(&luau, b"print(1)\n").unwrap();
        let dgtex = staging.join("road.dgtex");
        fs::write(&dgtex, b"DGTX").unwrap();
        let vpatch = staging.join("handling.vpatch.json");
        fs::write(&vpatch, b"{}").unwrap();
        let zdr = staging.join("adder.zdr");
        fs::write(&zdr, b"RSC8").unwrap();

        assert_eq!(install_mod_file(&runner, &asi, false, None).unwrap().0, vec!["plugins/cool.asi"]);
        assert_eq!(install_mod_file(&runner, &luau, false, None).unwrap().0, vec!["scripts/radar.luau"]);
        assert_eq!(install_mod_file(&runner, &dgtex, false, None).unwrap().0, vec!["mods/textures/road.dgtex"]);
        assert_eq!(install_mod_file(&runner, &vpatch, false, None).unwrap().0, vec!["mods/patches/handling.vpatch.json"]);
        assert_eq!(install_mod_file(&runner, &zdr, false, None).unwrap().0, vec!["mods/stream/adder.zdr"]);

        // Overwrite check
        assert!(install_mod_file(&runner, &asi, false, None).is_err());
        assert_eq!(install_mod_file(&runner, &asi, true, None).unwrap().0, vec!["plugins/cool.asi"]);

        // 1. Explicit vise.mod.json package (.vmod extension too!)
        let pkg_vmod = staging.join("roblox_jason-v1.0.0.vmod");
        write_zip(
            &pkg_vmod,
            &[
                (
                    "roblox_jason/vise.mod.json",
                    br#"{"schema":"vise.mod.v1","id":"com.vice.roblox_jason","name":"Roblox Jason","entry":"scripts/main.luau"}"#,
                ),
                ("roblox_jason/scripts/main.luau", b"return true\n"),
                ("roblox_jason/stream/addon/head.zdr", b"RSC8HEAD"),
                ("roblox_jason/textures/diff.dgtex", b"DGTXDIFF"),
            ],
        );
        let (inst_pkg, _) = install_mod_file(&runner, &pkg_vmod, false, None).unwrap();
        let inst_set: HashSet<String> = inst_pkg.into_iter().collect();
        assert!(inst_set.contains("packages/com.vice.roblox_jason/vise.mod.json"));
        assert!(inst_set.contains("packages/com.vice.roblox_jason/stream/addon/head.zdr"));
        assert!(!runner.join("mods/stream/com.vice.roblox_jason").exists());

        // 2. Preset pack zip -> mods/patches/<slug>/
        let preset_zip = staging.join("fast-cars.zip");
        write_zip(
            &preset_zip,
            &[
                ("fast-cars/preset.json", br#"{"schema":"vise.xml_preset.v1"}"#),
                ("fast-cars/speed.vpatch.json", b"{}"),
            ],
        );
        let (inst_preset, _) = install_mod_file(&runner, &preset_zip, false, None).unwrap();
        assert!(inst_preset.contains(&"mods/patches/fast-cars/preset.json".to_string()));
        assert!(runner.join("mods/patches/fast-cars/speed.vpatch.json").is_file());

        // 3. Flat .asi + companion config + locales/ + skipped junk/dev/docs
        let asi_zip = staging.join("exhaust.zip");
        write_zip(
            &asi_zip,
            &[
                ("BetterExhaust.asi", b"MZ-EXH"),
                ("BetterExhaust.ini", b"[cfg]\nval=1\n"),
                ("locales/en.json", b"{}"),
                ("README.md", b"# Readme"),
                ("helper.py", b"print(1)"),
                ("BetterExhaust.pdb", b"PDB"),
                ("__MACOSX/._BetterExhaust.asi", b"MAC"),
            ],
        );
        let (inst_asi, skipped_asi) = install_mod_file(&runner, &asi_zip, false, None).unwrap();
        let inst_asi_set: HashSet<String> = inst_asi.into_iter().collect();
        assert_eq!(
            inst_asi_set,
            HashSet::from([
                "plugins/BetterExhaust.asi".to_string(),
                "plugins/BetterExhaust.ini".to_string(),
                "plugins/locales/en.json".to_string(),
            ])
        );
        assert_eq!(skipped_asi.len(), 4);

        // 4. ViceHook mods/*.asi + mods/*.ini + skipped ViceHook.dll + mods/<ModData>/
        let vh_zip = staging.join("cool_vicehook.zip");
        write_zip(
            &vh_zip,
            &[
                ("mods/CoolMod.asi", b"MZ-VH"),
                ("mods/CoolMod.ini", b"[cool]\n"),
                ("mods/ViceHook.dll", b"MZ-LOADER"),
                ("mods/CoolModData/weapons.txt", b"gun=1\n"),
            ],
        );
        let (inst_vh, skipped_vh) = install_mod_file(&runner, &vh_zip, false, None).unwrap();
        assert_eq!(
            inst_vh.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "plugins/CoolMod.asi".to_string(),
                "plugins/CoolMod.ini".to_string(),
                "mods/CoolModData/weapons.txt".to_string(),
            ])
        );
        assert_eq!(skipped_vh, vec!["mods/ViceHook.dll"]);
        assert!(!runner.join("mods/ViceHook.dll").exists());

        // 5. Larp/mods/ launcher wrapper
        let larp_zip = staging.join("leonida_fpv.zip");
        write_zip(
            &larp_zip,
            &[
                ("Larp/mods/LeonidaFPV.asi", b"MZ-FPV"),
                ("Larp/mods/LeonidaFPV.ini", b"[fpv]\n"),
                ("Larp/dinput8.dll", b"MZ-DINP"),
            ],
        );
        let (inst_larp, skipped_larp) = install_mod_file(&runner, &larp_zip, false, None).unwrap();
        assert_eq!(
            inst_larp.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "plugins/LeonidaFPV.asi".to_string(),
                "plugins/LeonidaFPV.ini".to_string(),
            ])
        );
        assert_eq!(skipped_larp, vec!["Larp/dinput8.dll"]);

        // 6. Flat .luau with lib/ + assets wraps cleanly into packages/<preferred_slug>/
        let luau_pkg_zip = staging.join("download_12345.zip");
        write_zip(
            &luau_pkg_zip,
            &[
                ("main.luau", b"return true\n"),
                ("lib/math.luau", b"return {}\n"),
                ("assets/icon.png", b"\x89PNG"),
            ],
        );
        let (inst_luau, _) =
            install_mod_file(&runner, &luau_pkg_zip, false, Some("mini_hud")).unwrap();
        assert_eq!(
            inst_luau.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "packages/mini_hud/vise.mod.json".to_string(),
                "packages/mini_hud/scripts/main.luau".to_string(),
                "packages/mini_hud/scripts/lib/math.luau".to_string(),
                "packages/mini_hud/assets/icon.png".to_string(),
            ])
        );
        let meta: Value = serde_json::from_str(
            &fs::read_to_string(runner.join("packages/mini_hud/vise.mod.json")).unwrap(),
        )
        .unwrap();
        assert_eq!(meta["entry"], "scripts/main.luau");
        assert_eq!(meta["name"], "Mini Hud");

        // 7. Auto-wrapped top-level stream/ + textures/
        let auto_dirs_zip = staging.join("vice_cars_pack.zip");
        write_zip(
            &auto_dirs_zip,
            &[
                ("stream/cheetah.zdr", b"RSC8CAR"),
                ("textures/cheetah.dgtex", b"DGTXCAR"),
            ],
        );
        let (inst_auto, _) = install_mod_file(&runner, &auto_dirs_zip, false, None).unwrap();
        assert!(inst_auto.contains(&"packages/vice_cars_pack/vise.mod.json".to_string()));
        assert!(inst_auto.contains(&"packages/vice_cars_pack/stream/cheetah.zdr".to_string()));
        assert!(inst_auto.contains(&"packages/vice_cars_pack/textures/cheetah.dgtex".to_string()));

        // 8. Multi-file stream with addon/ preserved
        let addon_zip = staging.join("lucia_outfit.zip");
        write_zip(
            &addon_zip,
            &[
                ("lucia_outfit/addon/lucia_top.zdr", b"TOP"),
                ("lucia_outfit/addon/lucia_top.ztyp", b"TYP"),
            ],
        );
        let (inst_addon, _) = install_mod_file(&runner, &addon_zip, false, None).unwrap();
        assert_eq!(
            inst_addon.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "mods/stream/lucia_outfit/addon/lucia_top.zdr".to_string(),
                "mods/stream/lucia_outfit/addon/lucia_top.ztyp".to_string(),
            ])
        );
    }

    #[test]
    fn install_mod_file_security_rejections() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path().join("runner");
        let staging = dir.path().join("staging");
        fs::create_dir_all(&runner).unwrap();
        fs::create_dir_all(&staging).unwrap();

        // Zip-slip traversal
        let evil_zip = staging.join("evil.zip");
        write_zip(&evil_zip, &[("../pwn.dll", b"bad")]);
        assert!(install_mod_file(&runner, &evil_zip, false, None).is_err());

        // Archive with only protected runtime file
        let core_zip = staging.join("deep_core.zip");
        write_zip(&core_zip, &[("mods/sub/deep/vise_core.dll", b"EVIL")]);
        let err = install_mod_file(&runner, &core_zip, false, None).unwrap_err();
        assert!(err.message.to_ascii_lowercase().contains("protected"));

        // Preset zip containing only preset.json + protected vise.ini
        let preset_ini = staging.join("preset_ini.zip");
        write_zip(
            &preset_ini,
            &[
                ("my_preset/preset.json", b"{}"),
                ("my_preset/nested/vise.ini", b"[vise]\n"),
            ],
        );
        let err = install_mod_file(&runner, &preset_ini, false, None).unwrap_err();
        assert!(err.message.to_ascii_lowercase().contains("protected"));

        // Blocked executable inside zip
        let exe_zip = staging.join("has_exe.zip");
        write_zip(&exe_zip, &[("Good.asi", b"MZ"), ("setup.exe", b"MZ-EXE")]);
        let err = install_mod_file(&runner, &exe_zip, false, None).unwrap_err();
        assert!(err.message.contains("Blocked executable"));
        assert!(!runner.join("plugins/Good.asi").exists());

        // Dev/doc-only zip refused
        let dev_zip = staging.join("dev_only.zip");
        write_zip(
            &dev_zip,
            &[
                ("README.md", b"hi"),
                ("tool.py", b"pass"),
                ("notes.txt", b"notes"),
            ],
        );
        let err = install_mod_file(&runner, &dev_zip, false, None).unwrap_err();
        assert!(err.message.contains("No installable mod files"));

        // Bare protected files & blocked executables refused
        for bare in [
            "dinput8.dll",
            "ScriptHookV.dll",
            "ViceHook.dll",
            "xinput1_4.dll",
            "vise_core.dll",
            "SHA256SUMS.txt",
            "evil.bat",
            "dropper.ps1",
        ] {
            let f = staging.join(bare);
            fs::write(&f, b"BAD").unwrap();
            assert!(
                install_mod_file(&runner, &f, false, None).is_err(),
                "expected refusal for {}",
                bare
            );
        }
    }

    #[test]
    fn install_mod_file_grouping_single_zip_and_bom_manifest() {
        let dir = TempDir::new().unwrap();
        let runner = dir.path().join("runner");
        let staging = dir.path().join("staging");
        fs::create_dir_all(&runner).unwrap();
        fs::create_dir_all(&staging).unwrap();

        // Multi-file flat stream, texture, and patch archives group under slug
        let multi_stream = staging.join("wheel_pack.zip");
        write_zip(&multi_stream, &[("wheel_a.zdr", b"WA"), ("wheel_b.zdr", b"WB")]);
        let (inst_s, _) = install_mod_file(&runner, &multi_stream, false, None).unwrap();
        assert_eq!(
            inst_s.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "mods/stream/wheel_pack/wheel_a.zdr".to_string(),
                "mods/stream/wheel_pack/wheel_b.zdr".to_string(),
            ])
        );

        let multi_tex = staging.join("hd_roads.zip");
        write_zip(&multi_tex, &[("asphalt.dgtex", b"D1"), ("curb.dgtex", b"D2")]);
        let (inst_t, _) = install_mod_file(&runner, &multi_tex, false, None).unwrap();
        assert_eq!(
            inst_t.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "mods/textures/hd_roads/asphalt.dgtex".to_string(),
                "mods/textures/hd_roads/curb.dgtex".to_string(),
            ])
        );

        let multi_patch = staging.join("weather_tweaks.zip");
        write_zip(&multi_patch, &[("rain.vpatch.json", b"{}"), ("fog.vpatch.json", b"{}")]);
        let (inst_p, _) = install_mod_file(&runner, &multi_patch, false, None).unwrap();
        assert_eq!(
            inst_p.into_iter().collect::<HashSet<_>>(),
            HashSet::from([
                "mods/patches/weather_tweaks/rain.vpatch.json".to_string(),
                "mods/patches/weather_tweaks/fog.vpatch.json".to_string(),
            ])
        );

        // Single-file ZIP flat routing
        let single_zip = staging.join("one_model.zip");
        write_zip(&single_zip, &[("single_car.zdr", b"ONE")]);
        assert_eq!(
            install_mod_file(&runner, &single_zip, false, None).unwrap().0,
            vec!["mods/stream/single_car.zdr"]
        );

        // Mixed stream + patch without .asi -> auto-wrapped package
        let mixed_zip = staging.join("neon_kit.zip");
        write_zip(&mixed_zip, &[("neon_car.zdr", b"RSC8"), ("neon.vpatch.json", b"{}")]);
        let (inst_mixed, _) = install_mod_file(&runner, &mixed_zip, false, None).unwrap();
        assert!(inst_mixed.contains(&"packages/neon_kit/vise.mod.json".to_string()));
        assert!(inst_mixed.contains(&"packages/neon_kit/stream/neon_car.zdr".to_string()));
        assert!(inst_mixed.contains(&"packages/neon_kit/patches/neon.vpatch.json".to_string()));

        // UTF-8 BOM in vise-package.json fallback + .ztd stream texture toggle
        let bom_pkg = runner.join("packages/bom_test");
        fs::create_dir_all(&bom_pkg).unwrap();
        fs::write(
            bom_pkg.join("vise-package.json"),
            "\u{FEFF}{\"id\":\"bom_test\",\"name\":\"BOM Pack\",\"version\":\"0.9.1\"}",
        )
        .unwrap();
        fs::write(runner.join("mods/stream/car_tex.ztd"), b"ZTD").unwrap();

        let assets = list_assets(&runner);
        let bom_item = assets
            .iter()
            .find(|a| a.category == "package" && a.relative == "bom_test")
            .unwrap();
        assert_eq!(bom_item.name, "BOM Pack");
        assert_eq!(bom_item.detail, "v0.9.1");
        assert!(assets
            .iter()
            .any(|a| a.category == "texture" && a.detail == "mods/stream" && a.relative == "car_tex.ztd"));

        // Toggling a .ztd texture operates in mods/stream/.disabled/ (not mods/textures/)
        let ztd_off = toggle_asset(&runner, "texture", "car_tex.ztd", false).unwrap();
        assert!(!ztd_off.enabled);
        assert_eq!(ztd_off.detail, "mods/stream");
        assert!(runner.join("mods/stream/.disabled/car_tex.ztd").is_file());
        assert!(toggle_asset(&runner, "texture", "car_tex.ztd", true).unwrap().enabled);

        // Launcher wrapper alongside stray non-mod root file
        let vodka_zip = staging.join("vodka_mod.zip");
        write_zip(
            &vodka_zip,
            &[
                ("install_guide.pdf", b"%PDF"),
                ("VODKA/plugins/Drift.asi", b"MZ"),
            ],
        );
        let (inst_vodka, skipped_vodka) = install_mod_file(&runner, &vodka_zip, false, None).unwrap();
        assert_eq!(inst_vodka, vec!["plugins/Drift.asi"]);
        assert_eq!(skipped_vodka, vec!["install_guide.pdf"]);

        // Entry cap enforcement via plan_mod_archive
        let tiny_zip = staging.join("tiny_cap.zip");
        write_zip(&tiny_zip, &[("a.asi", b"1"), ("b.asi", b"2"), ("c.asi", b"3")]);
        let mut za = ZipArchive::new(File::open(&tiny_zip).unwrap()).unwrap();
        assert!(plan_mod_archive(&mut za, "tiny_cap.zip", None, 2, MAX_MOD_ARCHIVE_BYTES).is_err());
        assert!(plan_mod_archive(&mut za, "tiny_cap.zip", None, MAX_MOD_ARCHIVE_ENTRIES, 2).is_err());
    }
}
