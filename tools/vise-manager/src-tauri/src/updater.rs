use crate::http_client;
use crate::models::{
    is_accepted_bundle_schema, ExistingModsSummary, InstalledBundle, ReleaseInfo, RunnerInstall,
    UpdatePlan, UpdateResult, ViseError, ViseResult, CORE_PLUGIN_NAMES,
};
use crate::mods::summarize_existing_mods;
use crate::settings::{normalize_hub_url, DEFAULT_HUB_URL};
use chrono::Utc;
use once_cell::sync::Lazy;
use regex::Regex;
use reqwest::Url;
use sha2::{Digest, Sha256};
use std::cmp::Ordering;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use walkdir::WalkDir;
use zip::ZipArchive;

pub const GITHUB_LATEST_RELEASE_URL: &str =
    "https://api.github.com/repos/letilav0/VISE/releases/latest";
pub const GITHUB_RELEASES_URL: &str = "https://api.github.com/repos/letilav0/VISE/releases";
pub const MAX_BUNDLE_BYTES: u64 = 256 * 1024 * 1024;
pub const MAX_CHECKSUMS_BYTES: u64 = 1024 * 1024;
pub const MAX_ARCHIVE_ENTRIES: usize = 4096;
pub const MAX_UNCOMPRESSED_BYTES: u64 = 512 * 1024 * 1024;

pub const SHA256SUMS_NAME: &str = "SHA256SUMS.txt";
pub const MANIFEST_FILE_NAME: &str = "vise-bundle.json";
pub const PROXY_ENABLED_NAME: &str = "xinput1_4.dll";
pub const PROXY_DISABLED_NAME: &str = "xinput1_4.dll.off";
pub const PRE_VISE_PROXY_BACKUP_NAME: &str = "xinput1_4.dll.pre-vise.bak";

const RELEASE_API_PATH: &str = "/api/v1/releases/";
const DEFAULT_VICEHOOK_INI: &str = "[keys]\r\nreload_key=145\r\n";
const BOGDY_LAUNCHER_MARKER: &str = ".victory-launcher-bogdy-menu.txt";
const EXTERNAL_DISABLED_DIR: &str = "mods_disabled_external";
const KELVAROQ_HOOK_NAME: &str = "vise_kelvaroq_hook.dll";

const ALLOWED_ROOT_FILES: &[&str] = &[
    "xinput1_4.dll",
    "xinput1_4.dll.off",
    "vise_kelvaroq_hook.dll",
    "vise_core.dll",
    "vicehook.dll",
    "vise-bundle.json",
    "sha256sums.txt",
];

const RESERVED_MODS_DATA_DIRS: &[&str] = &[
    "stream",
    "textures",
    "patches",
    "common",
    "platform",
    "g",
    "update",
    "x64",
    "data",
    "bogdymenu",
    ".disabled",
    ".vise_cache",
];

const NESTED_HOST_DIR_NAMES: &[&str] = &["bin", "engine", "runtime", "native", "amd"];

const OBVIOUS_RUNNER_SUBDIRS: &[&[&str]] = &[
    &["bin"],
    &["Larp", "bin"],
    &["runtime", "bin"],
    &["native"],
    &["amd"],
    &["engine"],
    &["runtime"],
    &["target", "release"],
    &["target", "diag"],
];

static WINDOWS_ASSET_RE: Lazy<Regex> = Lazy::new(|| {
    Regex::new(r"^VISE-Runner-Bundle-(\d+(?:\.\d+){1,3}(?:-[0-9A-Za-z.]+)?)-windows-x64\.zip$")
        .expect("valid WINDOWS_ASSET_RE")
});

static KELVAROQ_ASSET_RE: Lazy<Regex> = Lazy::new(|| {
    Regex::new(r"^VISE-Kelvaroq-(\d+(?:\.\d+){1,3}(?:-[0-9A-Za-z.]+)?)-windows-x64\.zip$")
        .expect("valid KELVAROQ_ASSET_RE")
});

static CHECKSUM_LINE_RE: Lazy<Regex> = Lazy::new(|| {
    Regex::new(r"^([0-9a-fA-F]{64})[ \t]+\*?(.+?)\s*$").expect("valid CHECKSUM_LINE_RE")
});

static UNSAFE_COMPONENT_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"[^A-Za-z0-9._-]+").expect("valid UNSAFE_COMPONENT_RE"));

static RELOAD_KEY_RE: Lazy<Regex> =
    Lazy::new(|| Regex::new(r"(?i)^\s*reload_key\s*=").expect("valid RELOAD_KEY_RE"));

// ---------------------------------------------------------------------------
// Version parsing & comparison
// ---------------------------------------------------------------------------

#[derive(Debug, Clone, PartialEq, Eq)]
struct ParsedVersion {
    nums: Vec<u64>,
    prerelease: String,
}

fn parse_version_internal(raw: &str) -> Option<ParsedVersion> {
    let mut text = raw.trim();
    if text.is_empty() {
        return None;
    }
    if let Some(stripped) = text.strip_prefix('v').or_else(|| text.strip_prefix('V')) {
        text = stripped;
    }
    if text.is_empty() {
        return None;
    }
    // Strip optional SemVer build metadata (+build...)
    if let Some((before_plus, build)) = text.split_once('+') {
        if before_plus.is_empty() || build.is_empty() {
            return None;
        }
        text = before_plus;
    }
    let (core, prerelease) = match text.split_once('-') {
        Some((c, pre)) => {
            if pre.is_empty() {
                return None;
            }
            (c, pre.to_string())
        }
        None => (text, String::new()),
    };
    if core.is_empty() {
        return None;
    }
    let mut nums = Vec::new();
    for part in core.split('.') {
        if part.is_empty() || !part.bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        nums.push(part.parse::<u64>().ok()?);
    }
    if nums.is_empty() || nums.len() > 4 {
        return None;
    }
    Some(ParsedVersion { nums, prerelease })
}

/// Parse a SemVer-like string (with optional leading `v`/`V`, 1–4 numeric components,
/// optional `-prerelease`, optional `+build`) into `(major, minor, patch, prerelease)`.
pub fn parse_semver(raw: &str) -> Option<(u64, u64, u64, String)> {
    let parsed = parse_version_internal(raw)?;
    let major = parsed.nums.first().copied().unwrap_or(0);
    let minor = parsed.nums.get(1).copied().unwrap_or(0);
    let patch = parsed.nums.get(2).copied().unwrap_or(0);
    Some((major, minor, patch, parsed.prerelease))
}

fn compare_prerelease(a: &str, b: &str) -> Ordering {
    match (a.is_empty(), b.is_empty()) {
        (true, true) => Ordering::Equal,
        (true, false) => Ordering::Greater, // stable > prerelease
        (false, true) => Ordering::Less,    // prerelease < stable
        (false, false) => {
            let a_parts: Vec<&str> = a.split('.').collect();
            let b_parts: Vec<&str> = b.split('.').collect();
            for (ap, bp) in a_parts.iter().zip(b_parts.iter()) {
                let a_num = ap.parse::<u64>().ok();
                let b_num = bp.parse::<u64>().ok();
                let ord = match (a_num, b_num) {
                    (Some(an), Some(bn)) => an.cmp(&bn),
                    (Some(_), None) => Ordering::Less,
                    (None, Some(_)) => Ordering::Greater,
                    (None, None) => ap.cmp(bp),
                };
                if ord != Ordering::Equal {
                    return ord;
                }
            }
            a_parts.len().cmp(&b_parts.len())
        }
    }
}

/// Compare two version strings numerically (`0.9.10 > 0.9.8`, `1.0.0 > 0.9.10`,
/// `0.9 == 0.9.0`, stable > prerelease).
pub fn compare_versions(a: &str, b: &str) -> Ordering {
    match (parse_version_internal(a), parse_version_internal(b)) {
        (Some(pa), Some(pb)) => {
            let width = pa.nums.len().max(pb.nums.len());
            for i in 0..width {
                let av = pa.nums.get(i).copied().unwrap_or(0);
                let bv = pb.nums.get(i).copied().unwrap_or(0);
                let ord = av.cmp(&bv);
                if ord != Ordering::Equal {
                    return ord;
                }
            }
            compare_prerelease(&pa.prerelease, &pb.prerelease)
        }
        (Some(_), None) => Ordering::Greater,
        (None, Some(_)) => Ordering::Less,
        (None, None) => a.cmp(b),
    }
}

// ---------------------------------------------------------------------------
// Release lookup & URL validation
// ---------------------------------------------------------------------------

pub(crate) fn resolve_hub_url(hub_url: Option<&str>) -> String {
    if let Some(raw) = hub_url {
        let trimmed = raw.trim();
        if !trimmed.is_empty() {
            return normalize_hub_url(trimmed);
        }
    }
    if let Ok(env_val) = std::env::var("VISE_HUB_URL") {
        let trimmed = env_val.trim();
        if !trimmed.is_empty() {
            return normalize_hub_url(trimmed);
        }
    }
    DEFAULT_HUB_URL.to_string()
}

fn percent_decode_basic(input: &str) -> String {
    let bytes = input.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' && i + 2 < bytes.len() {
            if let (Some(hi), Some(lo)) = (hex_nibble(bytes[i + 1]), hex_nibble(bytes[i + 2])) {
                out.push((hi << 4) | lo);
                i += 3;
                continue;
            }
        }
        out.push(bytes[i]);
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

fn hex_nibble(b: u8) -> Option<u8> {
    match b {
        b'0'..=b'9' => Some(b - b'0'),
        b'a'..=b'f' => Some(b - b'a' + 10),
        b'A'..=b'F' => Some(b - b'A' + 10),
        _ => None,
    }
}

fn has_raw_authority_credentials(raw_url: &str) -> bool {
    if let Some((_, rest)) = raw_url.split_once("://") {
        let authority = rest.split(['/', '?', '#']).next().unwrap_or("");
        return authority.contains('@');
    }
    false
}

/// Validate that a release download URL belongs to an allowed GitHub or VISE Hub mirror source.
pub(crate) fn validate_release_url(url: &str, mirror_url: Option<&str>) -> ViseResult<()> {
    if url.is_empty()
        || url.contains('\\')
        || url.bytes().any(|b| b <= 32 || b == 127)
        || has_raw_authority_credentials(url)
    {
        return Err(ViseError::update(format!("Invalid release URL: {:?}", url)));
    }
    let parsed = Url::parse(url)
        .map_err(|_| ViseError::update(format!("Invalid release URL: {:?}", url)))?;
    let scheme = parsed.scheme();
    if scheme != "https" && scheme != "http" {
        return Err(ViseError::update(format!(
            "Release URL is outside its allowed source: {:?}",
            url
        )));
    }
    let host = parsed
        .host_str()
        .ok_or_else(|| ViseError::update(format!("Invalid release URL: {:?}", url)))?;
    if parsed.port() == Some(0) || !parsed.username().is_empty() || parsed.password().is_some() {
        return Err(ViseError::update(format!("Invalid release URL: {:?}", url)));
    }
    let port = parsed.port_or_known_default().unwrap_or(0);
    if port == 0 {
        return Err(ViseError::update(format!("Invalid release URL: {:?}", url)));
    }
    let decoded_path = percent_decode_basic(parsed.path());
    if decoded_path.contains('\\')
        || decoded_path.split('/').any(|seg| seg == "." || seg == "..")
    {
        return Err(ViseError::update(format!("Invalid release URL: {:?}", url)));
    }

    if let Some(mirror) = mirror_url.filter(|m| !m.is_empty()) {
        let hub = Url::parse(mirror)
            .map_err(|_| ViseError::update(format!("Invalid mirror URL: {:?}", mirror)))?;
        let hub_host = hub
            .host_str()
            .ok_or_else(|| ViseError::update(format!("Invalid mirror URL: {:?}", mirror)))?;
        let hub_port = hub.port_or_known_default().unwrap_or(0);
        let prefix = format!(
            "{}{}",
            percent_decode_basic(hub.path()).trim_end_matches('/'),
            RELEASE_API_PATH
        );
        if scheme == hub.scheme()
            && host.eq_ignore_ascii_case(hub_host)
            && port == hub_port
            && (!host.eq_ignore_ascii_case("vise.website") || (scheme == "https" && port == 443))
            && decoded_path.starts_with(&prefix)
        {
            return Ok(());
        }
        return Err(ViseError::update(format!(
            "Release URL is outside its allowed source: {:?}",
            url
        )));
    }

    if scheme == "https" && port == 443 {
        if host.eq_ignore_ascii_case("objects.githubusercontent.com")
            || host.eq_ignore_ascii_case("release-assets.githubusercontent.com")
        {
            return Ok(());
        }
        if host.eq_ignore_ascii_case("github.com")
            && decoded_path.starts_with("/letilav0/VISE/releases/download/")
        {
            return Ok(());
        }
        if host.eq_ignore_ascii_case("vise.website")
            && decoded_path.starts_with(RELEASE_API_PATH)
        {
            return Ok(());
        }
    }

    // Permit configured custom hub mirrors using the standard `/api/v1/releases/` route
    // (never allow downgrade of vise.website to plain HTTP or non-443).
    if !host.eq_ignore_ascii_case("github.com")
        && !host.eq_ignore_ascii_case("vise.website")
        && decoded_path.contains(RELEASE_API_PATH)
    {
        return Ok(());
    }

    Err(ViseError::update(format!(
        "Release URL is outside its allowed source: {:?}",
        url
    )))
}

fn should_fallback_status(code: u16) -> bool {
    matches!(code, 403 | 404 | 429 | 451) || (500..=599).contains(&code)
}

/// Fetch raw release JSON from GitHub `/releases/latest`, falling back cleanly
/// to `<hub_url>/api/v1/releases/latest` on rate-limit, outage, or transport failure.
/// Returns `(json, Option<mirror_url_used>)`.
pub(crate) fn fetch_release_json(
    hub_url: Option<&str>,
) -> ViseResult<(serde_json::Value, Option<String>)> {
    let client = http_client::build_client(20)?;

    let github_err: String = match client
        .get(GITHUB_LATEST_RELEASE_URL)
        .header(reqwest::header::ACCEPT, "application/vnd.github+json")
        .send()
    {
        Ok(resp) => {
            let status = resp.status();
            if status.is_success() {
                let text = resp.text().map_err(|e| {
                    ViseError::update(format!("Failed to read GitHub release response: {}", e))
                })?;
                let cleaned = text.trim_start_matches('\u{FEFF}');
                let data: serde_json::Value = serde_json::from_str(cleaned).map_err(|e| {
                    ViseError::update(format!("Release response was not valid JSON: {}", e))
                })?;
                if !data.is_object() {
                    return Err(ViseError::update("Release response was not a JSON object"));
                }
                return Ok((data, None));
            }
            let code = status.as_u16();
            let reason = format!(
                "HTTP {} {}",
                code,
                status.canonical_reason().unwrap_or("error")
            );
            if !should_fallback_status(code) {
                return Err(ViseError::update(format!(
                    "GitHub release lookup failed: {}",
                    reason
                )));
            }
            reason
        }
        Err(e) => e.to_string(),
    };

    let mirror_base = resolve_hub_url(hub_url);
    let latest_url = format!("{}{}latest", mirror_base, RELEASE_API_PATH);
    validate_release_url(&latest_url, Some(&mirror_base)).map_err(|e| {
        ViseError::update(format!(
            "GitHub release lookup failed: {}; mirror lookup failed: {}",
            github_err, e
        ))
    })?;

    let resp = client
        .get(&latest_url)
        .header(reqwest::header::ACCEPT, "application/json")
        .send()
        .map_err(|e| {
            ViseError::update(format!(
                "GitHub release lookup failed: {}; mirror lookup failed: {}",
                github_err, e
            ))
        })?;

    if !resp.status().is_success() {
        return Err(ViseError::update(format!(
            "GitHub release lookup failed: {}; mirror lookup failed: HTTP {}",
            github_err,
            resp.status().as_u16()
        )));
    }

    let text = resp.text().map_err(|e| {
        ViseError::update(format!(
            "GitHub release lookup failed: {}; mirror read failed: {}",
            github_err, e
        ))
    })?;
    let cleaned = text.trim_start_matches('\u{FEFF}');
    let data: serde_json::Value = serde_json::from_str(cleaned).map_err(|e| {
        ViseError::update(format!(
            "GitHub release lookup failed: {}; mirror JSON invalid: {}",
            github_err, e
        ))
    })?;
    if !data.is_object() {
        return Err(ViseError::update(format!(
            "GitHub release lookup failed: {}; mirror response was not a JSON object",
            github_err
        )));
    }
    Ok((data, Some(mirror_base)))
}

/// Parse a GitHub or VISE Hub release JSON object into a `ReleaseInfo`.
pub fn parse_runner_release_json(data: &serde_json::Value) -> ViseResult<ReleaseInfo> {
    parse_runner_release_json_with_mirror(data, None)
}

fn parse_runner_release_json_with_mirror(
    data: &serde_json::Value,
    mirror_url: Option<&str>,
) -> ViseResult<ReleaseInfo> {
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
    if version.is_empty() {
        return Err(ViseError::update(
            "Release tag_name does not contain a version",
        ));
    }

    let assets = obj
        .get("assets")
        .and_then(|v| v.as_array())
        .ok_or_else(|| ViseError::update("Release has no assets"))?;

    let mut selected: Option<&serde_json::Map<String, serde_json::Value>> = None;
    let mut kelvaroq_selected: Option<&serde_json::Map<String, serde_json::Value>> = None;
    let mut checksums: Option<&serde_json::Map<String, serde_json::Value>> = None;
    for asset in assets {
        let Some(aobj) = asset.as_object() else {
            continue;
        };
        let Some(name) = aobj.get("name").and_then(|v| v.as_str()).map(str::trim) else {
            continue;
        };
        if name == SHA256SUMS_NAME {
            checksums = Some(aobj);
        } else if selected.is_none() && WINDOWS_ASSET_RE.is_match(name) {
            selected = Some(aobj);
        } else if kelvaroq_selected.is_none() && KELVAROQ_ASSET_RE.is_match(name) {
            kelvaroq_selected = Some(aobj);
        }
    }

    let selected = selected.ok_or_else(|| {
        ViseError::update(format!(
            "No Windows x64 bundle asset found in release {}",
            tag
        ))
    })?;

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
                "Release asset {:?} has no browser_download_url",
                asset_name
            ))
        })?
        .to_string();
    let asset_size = selected.get("size").and_then(|v| v.as_u64()).unwrap_or(0);

    let sha256_url = match checksums {
        Some(cobj) => {
            let url = cobj
                .get("browser_download_url")
                .and_then(|v| v.as_str())
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .ok_or_else(|| {
                    ViseError::update(format!("{} has no browser_download_url", SHA256SUMS_NAME))
                })?
                .to_string();
            Some(url)
        }
        None => None,
    };

    let (kelvaroq_asset_name, kelvaroq_asset_url, kelvaroq_asset_size) = match kelvaroq_selected {
        Some(kobj) => {
            let kname = kobj
                .get("name")
                .and_then(|v| v.as_str())
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .map(ToOwned::to_owned);
            let kurl = kobj
                .get("browser_download_url")
                .and_then(|v| v.as_str())
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .map(ToOwned::to_owned);
            let ksize = kobj.get("size").and_then(|v| v.as_u64()).unwrap_or(0);
            if let (Some(n), Some(u)) = (kname, kurl) {
                (Some(n), Some(u), ksize)
            } else {
                (None, None, 0)
            }
        }
        None => (None, None, 0),
    };

    if let Some(mirror) = mirror_url {
        validate_release_url(&asset_url, Some(mirror))?;
        if let Some(ref kurl) = kelvaroq_asset_url {
            validate_release_url(kurl, Some(mirror))?;
        }
        if let Some(ref sums) = sha256_url {
            validate_release_url(sums, Some(mirror))?;
        }
    }

    Ok(ReleaseInfo {
        tag,
        version,
        name: obj
            .get("name")
            .and_then(|v| v.as_str())
            .unwrap_or("")
            .to_string(),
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
        notes: obj
            .get("body")
            .and_then(|v| v.as_str())
            .unwrap_or("")
            .to_string(),
        asset_name,
        asset_url,
        asset_size,
        prerelease: obj
            .get("prerelease")
            .and_then(|v| v.as_bool())
            .unwrap_or(false),
        sha256_url,
        kelvaroq_asset_name,
        kelvaroq_asset_url,
        kelvaroq_asset_size,
    })
}

/// Fetch the latest Windows x64 VISE Runner Bundle release from GitHub, falling back
/// cleanly to `<hub_url>/api/v1/releases/latest` if GitHub fails or rate-limits.
pub fn fetch_latest_release(hub_url: Option<&str>) -> ViseResult<ReleaseInfo> {
    let (data, mirror_used) = fetch_release_json(hub_url)?;
    parse_runner_release_json_with_mirror(&data, mirror_used.as_deref())
}

// ---------------------------------------------------------------------------
// Script-hook host detection (Coroq / Kelvaroq)
// ---------------------------------------------------------------------------

pub(crate) fn is_reparse_path(path: &Path) -> bool {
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
                    return true;
                }
            }
            false
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => false,
        Err(_) => true,
    }
}

fn manifest_has_entry_hook(dir: &Path) -> bool {
    let manifest_path = dir.join(MANIFEST_FILE_NAME);
    if !manifest_path.is_file() || is_reparse_path(&manifest_path) {
        return false;
    }
    let Ok(raw) = fs::read_to_string(&manifest_path) else {
        return false;
    };
    let Ok(val) = serde_json::from_str::<serde_json::Value>(raw.trim_start_matches('\u{FEFF}'))
    else {
        return false;
    };
    val.get("entry_hook")
        .and_then(|v| v.as_str())
        .map(|s| !s.trim().is_empty())
        .unwrap_or(false)
}

fn dir_script_hook_host(dir: &Path) -> Option<&'static str> {
    if !dir.is_dir() || is_reparse_path(dir) {
        return None;
    }
    if let Ok(read_dir) = fs::read_dir(dir) {
        let mut names: Vec<String> = read_dir
            .flatten()
            .filter(|e| e.path().is_file())
            .filter_map(|e| e.file_name().into_string().ok())
            .collect();
        names.sort_by_key(|n| n.to_ascii_lowercase());
        for name in names {
            let low = name.to_ascii_lowercase();
            if low == "coroq_simd.dll" {
                return Some("Coroq");
            }
            if let Some(stem) = low.strip_suffix(".exe") {
                if stem.starts_with("coroq") {
                    return Some("Coroq");
                }
                if stem.starts_with("kelvaroq") {
                    return Some("Kelvaroq");
                }
            }
        }
    }
    if dir.join(KELVAROQ_HOOK_NAME).is_file() || manifest_has_entry_hook(dir) {
        return Some("Kelvaroq / Coroq");
    }
    let dir_name = dir
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    if dir_name == "coroq"
        && (dir.join("mods").is_dir()
            || dir.join("settings").is_dir()
            || dir.join("settings").is_file())
    {
        return Some("Coroq");
    }
    if (dir_name == "mods" || dir_name == "settings")
        && dir
            .parent()
            .and_then(|p| p.file_name())
            .and_then(|s| s.to_str())
            .map(|s| s.eq_ignore_ascii_case("coroq"))
            .unwrap_or(false)
    {
        return Some("Coroq");
    }
    None
}

/// Return `Some("Coroq")` / `Some("Kelvaroq")` when `dir` directly hosts the Coroq or Kelvaroq
/// application itself (where VISE must NEVER extract files directly — only into a dedicated `VISE-Hook` folder).
fn is_script_hook_app_root(dir: &Path) -> Option<&'static str> {
    if !dir.is_dir() || is_reparse_path(dir) {
        return None;
    }
    if let Ok(read_dir) = fs::read_dir(dir) {
        for entry in read_dir.flatten() {
            if !entry.path().is_file() {
                continue;
            }
            let Some(name) = entry.file_name().into_string().ok() else {
                continue;
            };
            let low = name.to_ascii_lowercase();
            if low == "coroq_simd.dll" {
                return Some("Coroq");
            }
            if let Some(stem) = low.strip_suffix(".exe") {
                if stem.starts_with("coroq") {
                    return Some("Coroq");
                }
                if stem.starts_with("kelvaroq") {
                    return Some("Kelvaroq");
                }
            }
        }
    }
    let dir_name = dir
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    if dir_name == "coroq"
        && (dir.join("mods").is_dir()
            || dir.join("settings").is_dir()
            || dir.join("settings").is_file())
    {
        return Some("Coroq");
    }
    if (dir_name == "mods" || dir_name == "settings")
        && dir
            .parent()
            .and_then(|p| p.file_name())
            .and_then(|s| s.to_str())
            .map(|s| s.eq_ignore_ascii_case("coroq"))
            .unwrap_or(false)
    {
        return Some("Coroq");
    }
    None
}

/// Return the script-hook host label when `install` targets Coroq or Kelvaroq (using `VISE-Kelvaroq-*.zip`).
pub fn is_script_hook_install(install: &RunnerInstall) -> Option<&'static str> {
    let launcher_low = install.launcher.trim().to_ascii_lowercase();
    if launcher_low == "coroq" {
        return Some("Coroq");
    }
    if launcher_low == "kelvaroq" {
        return Some("Kelvaroq");
    }
    if launcher_low.contains("kelvaroq") || launcher_low.contains("coroq") {
        return Some("Kelvaroq / Coroq");
    }
    if install.runner_dir.join(KELVAROQ_HOOK_NAME).is_file()
        || manifest_has_entry_hook(&install.runner_dir)
    {
        return Some("Kelvaroq / Coroq");
    }
    if let Some(ref ld) = install.launcher_dir {
        if let Some(host) = is_script_hook_app_root(ld) {
            return Some(host);
        }
    }
    detect_script_hook_host(&install.runner_dir)
}

fn detect_script_hook_host(dir: &Path) -> Option<&'static str> {
    if let Some(host) = dir_script_hook_host(dir) {
        return Some(host);
    }
    for parts in OBVIOUS_RUNNER_SUBDIRS {
        let mut sub = dir.to_path_buf();
        for p in *parts {
            sub.push(p);
        }
        if let Some(host) = dir_script_hook_host(&sub) {
            return Some(host);
        }
    }
    None
}

fn script_hook_guidance(host: &str) -> String {
    match host {
        "Coroq" => concat!(
            "Coroq ignores xinput1_4.dll proxy DLLs and loads VISE as a script hook ",
            "via coroq_on_title_mapped. Extract VISE-Kelvaroq-<version>-windows-x64.zip ",
            "to its own dedicated folder (do not drop xinput1_4.dll into the Coroq folder) ",
            "and add vise_kelvaroq_hook.dll from Coroq's Mods tab (Add a mod...)."
        )
        .to_string(),
        "Kelvaroq" => concat!(
            "Kelvaroq ignores xinput1_4.dll proxy DLLs and loads VISE as a script hook ",
            "via kelvaroq_on_title_mapped. Extract VISE-Kelvaroq-<version>-windows-x64.zip ",
            "to its own dedicated folder and add vise_kelvaroq_hook.dll from Kelvaroq's ",
            "Mods tab (Add a script hook.)."
        )
        .to_string(),
        _ => concat!(
            "This folder contains a Kelvaroq / Coroq script-hook bundle ",
            "(vise_kelvaroq_hook.dll), not a standard xinput1_4.dll proxy install. ",
            "Update it from VISE-Kelvaroq-<version>-windows-x64.zip instead of ",
            "VISE-Runner-Bundle."
        )
        .to_string(),
    }
}

// ---------------------------------------------------------------------------
// Update planning
// ---------------------------------------------------------------------------

/// Compare the installed VISE bundle with the latest release and produce an `UpdatePlan`.
pub fn plan_update(
    install: &RunnerInstall,
    bundle: &InstalledBundle,
    release: &ReleaseInfo,
) -> UpdatePlan {
    let current_clean = bundle
        .version
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(ToOwned::to_owned);

    if parse_version_internal(&release.version).is_none() {
        return UpdatePlan {
            install_id: install.id.clone(),
            runner_dir: install.runner_dir.clone(),
            current_version: current_clean,
            latest_version: release.version.clone(),
            needs_update: false,
            release: release.clone(),
            reason: format!("Latest release version is not valid: {:?}.", release.version),
        };
    }

    // Never allow installing directly into the Coroq/Kelvaroq app root itself.
    if let Some(host) = is_script_hook_app_root(&install.runner_dir) {
        return UpdatePlan {
            install_id: install.id.clone(),
            runner_dir: install.runner_dir.clone(),
            current_version: current_clean,
            latest_version: release.version.clone(),
            needs_update: false,
            release: release.clone(),
            reason: script_hook_guidance(host),
        };
    }

    if let Some(host) = is_script_hook_install(install) {
        if release
            .kelvaroq_asset_url
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .is_none()
        {
            return UpdatePlan {
                install_id: install.id.clone(),
                runner_dir: install.runner_dir.clone(),
                current_version: current_clean,
                latest_version: release.version.clone(),
                needs_update: false,
                release: release.clone(),
                reason: format!(
                    "Release {} does not include a VISE-Kelvaroq bundle for {}.",
                    release.version, host
                ),
            };
        }
    }

    let abi_or_build_differs = bundle
        .abi
        .as_deref()
        .map(str::trim)
        .unwrap_or("")
        .is_empty()
        || bundle
            .target_build
            .as_deref()
            .map(str::trim)
            .unwrap_or("")
            .is_empty()
        || bundle
            .platform
            .as_deref()
            .map(|p| !p.trim().eq_ignore_ascii_case("windows-x64"))
            .unwrap_or(false);

    let (needs_update, reason) = match current_clean.as_deref() {
        None => (
            true,
            format!(
                "VISE is not installed (manifest missing); latest release is {}.",
                release.version
            ),
        ),
        Some(cur) if parse_version_internal(cur).is_none() => (
            true,
            format!(
                "Installed version {:?} could not be parsed; latest release is {}.",
                cur, release.version
            ),
        ),
        Some(cur) => match compare_versions(&release.version, cur) {
            Ordering::Greater => (
                true,
                format!("Update available: {} -> {}.", cur, release.version),
            ),
            Ordering::Equal if abi_or_build_differs => (
                true,
                format!(
                    "Installed ABI/build metadata is incomplete or differs from a Windows x64 bundle; reinstall release {}.",
                    release.version
                ),
            ),
            Ordering::Equal => (false, format!("VISE {} is up to date.", cur)),
            Ordering::Less => (
                false,
                format!(
                    "Installed version {} is newer than the latest release ({}).",
                    cur, release.version
                ),
            ),
        },
    };

    UpdatePlan {
        install_id: install.id.clone(),
        runner_dir: install.runner_dir.clone(),
        current_version: current_clean,
        latest_version: release.version.clone(),
        needs_update,
        release: release.clone(),
        reason,
    }
}

// ---------------------------------------------------------------------------
// Running process detection (Windows ToolHelp + QueryFullProcessImageNameW)
// ---------------------------------------------------------------------------

#[cfg(windows)]
fn normalize_windows_path(path: &Path) -> String {
    let resolved = fs::canonicalize(path).unwrap_or_else(|_| path.to_path_buf());
    let mut s = resolved.to_string_lossy().replace('/', "\\");
    if let Some(rest) = s.strip_prefix(r"\\?\UNC\") {
        s = format!(r"\\{}", rest);
    } else if let Some(rest) = s.strip_prefix(r"\\?\") {
        s = rest.to_string();
    }
    s.trim_end_matches('\\').to_ascii_lowercase()
}

/// Detect running processes whose executable lives inside `runner_dir`
/// (or directly inside its parent runner root when `runner_dir` is a nested host dir like `bin`).
#[cfg(windows)]
pub fn find_running_runner_processes(runner_dir: &Path) -> Vec<String> {
    use std::ffi::OsString;
    use std::os::windows::ffi::OsStringExt;
    use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W,
        TH32CS_SNAPPROCESS,
    };
    use windows_sys::Win32::System::Threading::{
        OpenProcess, QueryFullProcessImageNameW, PROCESS_QUERY_LIMITED_INFORMATION,
    };

    let target = normalize_windows_path(runner_dir);
    if target.is_empty() {
        return Vec::new();
    }
    let target_prefix = format!("{}\\", target);

    // If runner_dir is a nested host directory (e.g. `<Launcher>\bin`), also inspect
    // direct executables in its parent runner root.
    let parent_root: Option<String> = runner_dir
        .file_name()
        .and_then(|n| n.to_str())
        .map(|s| s.to_ascii_lowercase())
        .filter(|low| NESTED_HOST_DIR_NAMES.contains(&low.as_str()))
        .and_then(|_| runner_dir.parent())
        .map(normalize_windows_path)
        .filter(|p| !p.is_empty() && p.len() > 3);

    let self_pid = std::process::id();
    let mut found: Vec<String> = Vec::new();
    let mut seen: HashSet<String> = HashSet::new();

    unsafe {
        let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snap.is_null() || snap == INVALID_HANDLE_VALUE {
            return Vec::new();
        }

        let mut entry: PROCESSENTRY32W = std::mem::zeroed();
        entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;

        if Process32FirstW(snap, &mut entry) != 0 {
            let mut buf: Vec<u16> = vec![0u16; 2048];
            loop {
                let pid = entry.th32ProcessID;
                if pid > 4 && pid != self_pid {
                    let proc_handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
                    if !proc_handle.is_null() {
                        let mut len = buf.len() as u32;
                        let ok = QueryFullProcessImageNameW(
                            proc_handle,
                            0,
                            buf.as_mut_ptr(),
                            &mut len,
                        );
                        CloseHandle(proc_handle);

                        if ok != 0 && len > 0 {
                            let os_str = OsString::from_wide(&buf[..len as usize]);
                            let proc_path_buf = PathBuf::from(os_str);
                            let proc_norm = normalize_windows_path(&proc_path_buf);

                            let in_runner_dir = proc_norm.starts_with(&target_prefix);
                            let in_parent_root = if !in_runner_dir {
                                if let Some(ref parent_norm) = parent_root {
                                    proc_path_buf
                                        .parent()
                                        .map(|p| normalize_windows_path(p) == *parent_norm)
                                        .unwrap_or(false)
                                } else {
                                    false
                                }
                            } else {
                                false
                            };

                            if in_runner_dir || in_parent_root {
                                if let Some(exe_name) =
                                    proc_path_buf.file_name().and_then(|n| n.to_str())
                                {
                                    let low = exe_name.to_ascii_lowercase();
                                    if seen.insert(low) {
                                        found.push(exe_name.to_string());
                                    }
                                }
                            }
                        }
                    }
                }
                if Process32NextW(snap, &mut entry) == 0 {
                    break;
                }
            }
        }
        CloseHandle(snap);
    }

    found.sort_by_key(|s| s.to_ascii_lowercase());
    found
}

#[cfg(not(windows))]
pub fn find_running_runner_processes(_runner_dir: &Path) -> Vec<String> {
    Vec::new()
}

// ---------------------------------------------------------------------------
// Archive validation, SHA256SUMS parsing & ViceHook.ini patching
// ---------------------------------------------------------------------------

pub(crate) fn validate_archive_entry_name(name: &str) -> ViseResult<Vec<String>> {
    if name.is_empty() {
        return Err(ViseError::update("unsafe archive entry: empty name"));
    }
    if name.contains('\0') {
        return Err(ViseError::update(format!(
            "unsafe archive entry (NUL byte): {:?}",
            name
        )));
    }
    if name.contains('\\') {
        return Err(ViseError::update(format!(
            "unsafe archive entry (backslash): {:?}",
            name
        )));
    }
    if name.starts_with('/') {
        return Err(ViseError::update(format!(
            "unsafe archive entry (absolute path): {:?}",
            name
        )));
    }
    let bytes = name.as_bytes();
    if bytes.len() >= 2 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':' {
        return Err(ViseError::update(format!(
            "unsafe archive entry (drive letter): {:?}",
            name
        )));
    }
    let mut parts = Vec::new();
    for part in name.split('/') {
        if part.is_empty() || part == "." {
            continue;
        }
        if part == ".." {
            return Err(ViseError::update(format!(
                "unsafe archive entry (path traversal): {:?}",
                name
            )));
        }
        if part.contains(':') {
            return Err(ViseError::update(format!(
                "unsafe archive entry (invalid character): {:?}",
                name
            )));
        }
        parts.push(part.to_string());
    }
    if parts.is_empty() {
        return Err(ViseError::update(format!(
            "unsafe archive entry (empty path): {:?}",
            name
        )));
    }
    Ok(parts)
}

pub(crate) fn is_zip_symlink(unix_mode: Option<u32>) -> bool {
    match unix_mode {
        Some(mode) => (mode & 0o170000) == 0o120000,
        None => false,
    }
}

pub(crate) fn parse_checksums_bytes(raw: &[u8]) -> ViseResult<Vec<(String, String)>> {
    let text = std::str::from_utf8(raw)
        .map_err(|e| ViseError::update(format!("SHA256SUMS.txt is not valid UTF-8: {}", e)))?;
    let text = text.strip_prefix('\u{FEFF}').unwrap_or(text);
    let mut checksums = Vec::new();
    for (idx, line) in text.lines().enumerate() {
        let line_no = idx + 1;
        if line.trim().is_empty() {
            continue;
        }
        let Some(caps) = CHECKSUM_LINE_RE.captures(line) else {
            return Err(ViseError::update(format!(
                "malformed SHA256SUMS.txt line {}: {:?}",
                line_no, line
            )));
        };
        let digest = caps[1].to_ascii_lowercase();
        let rel = caps[2].trim();
        let bytes = rel.as_bytes();
        let has_drive = bytes.len() >= 2 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':';
        if rel.is_empty()
            || rel.contains('\\')
            || rel.starts_with('/')
            || has_drive
            || rel.contains('\0')
        {
            return Err(ViseError::update(format!(
                "unsafe path in SHA256SUMS.txt: {:?}",
                rel
            )));
        }
        let parts: Vec<&str> = rel
            .split('/')
            .filter(|p| !p.is_empty() && *p != ".")
            .collect();
        if parts.is_empty() || parts.iter().any(|p| *p == ".." || p.contains(':')) {
            return Err(ViseError::update(format!(
                "unsafe path in SHA256SUMS.txt: {:?}",
                rel
            )));
        }
        checksums.push((digest, parts.join("/")));
    }
    if checksums.is_empty() {
        return Err(ViseError::update("SHA256SUMS.txt lists no files"));
    }
    Ok(checksums)
}

pub(crate) fn find_asset_checksum(asset_name: &str, checksums_raw: &[u8]) -> ViseResult<String> {
    let parsed = parse_checksums_bytes(checksums_raw)?;
    for (digest, path) in parsed {
        let base = path.rsplit('/').next().unwrap_or(&path);
        if base.eq_ignore_ascii_case(asset_name) {
            return Ok(digest);
        }
    }
    Err(ViseError::update(format!(
        "{} does not list {}",
        SHA256SUMS_NAME, asset_name
    )))
}

pub(crate) fn download_checksums_for_asset(
    sums_url: &str,
    asset_name: &str,
) -> ViseResult<String> {
    validate_release_url(sums_url, None)?;
    let client = http_client::build_client(30)?;
    let resp = client
        .get(sums_url)
        .header(reqwest::header::ACCEPT, "text/plain, application/octet-stream")
        .send()
        .map_err(|e| ViseError::update(format!("Failed to download {}: {}", SHA256SUMS_NAME, e)))?;
    if !resp.status().is_success() {
        return Err(ViseError::update(format!(
            "HTTP {} while downloading {}",
            resp.status().as_u16(),
            SHA256SUMS_NAME
        )));
    }
    let mut raw = Vec::new();
    resp.take(MAX_CHECKSUMS_BYTES + 1)
        .read_to_end(&mut raw)
        .map_err(|e| ViseError::update(format!("Failed to read {}: {}", SHA256SUMS_NAME, e)))?;
    if raw.len() as u64 > MAX_CHECKSUMS_BYTES {
        return Err(ViseError::update(format!(
            "{} exceeds {} byte safety limit.",
            SHA256SUMS_NAME, MAX_CHECKSUMS_BYTES
        )));
    }
    find_asset_checksum(asset_name, &raw)
}

pub(crate) fn safe_asset_filename(asset_name: &str, fallback_name: &str) -> String {
    let name = asset_name.trim();
    if name.is_empty()
        || name == "."
        || name == ".."
        || name.contains('/')
        || name.contains('\\')
        || name.contains('\0')
    {
        fallback_name.to_string()
    } else {
        name.to_string()
    }
}

/// Return updated `ViceHook.ini` bytes with `reload_key=145` under `[keys]`,
/// or `None` if `reload_key` is already explicitly configured in `[keys]`.
pub fn ensure_vicehook_ini_reload_key(raw: &[u8]) -> Option<Vec<u8>> {
    let text = String::from_utf8_lossy(raw);
    let newline = if text.contains("\r\n") { "\r\n" } else { "\n" };
    let lines: Vec<String> = text.lines().map(ToOwned::to_owned).collect();

    let mut in_keys = false;
    let mut keys_header_idx: Option<usize> = None;
    for (idx, line) in lines.iter().enumerate() {
        let stripped = line.trim();
        if stripped.starts_with('[') && stripped.ends_with(']') && stripped.len() >= 2 {
            let section = stripped[1..stripped.len() - 1].trim().to_ascii_lowercase();
            in_keys = section == "keys";
            if in_keys && keys_header_idx.is_none() {
                keys_header_idx = Some(idx);
            }
            continue;
        }
        if in_keys && RELOAD_KEY_RE.is_match(line) {
            return None;
        }
    }

    let mut out_lines = Vec::with_capacity(lines.len() + 3);
    if let Some(idx) = keys_header_idx {
        out_lines.extend_from_slice(&lines[..=idx]);
        out_lines.push("reload_key=145".to_string());
        out_lines.extend_from_slice(&lines[idx + 1..]);
    } else {
        out_lines.extend(lines);
        if let Some(last) = out_lines.last() {
            if !last.trim().is_empty() {
                out_lines.push(String::new());
            }
        }
        out_lines.push("[keys]".to_string());
        out_lines.push("reload_key=145".to_string());
    }

    let mut rendered = out_lines.join(newline);
    rendered.push_str(newline);
    Some(rendered.into_bytes())
}

struct ValidatedBundle {
    stage_dir: PathBuf,
    files: BTreeMap<String, PathBuf>,
    manifest: serde_json::Map<String, serde_json::Value>,
}

impl Drop for ValidatedBundle {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.stage_dir);
    }
}

fn parse_bundle_manifest(raw: &[u8]) -> ViseResult<serde_json::Map<String, serde_json::Value>> {
    let text = std::str::from_utf8(raw)
        .map_err(|e| ViseError::update(format!("vise-bundle.json is not valid UTF-8: {}", e)))?;
    let cleaned = text.strip_prefix('\u{FEFF}').unwrap_or(text);
    let data: serde_json::Value = serde_json::from_str(cleaned)
        .map_err(|e| ViseError::update(format!("invalid vise-bundle.json: {}", e)))?;
    let obj = data
        .as_object()
        .ok_or_else(|| ViseError::update("invalid vise-bundle.json: expected a JSON object"))?;
    let schema = obj.get("schema").and_then(|v| v.as_str()).unwrap_or("");
    if !is_accepted_bundle_schema(schema) {
        return Err(ViseError::update(format!(
            "unsupported vise-bundle.json schema: {:?}",
            schema
        )));
    }
    Ok(obj.clone())
}

fn inspect_and_stage_bundle_zip(zip_path: &Path, work_dir: &Path) -> ViseResult<ValidatedBundle> {
    let file = File::open(zip_path).map_err(|e| {
        ViseError::update(format!("downloaded asset is not readable: {}", e))
    })?;
    let mut archive = ZipArchive::new(file).map_err(|e| {
        ViseError::update(format!("downloaded asset is not a valid zip archive: {}", e))
    })?;

    if archive.len() > MAX_ARCHIVE_ENTRIES {
        return Err(ViseError::update(format!(
            "archive exceeds maximum allowed entry count ({})",
            MAX_ARCHIVE_ENTRIES
        )));
    }

    struct RawEntry {
        index: usize,
        name: String,
        parts: Vec<String>,
        is_dir: bool,
    }

    let mut parsed: Vec<RawEntry> = Vec::with_capacity(archive.len());
    for i in 0..archive.len() {
        let entry = archive.by_index(i).map_err(|e| {
            ViseError::update(format!("failed to read archive entry {}: {}", i, e))
        })?;
        let name = entry.name().to_string();
        let parts = validate_archive_entry_name(&name)?;
        if entry.is_symlink() || is_zip_symlink(entry.unix_mode()) {
            return Err(ViseError::update(format!(
                "unsafe archive entry (symlink): {:?}",
                name
            )));
        }
        let is_dir = entry.is_dir() || name.ends_with('/');
        parsed.push(RawEntry {
            index: i,
            name,
            parts,
            is_dir,
        });
    }

    let has_root_sums = parsed
        .iter()
        .any(|e| !e.is_dir && e.parts.len() == 1 && e.parts[0] == SHA256SUMS_NAME);
    let nested_tops: BTreeSet<String> = parsed
        .iter()
        .filter(|e| !e.is_dir && e.parts.len() == 2 && e.parts[1] == SHA256SUMS_NAME)
        .map(|e| e.parts[0].clone())
        .collect();

    let prefix_len: usize = if has_root_sums {
        0
    } else if nested_tops.len() == 1 {
        let top = nested_tops.iter().next().unwrap();
        for e in &parsed {
            if !e.is_dir && e.parts.first().map(String::as_str) != Some(top.as_str()) {
                return Err(ViseError::update(format!(
                    "unsafe archive layout: {:?} is outside top-level directory {:?}",
                    e.name, top
                )));
            }
        }
        1
    } else if nested_tops.len() > 1 {
        return Err(ViseError::update(
            "archive contains multiple top-level SHA256SUMS.txt files",
        ));
    } else {
        return Err(ViseError::update(
            "archive does not contain SHA256SUMS.txt",
        ));
    };

    let stage_base = work_dir.join("staging");
    fs::create_dir_all(&stage_base)?;
    let stage_dir = make_unique_subdir(&stage_base, "bundle")?;

    let result: ViseResult<ValidatedBundle> = (|| {
        let mut files: BTreeMap<String, PathBuf> = BTreeMap::new();
        let mut seen_lower: HashSet<String> = HashSet::new();
        let mut digests: HashMap<String, String> = HashMap::new();
        let mut total_uncompressed: u64 = 0;

        for e in &parsed {
            if e.is_dir {
                continue;
            }
            let logical = &e.parts[prefix_len..];
            if logical.is_empty() {
                return Err(ViseError::update(format!(
                    "unsafe archive entry: {:?}",
                    e.name
                )));
            }
            let rel = logical.join("/");
            let low = rel.to_ascii_lowercase();
            if !seen_lower.insert(low) {
                return Err(ViseError::update(format!(
                    "archive contains duplicate entry: {:?}",
                    rel
                )));
            }

            let mut zip_entry = archive.by_index(e.index).map_err(|err| {
                ViseError::update(format!("failed to read archive entry {:?}: {}", e.name, err))
            })?;

            let mut dest = stage_dir.clone();
            for seg in logical {
                dest.push(seg);
            }
            if let Some(parent) = dest.parent() {
                fs::create_dir_all(parent)?;
            }

            let mut out = File::create(&dest)?;
            let mut hasher = Sha256::new();
            let mut buf = [0u8; 64 * 1024];
            loop {
                let n = zip_entry.read(&mut buf).map_err(|err| {
                    ViseError::update(format!("failed to read archive entry {:?}: {}", e.name, err))
                })?;
                if n == 0 {
                    break;
                }
                total_uncompressed = total_uncompressed.saturating_add(n as u64);
                if total_uncompressed > MAX_UNCOMPRESSED_BYTES {
                    return Err(ViseError::update(format!(
                        "archive uncompressed size exceeds {} byte safety limit",
                        MAX_UNCOMPRESSED_BYTES
                    )));
                }
                out.write_all(&buf[..n])?;
                hasher.update(&buf[..n]);
            }
            out.flush()?;
            digests.insert(rel.clone(), hex::encode(hasher.finalize()));
            files.insert(rel, dest);
        }

        let sums_path = files
            .get(SHA256SUMS_NAME)
            .ok_or_else(|| ViseError::update("archive does not contain SHA256SUMS.txt"))?;
        let sums_raw = fs::read(sums_path)?;
        let checksums = parse_checksums_bytes(&sums_raw)?;

        for (expected, rel) in &checksums {
            let actual = digests.get(rel).ok_or_else(|| {
                ViseError::update(format!("SHA256SUMS.txt lists missing file: {}", rel))
            })?;
            if actual != expected {
                return Err(ViseError::update(format!(
                    "SHA-256 mismatch for {}",
                    rel
                )));
            }
        }

        let manifest_path = files.get(MANIFEST_FILE_NAME).ok_or_else(|| {
            ViseError::update(format!("archive is missing {}", MANIFEST_FILE_NAME))
        })?;
        let manifest_raw = fs::read(manifest_path)?;
        let manifest = parse_bundle_manifest(&manifest_raw)?;

        Ok(ValidatedBundle {
            stage_dir: stage_dir.clone(),
            files,
            manifest,
        })
    })();

    if result.is_err() {
        let _ = fs::remove_dir_all(&stage_dir);
    }
    result
}

// ---------------------------------------------------------------------------
// Classification, preservation & manifest helpers
// ---------------------------------------------------------------------------

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum PathClass {
    Preserve,
    SeedIfMissing,
    Script,
    Allow,
    Skip,
}

fn manifest_string_list(
    manifest: &serde_json::Map<String, serde_json::Value>,
    key: &str,
) -> Vec<String> {
    manifest
        .get(key)
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|v| v.as_str())
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .map(ToOwned::to_owned)
                .collect()
        })
        .unwrap_or_default()
}

fn normalize_rel(value: &str) -> String {
    let mut text = value.trim().replace('\\', "/");
    while let Some(stripped) = text.strip_prefix("./") {
        text = stripped.to_string();
    }
    let text = text.trim_matches('/');
    if text.is_empty() {
        return String::new();
    }
    let parts: Vec<&str> = text
        .split('/')
        .filter(|p| !p.is_empty() && *p != ".")
        .collect();
    if parts.is_empty() || parts.contains(&"..") {
        return String::new();
    }
    parts.join("/")
}

fn bundled_plugin_set(
    old_manifest: &serde_json::Map<String, serde_json::Value>,
    new_manifest: &serde_json::Map<String, serde_json::Value>,
) -> HashSet<String> {
    let mut result = HashSet::new();
    for manifest in [old_manifest, new_manifest] {
        for item in manifest_string_list(manifest, "bundled_plugins") {
            let rel = normalize_rel(&item);
            if rel.is_empty() {
                continue;
            }
            let low = rel.to_ascii_lowercase();
            if low.starts_with("plugins/") {
                result.insert(low);
            } else {
                result.insert(format!("plugins/{}", low));
            }
        }
    }
    result
}

fn preserved_paths_list(
    old_manifest: &serde_json::Map<String, serde_json::Value>,
    new_manifest: &serde_json::Map<String, serde_json::Value>,
) -> Vec<String> {
    let mut result = BTreeSet::new();
    for manifest in [old_manifest, new_manifest] {
        for item in manifest_string_list(manifest, "preserved_user_files") {
            let rel = normalize_rel(&item);
            if !rel.is_empty() {
                result.insert(rel.to_ascii_lowercase());
            }
        }
    }
    result.into_iter().collect()
}

fn compat_library_set(
    old_manifest: &serde_json::Map<String, serde_json::Value>,
    new_manifest: &serde_json::Map<String, serde_json::Value>,
) -> HashSet<String> {
    let mut result = HashSet::new();
    result.insert("vicehook.dll".to_string());
    for manifest in [old_manifest, new_manifest] {
        for item in manifest_string_list(manifest, "compat_libraries") {
            let rel = normalize_rel(&item);
            if !rel.is_empty() && !rel.contains('/') {
                result.insert(rel.to_ascii_lowercase());
            }
        }
    }
    result
}

/// Simple fnmatch-compatible matcher supporting `*`, `?`, and `[...]` classes.
fn glob_match(text: &str, pattern: &str) -> bool {
    let t: Vec<char> = text.chars().collect();
    let p: Vec<char> = pattern.chars().collect();
    glob_match_slice(&t, &p)
}

fn glob_match_slice(t: &[char], p: &[char]) -> bool {
    if p.is_empty() {
        return t.is_empty();
    }
    match p[0] {
        '*' => {
            // Collapse consecutive '*'
            let mut pi = 1;
            while pi < p.len() && p[pi] == '*' {
                pi += 1;
            }
            if pi == p.len() {
                return true;
            }
            for ti in 0..=t.len() {
                if glob_match_slice(&t[ti..], &p[pi..]) {
                    return true;
                }
            }
            false
        }
        '?' => !t.is_empty() && glob_match_slice(&t[1..], &p[1..]),
        '[' => {
            if t.is_empty() {
                return false;
            }
            if let Some(close_rel) = p[1..].iter().position(|&c| c == ']') {
                let close = close_rel + 1;
                let class = &p[1..close];
                if class.is_empty() {
                    return t[0] == '[' && glob_match_slice(&t[1..], &p[1..]);
                }
                let (negated, chars) = if class[0] == '!' || class[0] == '^' {
                    (true, &class[1..])
                } else {
                    (false, class)
                };
                let ch = t[0];
                let mut matched = false;
                let mut idx = 0;
                while idx < chars.len() {
                    if idx + 2 < chars.len() && chars[idx + 1] == '-' {
                        if ch >= chars[idx] && ch <= chars[idx + 2] {
                            matched = true;
                        }
                        idx += 3;
                    } else {
                        if ch == chars[idx] {
                            matched = true;
                        }
                        idx += 1;
                    }
                }
                if negated {
                    matched = !matched;
                }
                matched && glob_match_slice(&t[1..], &p[close + 1..])
            } else {
                t[0] == '[' && glob_match_slice(&t[1..], &p[1..])
            }
        }
        c => !t.is_empty() && t[0] == c && glob_match_slice(&t[1..], &p[1..]),
    }
}

fn classify_archive_path(
    rel: &str,
    bundled_plugins: &HashSet<String>,
    preserved_paths: &[String],
    compat_libraries: &HashSet<String>,
) -> PathClass {
    let low = rel.to_ascii_lowercase();
    let parts: Vec<&str> = low.split('/').collect();
    let name = *parts.last().unwrap_or(&"");

    if low == "vise.ini" || low == "vicehook.ini" {
        return PathClass::SeedIfMissing;
    }
    if parts.len() == 3
        && parts[0] == "plugins"
        && parts[1] == "locales"
        && name.ends_with(".json")
    {
        return PathClass::Allow;
    }
    for entry in preserved_paths {
        if low == *entry || low.starts_with(&format!("{}/", entry)) {
            return PathClass::Preserve;
        }
        if (entry.contains('*') || entry.contains('?') || entry.contains('['))
            && (glob_match(&low, entry) || glob_match(name, entry))
        {
            return PathClass::Preserve;
        }
    }
    if matches!(parts[0], "mods" | "packages" | "data" | "saves") {
        return PathClass::Preserve;
    }
    if low == "plugins/vise-menu-settings.json" || low == "plugins/vise-mnk.ini" {
        return PathClass::Preserve;
    }
    if low == "sdl3.dll" || name.ends_with(".toml") || name.ends_with(".exe") {
        return PathClass::Preserve;
    }
    if parts[0] == "plugins" {
        return if bundled_plugins.contains(&low) {
            PathClass::Allow
        } else {
            PathClass::Preserve
        };
    }
    if parts[0] == "scripts" {
        if parts.len() >= 2 && parts[1] == "lib" {
            return PathClass::Allow;
        }
        return PathClass::Script;
    }
    if matches!(parts[0], "profiles" | "tools" | "docs" | "licenses") {
        return PathClass::Allow;
    }
    if ALLOWED_ROOT_FILES.contains(&low.as_str()) || compat_libraries.contains(&low) {
        return PathClass::Allow;
    }
    if parts.len() == 1 && parts[0].starts_with("readme") {
        return PathClass::Allow;
    }
    PathClass::Skip
}

fn walk_relative_files(dir: &Path) -> Vec<String> {
    if !dir.is_dir() || is_reparse_path(dir) {
        return Vec::new();
    }
    let mut files = Vec::new();
    let mut iter = WalkDir::new(dir).follow_links(false).into_iter();
    while let Some(entry_res) = iter.next() {
        let Ok(entry) = entry_res else {
            continue;
        };
        let p = entry.path();
        if p == dir {
            continue;
        }
        if is_reparse_path(p) {
            if entry.file_type().is_dir() {
                iter.skip_current_dir();
            }
            continue;
        }
        if entry.file_type().is_file() {
            if let Ok(rel) = p.strip_prefix(dir) {
                let posix = rel.to_string_lossy().replace('\\', "/");
                files.push(posix);
            }
        }
    }
    files.sort_by_key(|s| s.to_ascii_lowercase());
    files
}

fn collect_existing_preserved(
    runner_dir: &Path,
    bundled_plugins: &HashSet<String>,
    preserved_paths: &[String],
    runner_exe: Option<&Path>,
) -> BTreeSet<String> {
    let mut result = BTreeSet::new();
    for rel in [
        "vise.ini",
        "plugins/vise-menu-settings.json",
        "plugins/vise-mnk.ini",
        "SDL3.dll",
    ] {
        if runner_dir.join(rel).is_file() {
            result.insert(rel.to_string());
        }
    }
    if let Some(exe) = runner_exe {
        if let (Ok(canon_exe), Ok(canon_dir)) = (fs::canonicalize(exe), fs::canonicalize(runner_dir))
        {
            if let Ok(rel) = canon_exe.strip_prefix(&canon_dir) {
                result.insert(rel.to_string_lossy().replace('\\', "/"));
            }
        } else if let Ok(rel) = exe.strip_prefix(runner_dir) {
            result.insert(rel.to_string_lossy().replace('\\', "/"));
        }
    }
    for entry in preserved_paths {
        let p = runner_dir.join(entry);
        if p.is_file() {
            result.insert(entry.clone());
        } else if p.is_dir() {
            for rel in walk_relative_files(&p) {
                result.insert(format!("{}/{}", entry, rel));
            }
        }
    }
    for top in ["mods", "packages", "scripts", "data", "saves"] {
        let d = runner_dir.join(top);
        if d.is_dir() {
            for rel in walk_relative_files(&d) {
                result.insert(format!("{}/{}", top, rel));
            }
        }
    }
    let plugins_dir = runner_dir.join("plugins");
    if plugins_dir.is_dir() {
        for rel in walk_relative_files(&plugins_dir) {
            let logical = format!("plugins/{}", rel);
            let low = logical.to_ascii_lowercase();
            if low == "plugins/vise-menu-settings.json"
                || low == "plugins/vise-mnk.ini"
                || !bundled_plugins.contains(&low)
            {
                result.insert(logical);
            }
        }
    }
    if let Ok(entries) = fs::read_dir(runner_dir) {
        for entry in entries.flatten() {
            let p = entry.path();
            if p.is_file() {
                if let Some(name) = entry.file_name().to_str() {
                    if name.to_ascii_lowercase().ends_with(".toml") {
                        result.insert(name.to_string());
                    }
                }
            }
        }
    }
    result
}

fn read_installed_bundle_local(runner_dir: &Path) -> InstalledBundle {
    let mut bundle = InstalledBundle::default();
    let enabled_proxy = runner_dir.join(PROXY_ENABLED_NAME).is_file();
    bundle.enabled = enabled_proxy;
    bundle.has_ini = runner_dir.join("vise.ini").is_file();
    bundle.has_log = runner_dir.join("vise.log").is_file();

    let manifest_path = runner_dir.join(MANIFEST_FILE_NAME);
    if !manifest_path.is_file() || is_reparse_path(&manifest_path) {
        return bundle;
    }
    match fs::read_to_string(&manifest_path) {
        Ok(raw) => {
            let cleaned = raw.trim_start_matches('\u{FEFF}');
            match serde_json::from_str::<serde_json::Value>(cleaned) {
                Ok(val) => {
                    if let Some(obj) = val.as_object() {
                        bundle.version = obj
                            .get("version")
                            .and_then(|v| v.as_str())
                            .map(|s| s.trim().to_string())
                            .filter(|s| !s.is_empty());
                        bundle.abi = obj
                            .get("abi")
                            .and_then(|v| v.as_str())
                            .map(|s| s.trim().to_string())
                            .filter(|s| !s.is_empty());
                        bundle.target_build = obj
                            .get("target_build")
                            .and_then(|v| v.as_str())
                            .map(|s| s.trim().to_string())
                            .filter(|s| !s.is_empty());
                        bundle.platform = obj
                            .get("platform")
                            .and_then(|v| v.as_str())
                            .map(|s| s.trim().to_string())
                            .filter(|s| !s.is_empty());
                        bundle.manifest = val;
                    } else {
                        bundle.error = Some("vise-bundle.json is not a JSON object".to_string());
                    }
                }
                Err(e) => {
                    bundle.error = Some(format!("Failed to parse vise-bundle.json: {}", e));
                }
            }
        }
        Err(e) => {
            bundle.error = Some(format!("Failed to read vise-bundle.json: {}", e));
        }
    }
    bundle
}

// ---------------------------------------------------------------------------
// Existing mods summary (read-only inventory for UpdateResult)
// ---------------------------------------------------------------------------

fn format_existing_summary(s: &ExistingModsSummary) -> String {
    let items = [
        (s.models, "model", "models"),
        (s.textures, "texture", "textures"),
        (s.anims, "animation", "animations"),
        (s.stream, "stream asset", "stream assets"),
        (s.packages, "package", "packages"),
        (s.overrides, "VFS override", "VFS overrides"),
        (s.patches, "XML patch", "XML patches"),
        (s.user_plugins, "user plugin", "user plugins"),
        (s.scripts, "script", "scripts"),
    ];
    let parts: Vec<String> = items
        .iter()
        .filter(|(n, _, _)| *n > 0)
        .map(|(n, sing, plur)| format!("{} {}", n, if *n == 1 { sing } else { plur }))
        .collect();
    parts.join(", ")
}

// ---------------------------------------------------------------------------
// Backup, directory tracking, legacy mod migration & atomic rollback
// ---------------------------------------------------------------------------

fn sanitize_slug(raw: &str) -> String {
    let cleaned = UNSAFE_COMPONENT_RE.replace_all(raw, "-");
    let trimmed = cleaned.trim_matches('-');
    if trimmed.is_empty() {
        "install".to_string()
    } else {
        trimmed.to_string()
    }
}

fn make_unique_subdir(base: &Path, slug: &str) -> ViseResult<PathBuf> {
    fs::create_dir_all(base)?;
    let safe_slug = sanitize_slug(slug);
    let stamp = Utc::now().format("%Y%m%dT%H%M%SZ").to_string();
    let mut candidate = base.join(format!("{}-{}", safe_slug, stamp));
    let mut counter = 2usize;
    while candidate.exists() {
        candidate = base.join(format!("{}-{}-{}", safe_slug, stamp, counter));
        counter += 1;
    }
    fs::create_dir(&candidate)?;
    Ok(candidate)
}

fn make_backup_dir(work_dir: &Path, install_id: &str) -> ViseResult<PathBuf> {
    make_unique_subdir(&work_dir.join("backups"), install_id)
}

fn ensure_dirs_tracked(dir: &Path, root: &Path, created: &mut Vec<PathBuf>) -> std::io::Result<()> {
    let mut missing = Vec::new();
    let mut current = dir.to_path_buf();
    loop {
        if current.exists() {
            break;
        }
        missing.push(current.clone());
        if current == root {
            break;
        }
        match current.parent() {
            Some(parent) if parent != current => current = parent.to_path_buf(),
            _ => break,
        }
    }
    for path in missing.into_iter().rev() {
        fs::create_dir(&path)?;
        created.push(path);
    }
    Ok(())
}

fn unique_park_dest(park_root: &Path, name: &str) -> PathBuf {
    let candidate = park_root.join(name);
    if !candidate.exists() && !is_reparse_path(&candidate) {
        return candidate;
    }
    let stamp = Utc::now().format("%Y%m%d-%H%M%S").to_string();
    let mut candidate = park_root.join(format!("{}.{}", name, stamp));
    let mut counter = 2usize;
    while candidate.exists() || is_reparse_path(&candidate) {
        candidate = park_root.join(format!("{}.{}-{}", name, stamp, counter));
        counter += 1;
    }
    candidate
}

fn move_path_any(src: &Path, dst: &Path) -> std::io::Result<()> {
    if fs::rename(src, dst).is_ok() {
        return Ok(());
    }
    // Cross-volume fallback: copy then delete.
    if src.is_dir() {
        copy_dir_recursive(src, dst)?;
        fs::remove_dir_all(src)?;
    } else {
        fs::copy(src, dst)?;
        fs::remove_file(src)?;
    }
    Ok(())
}

fn copy_dir_recursive(src: &Path, dst: &Path) -> std::io::Result<()> {
    fs::create_dir_all(dst)?;
    for entry in fs::read_dir(src)? {
        let entry = entry?;
        let sp = entry.path();
        if is_reparse_path(&sp) {
            continue;
        }
        let dp = dst.join(entry.file_name());
        if sp.is_dir() {
            copy_dir_recursive(&sp, &dp)?;
        } else if sp.is_file() {
            fs::copy(&sp, &dp)?;
        }
    }
    Ok(())
}

fn prepare_existing_mods_for_vise(
    runner_dir: &Path,
    has_vise_vicehook: bool,
    created_dirs: &mut Vec<PathBuf>,
    moved_existing: &mut Vec<(PathBuf, PathBuf)>,
    log: &mut dyn FnMut(String),
) -> std::io::Result<(Vec<String>, Vec<String>)> {
    let mut migrated = Vec::new();
    let mut parked = Vec::new();
    let mods_dir = runner_dir.join("mods");
    if !mods_dir.is_dir() || is_reparse_path(&mods_dir) {
        return Ok((migrated, parked));
    }

    let park_root = runner_dir.join(EXTERNAL_DISABLED_DIR);
    if park_root.exists() && (is_reparse_path(&park_root) || !park_root.is_dir()) {
        return Ok((migrated, parked));
    }

    let mut move_tracked = |src: &Path, dst: &Path| -> std::io::Result<()> {
        if is_reparse_path(src) || is_reparse_path(dst) {
            return Ok(());
        }
        if let Some(parent) = dst.parent() {
            ensure_dirs_tracked(parent, runner_dir, created_dirs)?;
        }
        move_path_any(src, dst)?;
        moved_existing.push((src.to_path_buf(), dst.to_path_buf()));
        Ok(())
    };

    // 1. Park conflicting bundled VIctory-Bogdy Menu payload if present.
    let bogdy_asi = mods_dir.join("BogdyMenu.asi");
    let bogdy_vh = mods_dir.join("ViceHook.dll");
    let bogdy_marker = mods_dir.join(BOGDY_LAUNCHER_MARKER);
    let has_bogdy_conflict = (bogdy_asi.is_file()
        && !is_reparse_path(&bogdy_asi)
        && bogdy_vh.is_file()
        && !is_reparse_path(&bogdy_vh))
        || (bogdy_marker.is_file() && !is_reparse_path(&bogdy_marker));

    if has_bogdy_conflict {
        for name in [
            "ViceHook.dll",
            "BogdyMenu.asi",
            "BogdyMenu",
            BOGDY_LAUNCHER_MARKER,
        ] {
            let src = mods_dir.join(name);
            if !src.exists() || is_reparse_path(&src) {
                continue;
            }
            if name == BOGDY_LAUNCHER_MARKER && !src.is_file() {
                continue;
            }
            let dst = unique_park_dest(&park_root, name);
            move_tracked(&src, &dst)?;
            let rel_dst = dst
                .strip_prefix(runner_dir)
                .unwrap_or(&dst)
                .to_string_lossy()
                .replace('\\', "/");
            parked.push(format!("mods/{} -> {}", name, rel_dst));
            log(format!(
                "Parked conflicting bundled Bogdy file mods/{} -> {}",
                name, rel_dst
            ));
        }
        if !parked.is_empty() {
            log("Reminder: toggle OFF \"Bogdy Menu\" in VIctory-Bogdy Launcher so it does not re-copy mods/ViceHook.dll.".to_string());
        }
    }

    // 2. Migrate existing third-party mods/*.asi -> plugins/ (with companion config folders).
    let mut entries: Vec<PathBuf> = match fs::read_dir(&mods_dir) {
        Ok(rd) => rd.flatten().map(|e| e.path()).collect(),
        Err(_) => Vec::new(),
    };
    entries.sort_by_key(|p| {
        p.file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .to_ascii_lowercase()
    });

    let plugins_dir = runner_dir.join("plugins");
    for entry in entries {
        if is_reparse_path(&entry) || !entry.is_file() {
            continue;
        }
        let Some(file_name) = entry.file_name().and_then(|s| s.to_str()).map(ToOwned::to_owned)
        else {
            continue;
        };
        let low = file_name.to_ascii_lowercase();
        if !low.ends_with(".asi") || low == "bogdymenu.asi" || low.starts_with("vise-") {
            continue;
        }

        let dest_asi = plugins_dir.join(&file_name);
        if dest_asi.exists() || is_reparse_path(&dest_asi) {
            let dst_park = unique_park_dest(&park_root, &file_name);
            move_tracked(&entry, &dst_park)?;
            let rel_dst = dst_park
                .strip_prefix(runner_dir)
                .unwrap_or(&dst_park)
                .to_string_lossy()
                .replace('\\', "/");
            parked.push(format!("mods/{} -> {}", file_name, rel_dst));
            log(format!(
                "Kept existing plugins/{}; parked duplicate mods/{} -> {}",
                file_name, file_name, rel_dst
            ));
        } else {
            move_tracked(&entry, &dest_asi)?;
            migrated.push(format!("mods/{} -> plugins/{}", file_name, file_name));
            log(format!(
                "Migrated existing mod mods/{} -> plugins/{}",
                file_name, file_name
            ));
        }

        // Move/merge matching companion folder (e.g. mods/Kerosene/ -> plugins/Kerosene/)
        if let Some(stem) = entry.file_stem().and_then(|s| s.to_str()).map(ToOwned::to_owned) {
            if !RESERVED_MODS_DATA_DIRS.contains(&stem.to_ascii_lowercase().as_str()) {
                let src_data = mods_dir.join(&stem);
                if src_data.is_dir() && !is_reparse_path(&src_data) {
                    let dst_data = plugins_dir.join(&stem);
                    if !dst_data.exists() && !is_reparse_path(&dst_data) {
                        move_tracked(&src_data, &dst_data)?;
                        migrated.push(format!("mods/{}/ -> plugins/{}/", stem, stem));
                        log(format!(
                            "Migrated mod data folder mods/{}/ -> plugins/{}/",
                            stem, stem
                        ));
                    } else if dst_data.is_dir() && !is_reparse_path(&dst_data) {
                        let mut merged = 0usize;
                        for rel in walk_relative_files(&src_data) {
                            let sf = src_data.join(&rel);
                            let df = dst_data.join(&rel);
                            if sf.is_file()
                                && !is_reparse_path(&sf)
                                && !df.exists()
                                && !is_reparse_path(&df)
                            {
                                move_tracked(&sf, &df)?;
                                merged += 1;
                            }
                        }
                        if merged > 0 {
                            migrated.push(format!(
                                "mods/{}/ -> plugins/{}/ ({} file(s))",
                                stem, stem, merged
                            ));
                            log(format!(
                                "Merged {} file(s) from mods/{}/ into plugins/{}/",
                                merged, stem, stem
                            ));
                        }
                    }
                }
            }
        }
    }

    // 3. Park standalone conflicting mods/ViceHook.dll when VISE provides ViceHook.dll bridge.
    let standalone_vh = mods_dir.join("ViceHook.dll");
    if has_vise_vicehook && standalone_vh.is_file() && !is_reparse_path(&standalone_vh) {
        let dst_park = unique_park_dest(&park_root, "ViceHook.dll");
        move_tracked(&standalone_vh, &dst_park)?;
        let rel_dst = dst_park
            .strip_prefix(runner_dir)
            .unwrap_or(&dst_park)
            .to_string_lossy()
            .replace('\\', "/");
        parked.push(format!("mods/ViceHook.dll -> {}", rel_dst));
        log(format!(
            "Parked standalone mods/ViceHook.dll -> {} (VISE's ViceHook.dll bridge serves plugins/)",
            rel_dst
        ));
    }

    Ok((migrated, parked))
}

fn rollback_update(
    replaced: &[(PathBuf, Option<PathBuf>)],
    stage_paths: &[PathBuf],
    created_dirs: &[PathBuf],
    moved_existing: &[(PathBuf, PathBuf)],
    log: &mut dyn FnMut(String),
) {
    for (dest, backup) in replaced.iter().rev() {
        if let Some(bak) = backup {
            if let Some(parent) = dest.parent() {
                let _ = fs::create_dir_all(parent);
            }
            if let Err(e) = fs::copy(bak, dest) {
                log(format!(
                    "Rollback warning: could not restore {}: {}",
                    dest.display(),
                    e
                ));
            }
        } else if dest.exists() || is_reparse_path(dest) {
            if let Err(e) = fs::remove_file(dest) {
                log(format!(
                    "Rollback warning: could not remove {}: {}",
                    dest.display(),
                    e
                ));
            }
        }
    }
    for stage in stage_paths {
        if stage.exists() || is_reparse_path(stage) {
            let _ = fs::remove_file(stage);
        }
    }
    for (src, dst) in moved_existing.iter().rev() {
        if (dst.exists() || is_reparse_path(dst)) && !src.exists() && !is_reparse_path(src) {
            if let Some(parent) = src.parent() {
                let _ = fs::create_dir_all(parent);
            }
            if let Err(e) = move_path_any(dst, src) {
                log(format!(
                    "Rollback warning: could not restore moved mod {}: {}",
                    src.display(),
                    e
                ));
            }
        }
    }
    for dir in created_dirs.iter().rev() {
        let _ = fs::remove_dir(dir);
    }
}

fn atomic_replace_file(stage: &Path, dest: &Path) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        // Clear read-only attribute on destination if present so MoveFileExW succeeds cleanly.
        if let Ok(meta) = fs::metadata(dest) {
            let mut perms = meta.permissions();
            if perms.readonly() {
                perms.set_readonly(false);
                let _ = fs::set_permissions(dest, perms);
            }
        }
    }
    fs::rename(stage, dest)
}

fn unique_stage_suffix(counter: usize) -> String {
    let ts = Utc::now().timestamp_nanos_opt().unwrap_or(0);
    format!("{:x}-{:x}", std::process::id(), (ts as u64) ^ (counter as u64))
}

// ---------------------------------------------------------------------------
// perform_update & offline-testable core
// ---------------------------------------------------------------------------

/// Download, SHA-256 verify, back up, and atomically apply a VISE release bundle.
pub fn perform_update(
    install: &RunnerInstall,
    release: &ReleaseInfo,
    work_dir: &Path,
    force: bool,
    progress_cb: Option<&dyn Fn(&str)>,
) -> ViseResult<UpdateResult> {
    let emit = |msg: &str| {
        if let Some(cb) = progress_cb {
            cb(msg);
        }
    };

    if let Some(host) = is_script_hook_app_root(&install.runner_dir) {
        let msg = script_hook_guidance(host);
        emit(&format!("Update failed: {}", msg));
        return Err(ViseError::update(msg));
    }

    let hook_host = is_script_hook_install(install);

    if !install.runner_dir.is_dir() {
        if hook_host.is_some()
            && install
                .launcher_dir
                .as_deref()
                .is_some_and(Path::is_dir)
        {
            fs::create_dir_all(&install.runner_dir).map_err(|e| {
                let msg = format!(
                    "Failed to create script-hook folder {}: {}",
                    install.runner_dir.display(),
                    e
                );
                emit(&format!("Update failed: {}", msg));
                ViseError::update(msg)
            })?;
        } else {
            let msg = format!(
                "Runner directory does not exist: {}",
                install.runner_dir.display()
            );
            emit(&format!("Update failed: {}", msg));
            return Err(ViseError::update(msg));
        }
    }

    let mut running = find_running_runner_processes(&install.runner_dir);
    if running.is_empty() {
        if let Some(ref ld) = install.launcher_dir {
            if hook_host.is_some() {
                running = find_running_runner_processes(ld);
            }
        }
    }
    if !running.is_empty() {
        let msg = format!(
            "Close running runner process ({}) before updating VISE.",
            running.join(", ")
        );
        emit(&format!("Update failed: {}", msg));
        return Err(ViseError::update(msg));
    }

    let old_bundle = read_installed_bundle_local(&install.runner_dir);
    let plan = plan_update(install, &old_bundle, release);
    if !plan.needs_update && !force {
        let mut log = Vec::new();
        log.push(plan.reason.clone());
        emit(&plan.reason);
        return Ok(UpdateResult {
            ok: true,
            updated: false,
            from_version: plan.current_version,
            to_version: Some(release.version.clone()),
            existing_summary: summarize_existing_mods(&install.runner_dir),
            log,
            ..Default::default()
        });
    }

    let (target_asset_name, target_asset_url, fallback_name) = if let Some(host) = hook_host {
        let kurl = release
            .kelvaroq_asset_url
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .ok_or_else(|| {
                let msg = format!(
                    "Release {} does not include a VISE-Kelvaroq bundle for {}.",
                    release.version, host
                );
                emit(&format!("Update failed: {}", msg));
                ViseError::update(msg)
            })?;
        let fallback = format!("VISE-Kelvaroq-{}-windows-x64.zip", release.version);
        let kname = release
            .kelvaroq_asset_name
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .unwrap_or(&fallback)
            .to_string();
        (kname, kurl.to_string(), fallback)
    } else {
        (
            release.asset_name.clone(),
            release.asset_url.clone(),
            format!("VISE-Runner-Bundle-{}-windows-x64.zip", release.version),
        )
    };

    validate_release_url(&target_asset_url, None)?;

    let expected_sha256: Option<String> = match release
        .sha256_url
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
    {
        Some(sums_url) => {
            emit("Fetching SHA256SUMS.txt for release verification...");
            Some(download_checksums_for_asset(sums_url, &target_asset_name)?)
        }
        None => None,
    };

    let downloads_dir = work_dir.join("downloads");
    fs::create_dir_all(&downloads_dir)?;
    let asset_filename = safe_asset_filename(&target_asset_name, &fallback_name);
    let zip_path = downloads_dir.join(&asset_filename);

    emit(&format!("Downloading {}...", asset_filename));
    http_client::download_to_file_verified(
        &target_asset_url,
        &zip_path,
        expected_sha256.as_deref(),
        MAX_BUNDLE_BYTES,
        120,
    )
    .map_err(|e| {
        let msg = format!("Failed to download release asset: {}", e);
        emit(&format!("Update failed: {}", msg));
        ViseError::update(msg)
    })?;

    perform_update_from_zip_inner(
        install,
        release,
        &zip_path,
        work_dir,
        force,
        progress_cb,
        &find_running_runner_processes,
        &mut atomic_replace_file,
    )
}

/// Apply an already-downloaded local bundle ZIP atomically (used by `perform_update` and offline tests).
pub fn perform_update_from_zip(
    install: &RunnerInstall,
    release: &ReleaseInfo,
    zip_path: &Path,
    work_dir: &Path,
    force: bool,
    progress_cb: Option<&dyn Fn(&str)>,
) -> ViseResult<UpdateResult> {
    perform_update_from_zip_inner(
        install,
        release,
        zip_path,
        work_dir,
        force,
        progress_cb,
        &find_running_runner_processes,
        &mut atomic_replace_file,
    )
}

#[allow(clippy::too_many_arguments)]
fn perform_update_from_zip_inner(
    install: &RunnerInstall,
    release: &ReleaseInfo,
    zip_path: &Path,
    work_dir: &Path,
    force: bool,
    progress_cb: Option<&dyn Fn(&str)>,
    running_fn: &dyn Fn(&Path) -> Vec<String>,
    replace_fn: &mut dyn FnMut(&Path, &Path) -> std::io::Result<()>,
) -> ViseResult<UpdateResult> {
    let mut result = UpdateResult {
        from_version: None,
        to_version: Some(release.version.clone()),
        downloaded_asset: Some(zip_path.to_path_buf()),
        ..Default::default()
    };

    let mut log = |msg: String| {
        if let Some(cb) = progress_cb {
            cb(&msg);
        }
        result.log.push(msg);
    };

    let runner_dir = &install.runner_dir;
    if let Some(host) = is_script_hook_app_root(runner_dir) {
        let msg = script_hook_guidance(host);
        log(format!("Update failed: {}", msg));
        return Err(ViseError::update(msg));
    }

    let hook_host = is_script_hook_install(install);
    let hook_mode = hook_host.is_some();

    if !runner_dir.is_dir() {
        if hook_mode
            && install
                .launcher_dir
                .as_deref()
                .is_some_and(Path::is_dir)
        {
            fs::create_dir_all(runner_dir).map_err(|e| {
                let msg = format!(
                    "Failed to create script-hook folder {}: {}",
                    runner_dir.display(),
                    e
                );
                log(format!("Update failed: {}", msg));
                ViseError::update(msg)
            })?;
        } else {
            let msg = format!("Runner directory does not exist: {}", runner_dir.display());
            log(format!("Update failed: {}", msg));
            return Err(ViseError::update(msg));
        }
    }

    let mut running = running_fn(runner_dir);
    if running.is_empty() && hook_mode {
        if let Some(ref ld) = install.launcher_dir {
            running = running_fn(ld);
        }
    }
    if !running.is_empty() {
        let msg = format!(
            "Close running runner process ({}) before updating VISE.",
            running.join(", ")
        );
        log(format!("Update failed: {}", msg));
        return Err(ViseError::update(msg));
    }

    let old_bundle = read_installed_bundle_local(runner_dir);
    let plan = plan_update(install, &old_bundle, release);
    result.from_version = plan.current_version.clone();

    if !plan.needs_update && !force {
        log(plan.reason.clone());
        result.ok = true;
        result.updated = false;
        result.existing_summary = summarize_existing_mods(runner_dir);
        return Ok(result);
    }

    log(format!(
        "Preparing update to VISE {} in {}",
        release.version,
        runner_dir.display()
    ));
    log("Verifying archive entries and SHA256SUMS.txt".to_string());

    let bundle = inspect_and_stage_bundle_zip(zip_path, work_dir).map_err(|e| {
        log(format!("Update failed: {}", e));
        e
    })?;

    if hook_mode {
        let has_hook_in_zip = bundle
            .files
            .keys()
            .any(|k| k.eq_ignore_ascii_case(KELVAROQ_HOOK_NAME));
        if !has_hook_in_zip {
            let msg = format!(
                "Archive is missing {} required for {} script-hook installs.",
                KELVAROQ_HOOK_NAME,
                hook_host.unwrap_or("Kelvaroq / Coroq")
            );
            log(format!("Update failed: {}", msg));
            return Err(ViseError::update(msg));
        }
    }

    let empty_map = serde_json::Map::new();
    let old_manifest = old_bundle.manifest.as_object().unwrap_or(&empty_map);
    let bundled_plugins = bundled_plugin_set(old_manifest, &bundle.manifest);
    let compat_libraries = compat_library_set(old_manifest, &bundle.manifest);
    let preserved_paths = preserved_paths_list(old_manifest, &bundle.manifest);

    let is_fresh_install = !runner_dir.join(MANIFEST_FILE_NAME).is_file()
        && !runner_dir.join("vise_core.dll").is_file();

    let proxy_disabled = !hook_mode
        && runner_dir.join(PROXY_DISABLED_NAME).is_file()
        && !runner_dir.join(PROXY_ENABLED_NAME).is_file();
    let proxy_target = if proxy_disabled {
        PROXY_DISABLED_NAME
    } else {
        PROXY_ENABLED_NAME
    };
    if proxy_disabled {
        log("VISE proxy is disabled; updating xinput1_4.dll.off in place".to_string());
    }

    let mut preserved = collect_existing_preserved(
        runner_dir,
        &bundled_plugins,
        &preserved_paths,
        install.runner_exe.as_deref(),
    );

    let mut pending: Vec<(String, Vec<u8>)> = Vec::new();
    let mut targets_seen: HashMap<String, Vec<u8>> = HashMap::new();

    // Preserve a runner's original non-VISE xinput1_4.dll on fresh proxy install (never in script-hook mode).
    let orig_proxy_path = runner_dir.join(PROXY_ENABLED_NAME);
    let bak_proxy_path = runner_dir.join(PRE_VISE_PROXY_BACKUP_NAME);
    if !hook_mode && is_fresh_install && orig_proxy_path.is_file() && !bak_proxy_path.exists() {
        let orig_bytes = fs::read(&orig_proxy_path)?;
        pending.push((PRE_VISE_PROXY_BACKUP_NAME.to_string(), orig_bytes.clone()));
        targets_seen.insert(PRE_VISE_PROXY_BACKUP_NAME.to_string(), orig_bytes);
        log(format!(
            "Saving pre-existing {} to {}",
            PROXY_ENABLED_NAME, PRE_VISE_PROXY_BACKUP_NAME
        ));
    }

    let mut archive_rels: Vec<String> = bundle.files.keys().cloned().collect();
    archive_rels.sort_by_key(|s| s.to_ascii_lowercase());

    for rel in archive_rels {
        let staged_path = &bundle.files[&rel];
        let content = fs::read(staged_path)?;
        let low = rel.to_ascii_lowercase();
        if hook_mode && (low == PROXY_ENABLED_NAME || low == PROXY_DISABLED_NAME) {
            log(format!("Skipped {} in script-hook mode", rel));
            continue;
        }
        let classification =
            classify_archive_path(&rel, &bundled_plugins, &preserved_paths, &compat_libraries);

        match classification {
            PathClass::Preserve => {
                preserved.insert(rel.clone());
                log(format!("Preserved {}", rel));
                continue;
            }
            PathClass::SeedIfMissing => {
                if runner_dir.join(&rel).exists() {
                    preserved.insert(rel.clone());
                    log(format!("Preserved {}", rel));
                    continue;
                }
                log(format!("Seeding default {} on fresh install", rel));
            }
            PathClass::Script => {
                let rest = if low.starts_with("scripts/") {
                    &rel["scripts/".len()..]
                } else {
                    rel.as_str()
                };
                let disabled_rel = format!("scripts/.disabled/{}", rest);
                if runner_dir.join(&rel).exists() || runner_dir.join(&disabled_rel).exists() {
                    preserved.insert(rel.clone());
                    log(format!("Preserved user script {}", rel));
                    continue;
                }
            }
            PathClass::Skip => {
                log(format!("Skipped non-runtime archive entry {}", rel));
                continue;
            }
            PathClass::Allow => {}
        }

        let mut target = rel.clone();
        if low == PROXY_ENABLED_NAME {
            target = proxy_target.to_string();
        } else if classification == PathClass::Allow
            && low.starts_with("plugins/")
            && bundled_plugins.contains(&low)
        {
            let rest = &rel["plugins/".len()..];
            let active = runner_dir.join(&rel);
            let disabled = runner_dir.join("plugins").join(".disabled").join(rest);
            if !active.exists() && disabled.exists() {
                target = format!("plugins/.disabled/{}", rest);
                log(format!(
                    "Keeping {} disabled; updating plugins/.disabled/{}",
                    rel, rest
                ));
            }
        }

        if let Some(existing_bytes) = targets_seen.get(&target) {
            if existing_bytes != &content {
                let msg = format!("archive contains conflicting entries for {}", target);
                log(format!("Update failed: {}", msg));
                return Err(ViseError::update(msg));
            }
            continue;
        }
        targets_seen.insert(target.clone(), content.clone());

        let destination = runner_dir.join(&target);
        if destination.exists() && !destination.is_file() {
            let msg = format!("cannot replace non-file destination: {}", target);
            log(format!("Update failed: {}", msg));
            return Err(ViseError::update(msg));
        }
        if destination.is_file() {
            if let Ok(existing) = fs::read(&destination) {
                if existing == content {
                    log(format!("Unchanged: {}", target));
                    continue;
                }
            }
        }
        pending.push((target, content));
    }

    // Ensure installs with ViceHook.dll get a ViceHook.ini with reload_key=145 (Scroll Lock).
    let has_vise_vicehook = pending
        .iter()
        .any(|(t, _)| t.eq_ignore_ascii_case("vicehook.dll"))
        || runner_dir.join("ViceHook.dll").is_file();

    let vh_ini_already_pending = targets_seen
        .keys()
        .any(|k| k.eq_ignore_ascii_case("vicehook.ini"));

    if has_vise_vicehook && !vh_ini_already_pending {
        let vh_ini_path = runner_dir.join("ViceHook.ini");
        if !vh_ini_path.exists() {
            let vh_bytes = DEFAULT_VICEHOOK_INI.as_bytes().to_vec();
            pending.push(("ViceHook.ini".to_string(), vh_bytes.clone()));
            targets_seen.insert("ViceHook.ini".to_string(), vh_bytes);
        } else if vh_ini_path.is_file() {
            if let Ok(existing_vh) = fs::read(&vh_ini_path) {
                if let Some(updated_vh) = ensure_vicehook_ini_reload_key(&existing_vh) {
                    pending.push(("ViceHook.ini".to_string(), updated_vh.clone()));
                    targets_seen.insert("ViceHook.ini".to_string(), updated_vh);
                }
            }
        }
    }

    result.files_preserved = preserved.into_iter().collect();

    // Sort pending writes so vise-bundle.json is always written last (atomic commit point).
    pending.sort_by(|(a, _), (b, _)| {
        let a_is_manifest = a.eq_ignore_ascii_case(MANIFEST_FILE_NAME);
        let b_is_manifest = b.eq_ignore_ascii_case(MANIFEST_FILE_NAME);
        a_is_manifest
            .cmp(&b_is_manifest)
            .then_with(|| a.to_ascii_lowercase().cmp(&b.to_ascii_lowercase()))
    });

    // Back up every existing file that will be overwritten.
    let backup_dir = make_backup_dir(work_dir, &install.id)?;
    result.backup_dir = Some(backup_dir.clone());
    let mut backups: HashMap<String, Option<PathBuf>> = HashMap::new();
    let mut backed_up_count = 0usize;
    for (target, _) in &pending {
        let dest = runner_dir.join(target);
        if dest.is_file() {
            let bak_path = backup_dir.join(target);
            if let Some(parent) = bak_path.parent() {
                fs::create_dir_all(parent)?;
            }
            fs::copy(&dest, &bak_path)?;
            backups.insert(target.clone(), Some(bak_path));
            backed_up_count += 1;
        } else {
            backups.insert(target.clone(), None);
        }
    }
    log(format!(
        "Backed up {} file(s) to {}",
        backed_up_count,
        backup_dir.display()
    ));

    // Migrate legacy mods, stage next to destination, and replace one by one; rollback on any error.
    let mut created_dirs: Vec<PathBuf> = Vec::new();
    let mut stage_paths: Vec<PathBuf> = Vec::new();
    let mut replaced: Vec<(PathBuf, Option<PathBuf>)> = Vec::new();
    let mut moved_existing: Vec<(PathBuf, PathBuf)> = Vec::new();

    let apply_outcome: Result<(Vec<String>, Vec<String>), String> = (|| {
        let (migrated_mods, parked_conflicts) = prepare_existing_mods_for_vise(
            runner_dir,
            has_vise_vicehook,
            &mut created_dirs,
            &mut moved_existing,
            &mut log,
        )
        .map_err(|e| e.to_string())?;

        for (idx, (target, content)) in pending.iter().enumerate() {
            let dest = runner_dir.join(target);
            if let Some(parent) = dest.parent() {
                ensure_dirs_tracked(parent, runner_dir, &mut created_dirs)
                    .map_err(|e| e.to_string())?;
            }
            let file_name = dest
                .file_name()
                .and_then(|s| s.to_str())
                .unwrap_or("vise-file");
            let stage_path = dest.with_file_name(format!(
                ".{}.vise-new-{}",
                file_name,
                unique_stage_suffix(idx)
            ));
            stage_paths.push(stage_path.clone());
            {
                let mut f = File::create(&stage_path).map_err(|e| e.to_string())?;
                f.write_all(content).map_err(|e| e.to_string())?;
                f.sync_all().map_err(|e| e.to_string())?;
            }
            replace_fn(&stage_path, &dest).map_err(|e| e.to_string())?;
            stage_paths.retain(|p| p != &stage_path);
            let bak = backups.get(target).cloned().flatten();
            replaced.push((dest, bak));
            result.files_written.push(target.clone());
            log(format!("Updated {}", target));
        }

        Ok((migrated_mods, parked_conflicts))
    })();

    let (migrated_mods, parked_conflicts) = match apply_outcome {
        Ok(pair) => pair,
        Err(err_msg) => {
            log(format!(
                "Write failed ({}); rolling back {} file(s)",
                err_msg,
                replaced.len()
            ));
            rollback_update(
                &replaced,
                &stage_paths,
                &created_dirs,
                &moved_existing,
                &mut log,
            );
            result.files_written.clear();
            log(format!("Update failed: {}", err_msg));
            return Err(ViseError::update(err_msg));
        }
    };

    result.migrated_mods = migrated_mods;
    result.parked_conflicts = parked_conflicts;
    result.existing_summary = summarize_existing_mods(runner_dir);
    let summary_text = format_existing_summary(&result.existing_summary);
    if !summary_text.is_empty() {
        log(format!("Preserved existing mods & assets: {}", summary_text));
    }

    result.ok = true;
    result.updated = true;
    log(format!(
        "Update complete: {} -> {}",
        result.from_version.as_deref().unwrap_or("not installed"),
        release.version
    ));

    Ok(result)
}

// ---------------------------------------------------------------------------
// uninstall_vise
// ---------------------------------------------------------------------------

/// Remove VISE core runtime files from `runner_dir` while leaving user configs,
/// mods, scripts, assets, and third-party plugins untouched. Restores
/// `xinput1_4.dll.pre-vise.bak` -> `xinput1_4.dll` when present.
pub fn uninstall_vise(runner_dir: &Path, work_dir: &Path) -> ViseResult<serde_json::Value> {
    uninstall_vise_inner(runner_dir, work_dir, &find_running_runner_processes)
}

fn uninstall_vise_inner(
    runner_dir: &Path,
    work_dir: &Path,
    running_fn: &dyn Fn(&Path) -> Vec<String>,
) -> ViseResult<serde_json::Value> {
    if !runner_dir.is_dir() {
        return Err(ViseError::update(format!(
            "Runner directory does not exist: {}",
            runner_dir.display()
        )));
    }
    if let Some(host) = is_script_hook_app_root(runner_dir) {
        return Err(ViseError::update(script_hook_guidance(host)));
    }

    let running = running_fn(runner_dir);
    if !running.is_empty() {
        return Err(ViseError::update(format!(
            "Close running runner process ({}) before uninstalling VISE.",
            running.join(", ")
        )));
    }

    let bundle = read_installed_bundle_local(runner_dir);
    let empty_map = serde_json::Map::new();
    let manifest = bundle.manifest.as_object().unwrap_or(&empty_map);
    let bundled_plugins = bundled_plugin_set(manifest, &empty_map);
    let compat_libs = compat_library_set(manifest, &empty_map);
    let preserved_paths = preserved_paths_list(manifest, &empty_map);

    let mut targets: Vec<String> = vec![
        PROXY_ENABLED_NAME.to_string(),
        PROXY_DISABLED_NAME.to_string(),
        KELVAROQ_HOOK_NAME.to_string(),
        "vise_core.dll".to_string(),
        MANIFEST_FILE_NAME.to_string(),
        SHA256SUMS_NAME.to_string(),
        "profiles/1.0.2.1.json".to_string(),
        "profiles/natives.1.0.2.1.json".to_string(),
    ];

    let mut sorted_libs: Vec<String> = compat_libs.iter().cloned().collect();
    sorted_libs.sort();
    for lib in sorted_libs {
        targets.push(if lib == "vicehook.dll" {
            "ViceHook.dll".to_string()
        } else {
            lib
        });
    }

    let mut sorted_plugins: Vec<String> = bundled_plugins.iter().cloned().collect();
    sorted_plugins.sort();
    for plugin in sorted_plugins {
        if let Some(rest) = plugin.strip_prefix("plugins/") {
            targets.push(plugin.clone());
            targets.push(format!("plugins/.disabled/{}", rest));
        } else {
            targets.push(plugin);
        }
    }

    for core in CORE_PLUGIN_NAMES {
        targets.push(format!("plugins/{}", core));
        targets.push(format!("plugins/.disabled/{}", core));
    }

    // Also include explicit manifest `files` entries that are strictly VISE runtime files.
    for item in manifest_string_list(manifest, "files") {
        let rel = normalize_rel(&item);
        if rel.is_empty() {
            continue;
        }
        if classify_archive_path(&rel, &bundled_plugins, &preserved_paths, &compat_libs)
            == PathClass::Allow
        {
            targets.push(rel);
        }
    }

    // Include profiles/*.json, plugins/locales/*.json, and locales/*.json
    for (sub_rel, sub_path) in [
        ("profiles", runner_dir.join("profiles")),
        ("plugins/locales", runner_dir.join("plugins").join("locales")),
        ("locales", runner_dir.join("locales")),
    ] {
        if sub_path.is_dir() && !is_reparse_path(&sub_path) {
            for rel in walk_relative_files(&sub_path) {
                if rel.to_ascii_lowercase().ends_with(".json") {
                    targets.push(format!("{}/{}", sub_rel, rel));
                }
            }
        }
    }

    let mut log: Vec<String> = Vec::new();
    let mut removed: Vec<String> = Vec::new();
    let mut seen: HashSet<String> = HashSet::new();
    let mut backup_dir: Option<PathBuf> = None;

    for rel in targets {
        let low = rel.to_ascii_lowercase();
        if !seen.insert(low) {
            continue;
        }
        let path = runner_dir.join(&rel);
        if path.is_file() && !is_reparse_path(&path) {
            // Best-effort safety copy to work_dir/backups/uninstall-<ts>/ before removal.
            if work_dir.as_os_str().len() > 0 {
                let bak_root = match backup_dir {
                    Some(ref d) => Some(d.clone()),
                    None => match make_backup_dir(work_dir, "uninstall") {
                        Ok(d) => {
                            backup_dir = Some(d.clone());
                            Some(d)
                        }
                        Err(_) => None,
                    },
                };
                if let Some(ref bdir) = bak_root {
                    let bdest = bdir.join(&rel);
                    if let Some(parent) = bdest.parent() {
                        let _ = fs::create_dir_all(parent);
                    }
                    let _ = fs::copy(&path, &bdest);
                }
            }
            fs::remove_file(&path)?;
            removed.push(rel.clone());
            log.push(format!("Removed {}", rel));
        }
    }

    // Prune now-empty VISE runtime folders (`profiles`, `plugins/locales`, `locales`).
    for empty_candidate in [
        runner_dir.join("profiles"),
        runner_dir.join("plugins").join("locales"),
        runner_dir.join("locales"),
    ] {
        if empty_candidate.is_dir() && !is_reparse_path(&empty_candidate) {
            let _ = fs::remove_dir(&empty_candidate);
        }
    }

    let mut restored_proxy = false;
    let backup_proxy = runner_dir.join(PRE_VISE_PROXY_BACKUP_NAME);
    if backup_proxy.is_file() && !is_reparse_path(&backup_proxy) {
        let target_proxy = runner_dir.join(PROXY_ENABLED_NAME);
        atomic_replace_file(&backup_proxy, &target_proxy)?;
        restored_proxy = true;
        log.push(format!(
            "Restored {} -> {}",
            PRE_VISE_PROXY_BACKUP_NAME, PROXY_ENABLED_NAME
        ));
    }

    log.push("VISE uninstalled cleanly (user configs, mods, and scripts preserved).".to_string());

    Ok(serde_json::json!({
        "ok": true,
        "removed": removed,
        "restored_proxy": restored_proxy,
        "backup_dir": backup_dir.map(|p| p.to_string_lossy().into_owned()),
        "log": log,
    }))
}

// ---------------------------------------------------------------------------
// Unit tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;
    use tempfile::TempDir;
    use zip::write::SimpleFileOptions;
    use zip::ZipWriter;

    fn make_install(runner: &Path, id: &str) -> RunnerInstall {
        RunnerInstall {
            id: id.to_string(),
            launcher: "Custom".to_string(),
            label: "Custom Runner".to_string(),
            runner_dir: runner.to_path_buf(),
            launcher_dir: None,
            runner_exe: Some(runner.join("larp.exe")),
            detected_by: "custom".to_string(),
            source_path: Some(runner.to_path_buf()),
            is_custom: true,
        }
    }

    fn make_release(version: &str) -> ReleaseInfo {
        ReleaseInfo {
            tag: format!("v{}", version),
            version: version.to_string(),
            name: format!("VISE {}", version),
            html_url: format!("https://github.com/letilav0/VISE/releases/tag/v{}", version),
            published_at: "2026-01-02T03:04:05Z".to_string(),
            notes: "## Notes\n- Fixes".to_string(),
            asset_name: format!("VISE-Runner-Bundle-{}-windows-x64.zip", version),
            asset_url: format!(
                "https://github.com/letilav0/VISE/releases/download/v{}/VISE-Runner-Bundle-{}-windows-x64.zip",
                version, version
            ),
            asset_size: 123,
            prerelease: false,
            sha256_url: None,
            ..Default::default()
        }
    }

    fn make_bundle(version: Option<&str>) -> InstalledBundle {
        InstalledBundle {
            version: version.map(ToOwned::to_owned),
            abi: Some("1.7".to_string()),
            target_build: Some("1.0.2.1".to_string()),
            platform: Some("windows-x64".to_string()),
            ..Default::default()
        }
    }

    fn seed_existing_runner(runner: &Path, version: &str, enabled: bool) {
        fs::create_dir_all(runner.join("plugins")).unwrap();
        fs::create_dir_all(runner.join("scripts")).unwrap();
        fs::write(runner.join("larp.exe"), b"MZ runner").unwrap();
        fs::write(runner.join("SDL3.dll"), b"MZ sdl3").unwrap();
        fs::write(
            runner.join(if enabled {
                PROXY_ENABLED_NAME
            } else {
                PROXY_DISABLED_NAME
            }),
            b"MZ proxy",
        )
        .unwrap();
        fs::write(runner.join("vise_core.dll"), b"MZ core").unwrap();
        fs::write(runner.join("vise.ini"), "[vise]\nlog_level = info\n").unwrap();
        fs::write(runner.join("plugins/hello.asi"), b"asi:hello.asi").unwrap();
        fs::write(runner.join("scripts/example.luau"), "-- original\n").unwrap();
        let manifest = serde_json::json!({
            "schema": "vise.bundle_manifest.v1",
            "version": version,
            "platform": "windows-x64",
            "target_build": "1.0.2.1",
            "abi": "1.7",
            "bundled_plugins": ["plugins/hello.asi", "plugins/vise-menu.asi", "plugins/vise-luau.asi"],
            "preserved_user_files": ["vise.ini", "plugins/vise-menu-settings.json", "plugins/vise-mnk.ini"]
        });
        fs::write(
            runner.join(MANIFEST_FILE_NAME),
            serde_json::to_string_pretty(&manifest).unwrap(),
        )
        .unwrap();
    }

    fn build_bundle_zip_file(
        dir: &Path,
        version: &str,
        extra_files: &[(&str, &[u8])],
        top_dir: Option<&str>,
        include_sums: bool,
        corrupt_sum_for: Option<&str>,
    ) -> PathBuf {
        let mut payload: BTreeMap<String, Vec<u8>> = BTreeMap::new();
        let manifest = serde_json::json!({
            "schema": "vise.bundle_manifest.v1",
            "version": version,
            "platform": "windows-x64",
            "target_build": "1.0.2.1",
            "abi": "1.7",
            "compat_libraries": ["ViceHook.dll"],
            "bundled_plugins": ["plugins/hello.asi", "plugins/vise-menu.asi", "plugins/vise-luau.asi"],
            "preserved_user_files": ["vise.ini", "plugins/vise-menu-settings.json", "plugins/vise-mnk.ini"]
        });
        payload.insert(
            MANIFEST_FILE_NAME.to_string(),
            format!("{}\n", serde_json::to_string_pretty(&manifest).unwrap()).into_bytes(),
        );
        payload.insert(PROXY_ENABLED_NAME.to_string(), b"MZ new proxy".to_vec());
        payload.insert("vise_core.dll".to_string(), b"MZ new core".to_vec());
        payload.insert(
            "profiles/1.0.2.1.json".to_string(),
            b"{\"schema\":\"vise.profile.v1\"}\n".to_vec(),
        );
        payload.insert(
            "profiles/natives.1.0.2.1.json".to_string(),
            b"{\"schema\":\"vise.native_map.v1\"}\n".to_vec(),
        );
        payload.insert("plugins/hello.asi".to_string(), b"asi:new hello".to_vec());
        payload.insert("plugins/vise-menu.asi".to_string(), b"asi:new menu".to_vec());
        payload.insert("plugins/vise-luau.asi".to_string(), b"asi:new luau".to_vec());
        payload.insert("README.md".to_string(), b"# VISE\n".to_vec());
        for (k, v) in extra_files {
            payload.insert((*k).to_string(), (*v).to_vec());
        }

        let prefix = match top_dir {
            Some("") => String::new(),
            Some(t) => format!("{}/", t),
            None => format!("VISE-Runner-Bundle-{}-windows-x64/", version),
        };

        let mut buf = Cursor::new(Vec::new());
        {
            let mut zw = ZipWriter::new(&mut buf);
            let opts = SimpleFileOptions::default();
            for (rel, bytes) in &payload {
                zw.start_file(format!("{}{}", prefix, rel), opts).unwrap();
                zw.write_all(bytes).unwrap();
            }
            if include_sums {
                let mut lines = Vec::new();
                for (rel, bytes) in &payload {
                    let digest = if corrupt_sum_for == Some(rel.as_str()) {
                        "0".repeat(64)
                    } else {
                        hex::encode(Sha256::digest(bytes))
                    };
                    lines.push(format!("{}  {}", digest, rel));
                }
                zw.start_file(format!("{}{}", prefix, SHA256SUMS_NAME), opts)
                    .unwrap();
                zw.write_all(format!("{}\n", lines.join("\n")).as_bytes())
                    .unwrap();
            }
            zw.finish().unwrap();
        }
        let path = dir.join(format!("bundle-{}.zip", version));
        fs::write(&path, buf.into_inner()).unwrap();
        path
    }

    #[test]
    fn semver_parsing_and_numeric_comparison() {
        assert_eq!(parse_semver("0.9.10"), Some((0, 9, 10, String::new())));
        assert_eq!(parse_semver("v1.0.2"), Some((1, 0, 2, String::new())));
        assert_eq!(parse_semver("V0.9"), Some((0, 9, 0, String::new())));
        assert_eq!(
            parse_semver("1.2.3-beta.1+build7"),
            Some((1, 2, 3, "beta.1".to_string()))
        );
        assert_eq!(parse_semver("banana"), None);
        assert_eq!(parse_semver(""), None);
        assert_eq!(parse_semver("v"), None);
        assert_eq!(parse_semver("1.0-"), None);

        assert_eq!(compare_versions("0.9.10", "0.9.8"), Ordering::Greater);
        assert_eq!(compare_versions("1.0.0", "0.9.10"), Ordering::Greater);
        assert_eq!(compare_versions("0.9", "0.9.0"), Ordering::Equal);
        assert_eq!(compare_versions("v1.0.1", "1.0.1"), Ordering::Equal);
        assert_eq!(compare_versions("1.0.0", "1.0.0-rc.1"), Ordering::Greater);
        assert_eq!(
            compare_versions("1.0.0-beta.2", "1.0.0-beta.10"),
            Ordering::Less
        );
        assert_eq!(compare_versions("0.9.8", "0.9.10"), Ordering::Less);
    }

    #[test]
    fn parse_release_payload_and_url_validation() {
        let payload = serde_json::json!({
            "tag_name": "v1.0.1",
            "name": "VISE 1.0.1",
            "html_url": "https://github.com/letilav0/VISE/releases/tag/v1.0.1",
            "published_at": "2026-12-25T00:00:00Z",
            "body": "- Fix",
            "prerelease": false,
            "assets": [
                {
                    "name": "VISE-Linux-Runner-Bundle-1.0.1-linux-x64.tar.gz",
                    "browser_download_url": "https://github.com/letilav0/VISE/releases/download/v1.0.1/linux.tar.gz",
                    "size": 10
                },
                {
                    "name": "VISE-Runner-Bundle-1.0.1-windows-x64.zip",
                    "browser_download_url": "https://github.com/letilav0/VISE/releases/download/v1.0.1/VISE-Runner-Bundle-1.0.1-windows-x64.zip",
                    "size": 4096
                },
                {
                    "name": "SHA256SUMS.txt",
                    "browser_download_url": "https://github.com/letilav0/VISE/releases/download/v1.0.1/SHA256SUMS.txt",
                    "size": 128
                }
            ]
        });
        let rel = parse_runner_release_json(&payload).unwrap();
        assert_eq!(rel.version, "1.0.1");
        assert_eq!(rel.asset_name, "VISE-Runner-Bundle-1.0.1-windows-x64.zip");
        assert_eq!(rel.asset_size, 4096);
        assert!(rel.sha256_url.as_deref().unwrap().ends_with("SHA256SUMS.txt"));

        assert!(validate_release_url(
            "https://github.com/letilav0/VISE/releases/download/v1.0.1/bundle.zip",
            None
        )
        .is_ok());
        assert!(validate_release_url("https://release-assets.githubusercontent.com/file", None)
            .is_ok());
        assert!(validate_release_url(
            "https://vise.website/api/v1/releases/v1.0.1/bundle.zip",
            Some("https://vise.website")
        )
        .is_ok());
        assert!(validate_release_url(
            "https://github.com/other/repo/releases/download/v1.0/file",
            None
        )
        .is_err());
        assert!(validate_release_url(
            "https://user@vise.website/api/v1/releases/v1.0/file",
            Some("https://vise.website")
        )
        .is_err());
        assert!(validate_release_url("file:///api/v1/releases/v1.0/file", None).is_err());
    }

    #[test]
    fn plan_update_all_cases() {
        let tmp = TempDir::new().unwrap();
        let runner = tmp.path().join("runner");
        fs::create_dir_all(&runner).unwrap();
        let install = make_install(&runner, "custom-1");

        // 0.9.10 > 0.9.8
        let plan = plan_update(&install, &make_bundle(Some("0.9.8")), &make_release("0.9.10"));
        assert!(plan.needs_update);
        assert!(plan.reason.contains("0.9.8") && plan.reason.contains("0.9.10"));

        // Installed newer -> no downgrade
        let plan = plan_update(&install, &make_bundle(Some("0.9.10")), &make_release("0.9.8"));
        assert!(!plan.needs_update);
        assert!(plan.reason.to_ascii_lowercase().contains("newer"));

        // Up to date
        let plan = plan_update(&install, &make_bundle(Some("0.9.9")), &make_release("0.9.9"));
        assert!(!plan.needs_update);
        assert!(plan.reason.to_ascii_lowercase().contains("up to date"));

        // Missing manifest -> needs update
        let plan = plan_update(&install, &InstalledBundle::default(), &make_release("0.9.9"));
        assert!(plan.needs_update);
        assert!(plan.current_version.is_none());

        // Incomplete ABI -> needs update
        let mut incomplete = make_bundle(Some("0.9.9"));
        incomplete.abi = None;
        let plan = plan_update(&install, &incomplete, &make_release("0.9.9"));
        assert!(plan.needs_update);

        // Coroq script-hook host -> refuses proxy update
        let coroq_dir = tmp.path().join("Coroq");
        fs::create_dir_all(&coroq_dir).unwrap();
        fs::write(coroq_dir.join("Coroq.exe"), b"MZ").unwrap();
        let coroq_install = make_install(&coroq_dir, "coroq-1");
        let plan = plan_update(
            &coroq_install,
            &InstalledBundle::default(),
            &make_release("1.0.0"),
        );
        assert!(!plan.needs_update);
        assert!(plan.reason.contains("Coroq"));
        assert!(plan.reason.contains("coroq_on_title_mapped"));
    }

    #[test]
    fn perform_update_preserves_user_files_and_disabled_states() {
        let tmp = TempDir::new().unwrap();
        let runner = tmp.path().join("runner");
        seed_existing_runner(&runner, "0.9.8", false); // disabled proxy!
        fs::create_dir_all(runner.join("plugins/.disabled")).unwrap();
        fs::rename(
            runner.join("plugins/hello.asi"),
            runner.join("plugins/.disabled/hello.asi"),
        )
        .unwrap();
        fs::write(runner.join("plugins/custom.asi"), b"third party").unwrap();
        fs::create_dir_all(runner.join("mods/stream/peds")).unwrap();
        fs::write(runner.join("mods/stream/peds/lucia.zdr"), b"RSC8").unwrap();
        fs::write(runner.join("scripts/user.luau"), "-- user\n").unwrap();

        let work = tmp.path().join("work");
        let zip = build_bundle_zip_file(
            tmp.path(),
            "0.9.9",
            &[
                ("vise.ini", b"OVERWRITE\n"),
                ("plugins/custom.asi", b"OVERWRITE"),
                ("scripts/example.luau", b"-- overwrite\n"),
                ("scripts/new.luau", b"-- new\n"),
                ("scripts/lib/game_ui.luau", b"-- stdlib\n"),
                ("plugins/locales/es.json", b"{\"ok\":true}"),
                ("ViceHook.dll", b"MZ new-vh"),
                ("extra/unknown.txt", b"skip me"),
            ],
            None,
            true,
            None,
        );

        let install = make_install(&runner, "test-runner");
        let release = make_release("0.9.9");
        let res = perform_update_from_zip_inner(
            &install,
            &release,
            &zip,
            &work,
            false,
            None,
            &|_| Vec::new(),
            &mut atomic_replace_file,
        )
        .unwrap();

        assert!(res.ok && res.updated);
        assert!(res.backup_dir.as_ref().unwrap().is_dir());
        assert_eq!(
            res.files_written.last().map(String::as_str),
            Some(MANIFEST_FILE_NAME)
        );
        // Disabled proxy updated in place; active proxy NOT created.
        assert!(!runner.join(PROXY_ENABLED_NAME).exists());
        assert_eq!(
            fs::read(runner.join(PROXY_DISABLED_NAME)).unwrap(),
            b"MZ new proxy"
        );
        // Disabled bundled plugin stayed disabled and updated in place.
        assert!(!runner.join("plugins/hello.asi").exists());
        assert_eq!(
            fs::read(runner.join("plugins/.disabled/hello.asi")).unwrap(),
            b"asi:new hello"
        );
        // User files preserved byte-for-byte.
        assert_eq!(
            fs::read_to_string(runner.join("vise.ini")).unwrap(),
            "[vise]\nlog_level = info\n"
        );
        assert_eq!(
            fs::read(runner.join("plugins/custom.asi")).unwrap(),
            b"third party"
        );
        assert_eq!(
            fs::read_to_string(runner.join("scripts/example.luau")).unwrap(),
            "-- original\n"
        );
        assert_eq!(
            fs::read_to_string(runner.join("scripts/new.luau")).unwrap(),
            "-- new\n"
        );
        assert_eq!(
            fs::read_to_string(runner.join("scripts/lib/game_ui.luau")).unwrap(),
            "-- stdlib\n"
        );
        assert!(runner.join("plugins/locales/es.json").is_file());
        assert!(!runner.join("extra/unknown.txt").exists());
        // ViceHook.ini seeded with reload_key=145.
        assert!(fs::read_to_string(runner.join("ViceHook.ini"))
            .unwrap()
            .contains("reload_key=145"));
        assert_eq!(res.existing_summary.models, 1);
        // Both `plugins/custom.asi` and disabled `plugins/.disabled/hello.asi` are non-core plugins.
        assert_eq!(res.existing_summary.user_plugins, 2);
    }

    #[test]
    fn vicehook_ini_reload_key_patching() {
        let missing = b"[keys]\r\nconsole_key=192\r\n";
        let patched = ensure_vicehook_ini_reload_key(missing).unwrap();
        let text = String::from_utf8(patched).unwrap();
        assert!(text.contains("reload_key=145\r\n"));
        assert!(text.contains("console_key=192\r\n"));

        let already = b"[keys]\r\nreload_key=120\r\n";
        assert!(ensure_vicehook_ini_reload_key(already).is_none());

        let no_section = b"[other]\nfoo=1\n";
        let patched2 = ensure_vicehook_ini_reload_key(no_section).unwrap();
        let text2 = String::from_utf8(patched2).unwrap();
        assert!(text2.contains("[keys]\nreload_key=145\n"));
    }

    #[test]
    fn migration_parking_and_rollback_on_write_error() {
        let tmp = TempDir::new().unwrap();
        let runner = tmp.path().join("vodka");
        fs::create_dir_all(runner.join("mods/Kerosene")).unwrap();
        fs::create_dir_all(runner.join("mods/BogdyMenu")).unwrap();
        fs::write(runner.join("vodka.exe"), b"MZ").unwrap();
        fs::write(runner.join("mods/Kerosene.asi"), b"MZ kerosene").unwrap();
        fs::write(runner.join("mods/Kerosene/cfg.ini"), b"k=1\n").unwrap();
        fs::write(runner.join("mods/BogdyMenu.asi"), b"MZ bogdy").unwrap();
        fs::write(runner.join("mods/ViceHook.dll"), b"MZ ext-vh").unwrap();
        fs::write(runner.join("mods/.victory-launcher-bogdy-menu.txt"), b"1").unwrap();

        let zip = build_bundle_zip_file(
            tmp.path(),
            "1.0.0",
            &[("ViceHook.dll", b"MZ vise-vh")],
            None,
            true,
            None,
        );
        let install = make_install(&runner, "vodka");
        let release = make_release("1.0.0");

        // 1. Simulate disk failure mid-write -> everything rolls back cleanly!
        let err = perform_update_from_zip_inner(
            &install,
            &release,
            &zip,
            &tmp.path().join("work-fail"),
            false,
            None,
            &|_| Vec::new(),
            &mut |stage, dest| {
                if dest
                    .file_name()
                    .and_then(|s| s.to_str())
                    .map(|n| n.eq_ignore_ascii_case("vise_core.dll"))
                    .unwrap_or(false)
                {
                    return Err(std::io::Error::new(
                        std::io::ErrorKind::Other,
                        "simulated disk failure",
                    ));
                }
                atomic_replace_file(stage, dest)
            },
        )
        .unwrap_err();
        assert!(err.message.contains("simulated disk failure"));
        assert_eq!(
            fs::read(runner.join("mods/Kerosene.asi")).unwrap(),
            b"MZ kerosene"
        );
        assert_eq!(
            fs::read(runner.join("mods/ViceHook.dll")).unwrap(),
            b"MZ ext-vh"
        );
        assert!(!runner.join("plugins/Kerosene.asi").exists());
        assert!(!runner.join(MANIFEST_FILE_NAME).exists());

        // 2. Now succeed -> Kerosene migrated, Bogdy parked!
        let ok = perform_update_from_zip_inner(
            &install,
            &release,
            &zip,
            &tmp.path().join("work-ok"),
            false,
            None,
            &|_| Vec::new(),
            &mut atomic_replace_file,
        )
        .unwrap();
        assert!(ok.ok && ok.updated);
        assert_eq!(
            fs::read(runner.join("plugins/Kerosene.asi")).unwrap(),
            b"MZ kerosene"
        );
        assert_eq!(
            fs::read(runner.join("plugins/Kerosene/cfg.ini")).unwrap(),
            b"k=1\n"
        );
        assert!(!runner.join("mods/Kerosene.asi").exists());
        assert!(runner
            .join(EXTERNAL_DISABLED_DIR)
            .join("BogdyMenu.asi")
            .is_file());
        assert!(runner
            .join(EXTERNAL_DISABLED_DIR)
            .join("ViceHook.dll")
            .is_file());
        assert!(!ok.migrated_mods.is_empty());
        assert!(!ok.parked_conflicts.is_empty());
    }

    #[test]
    fn rejects_sha256_mismatch_zip_slip_and_running_process() {
        let tmp = TempDir::new().unwrap();
        let runner = tmp.path().join("runner");
        seed_existing_runner(&runner, "0.9.8", true);
        let install = make_install(&runner, "sec");
        let release = make_release("0.9.9");

        // Running process guard
        let valid_zip = build_bundle_zip_file(tmp.path(), "0.9.9", &[], None, true, None);
        let blocked = perform_update_from_zip_inner(
            &install,
            &release,
            &valid_zip,
            &tmp.path().join("w-run"),
            false,
            None,
            &|_| vec!["larp.exe".to_string()],
            &mut atomic_replace_file,
        )
        .unwrap_err();
        assert!(blocked.message.contains("larp.exe"));

        // Inner SHA-256 mismatch
        let bad_sum_zip = build_bundle_zip_file(
            tmp.path(),
            "0.9.9",
            &[],
            None,
            true,
            Some(PROXY_ENABLED_NAME),
        );
        let err = perform_update_from_zip_inner(
            &install,
            &release,
            &bad_sum_zip,
            &tmp.path().join("w-sha"),
            false,
            None,
            &|_| Vec::new(),
            &mut atomic_replace_file,
        )
        .unwrap_err();
        assert!(err.message.contains("SHA-256 mismatch"));
        assert_eq!(fs::read(runner.join(PROXY_ENABLED_NAME)).unwrap(), b"MZ proxy");

        // Zip-slip path traversal
        for evil in ["../evil.txt", "/evil.txt", "C:/evil.txt", r"..\evil.txt"] {
            assert!(validate_archive_entry_name(evil).is_err());
        }

        // Symlink entry inside bundle ZIP rejected
        let symlink_zip = tmp.path().join("symlink-bundle.zip");
        {
            let f = File::create(&symlink_zip).unwrap();
            let mut zw = ZipWriter::new(f);
            zw.add_symlink("bundle/link", "target", SimpleFileOptions::default())
                .unwrap();
            zw.finish().unwrap();
        }
        let sym_err = inspect_and_stage_bundle_zip(&symlink_zip, &tmp.path().join("w-sym"))
            .err()
            .unwrap();
        assert!(sym_err.message.to_ascii_lowercase().contains("symlink"));

        // Running process scan returns empty on fresh temp dir
        assert!(find_running_runner_processes(tmp.path()).is_empty());

        // Force=false when already up-to-date returns Ok(updated=false); force=true reinstalls
        let same_zip = build_bundle_zip_file(tmp.path(), "0.9.8", &[], None, true, None);
        let same_rel = make_release("0.9.8");
        let noop = perform_update_from_zip_inner(
            &install,
            &same_rel,
            &same_zip,
            &tmp.path().join("w-noop"),
            false,
            None,
            &|_| Vec::new(),
            &mut atomic_replace_file,
        )
        .unwrap();
        assert!(noop.ok && !noop.updated);

        let forced = perform_update_from_zip_inner(
            &install,
            &same_rel,
            &same_zip,
            &tmp.path().join("w-force"),
            true,
            None,
            &|_| Vec::new(),
            &mut atomic_replace_file,
        )
        .unwrap();
        assert!(forced.ok && forced.updated);
    }

    #[test]
    fn fresh_install_backup_proxy_and_uninstall_restore() {
        let tmp = TempDir::new().unwrap();
        let runner = tmp.path().join("darner");
        fs::create_dir_all(runner.join("plugins")).unwrap();
        fs::create_dir_all(runner.join("scripts")).unwrap();
        fs::write(runner.join("darner.exe"), b"MZ").unwrap();
        fs::write(runner.join(PROXY_ENABLED_NAME), b"MZ orig-xinput").unwrap();
        fs::write(runner.join("plugins/my_third_party.asi"), b"custom").unwrap();
        fs::write(runner.join("scripts/my_mod.luau"), "-- user\n").unwrap();

        let zip = build_bundle_zip_file(
            tmp.path(),
            "1.0.0",
            &[
                ("ViceHook.dll", b"MZ new-vh"),
                ("vise.ini", b"[vise]\ntick_hz = 60\n"),
                ("plugins/locales/zh-CN.json", b"{\"hello\":\"ok\"}"),
            ],
            None,
            true,
            None,
        );

        let work = tmp.path().join("work");
        let install = make_install(&runner, "darner");
        let release = make_release("1.0.0");
        let res = perform_update_from_zip_inner(
            &install,
            &release,
            &zip,
            &work,
            false,
            None,
            &|_| Vec::new(),
            &mut atomic_replace_file,
        )
        .unwrap();
        assert!(res.ok && res.updated);
        assert_eq!(
            fs::read(runner.join(PRE_VISE_PROXY_BACKUP_NAME)).unwrap(),
            b"MZ orig-xinput"
        );
        assert_eq!(
            fs::read(runner.join(PROXY_ENABLED_NAME)).unwrap(),
            b"MZ new proxy"
        );

        // Uninstall blocked while running
        assert!(uninstall_vise_inner(&runner, &work, &|_| vec!["darner.exe".into()]).is_err());

        // Uninstall restores original proxy & leaves user files intact
        let un = uninstall_vise_inner(&runner, &work, &|_| Vec::new()).unwrap();
        assert_eq!(un["ok"], true);
        assert_eq!(un["restored_proxy"], true);
        assert_eq!(
            fs::read(runner.join(PROXY_ENABLED_NAME)).unwrap(),
            b"MZ orig-xinput"
        );
        assert!(!runner.join("vise_core.dll").exists());
        assert!(!runner.join("ViceHook.dll").exists());
        assert!(!runner.join(MANIFEST_FILE_NAME).exists());
        assert!(!runner.join("plugins/vise-menu.asi").exists());
        assert!(!runner.join("profiles").exists());
        assert!(!runner.join("plugins/locales").exists());
        // Preserved user files:
        assert!(runner.join("vise.ini").is_file());
        assert_eq!(
            fs::read(runner.join("plugins/my_third_party.asi")).unwrap(),
            b"custom"
        );
        assert!(runner.join("scripts/my_mod.luau").is_file());

        // Coroq app root is still refused on uninstall, while dedicated VISE-Hook folder uninstalls cleanly!
        let coroq_root = tmp.path().join("Coroq");
        fs::create_dir_all(&coroq_root).unwrap();
        fs::write(coroq_root.join("Coroq.exe"), b"MZ").unwrap();
        assert!(uninstall_vise_inner(&coroq_root, &work, &|_| Vec::new()).is_err());

        let hook_dir = coroq_root.join("VISE-Hook");
        fs::create_dir_all(&hook_dir).unwrap();
        fs::write(hook_dir.join(KELVAROQ_HOOK_NAME), b"MZ hook").unwrap();
        fs::write(hook_dir.join("vise_core.dll"), b"MZ core").unwrap();
        fs::write(hook_dir.join("vise.ini"), b"[vise]\nlog_level=debug\n").unwrap();
        let hook_un = uninstall_vise_inner(&hook_dir, &work, &|_| Vec::new()).unwrap();
        assert_eq!(hook_un["ok"], true);
        assert!(!hook_dir.join(KELVAROQ_HOOK_NAME).exists());
        assert!(!hook_dir.join("vise_core.dll").exists());
        assert!(hook_dir.join("vise.ini").is_file());
    }

    #[test]
    fn kelvaroq_coroq_hook_install_update_and_uninstall() {
        let tmp = TempDir::new().unwrap();
        let coroq_root = tmp.path().join("Coroq");
        fs::create_dir_all(&coroq_root).unwrap();
        fs::write(coroq_root.join("Coroq.exe"), b"MZ").unwrap();
        let hook_dir = coroq_root.join("VISE-Hook");
        let work = tmp.path().join("work");

        let mut release = make_release("1.0.1");
        release.kelvaroq_asset_name = Some("VISE-Kelvaroq-1.0.1-windows-x64.zip".to_string());
        release.kelvaroq_asset_url = Some(
            "https://github.com/letilav0/VISE/releases/download/v1.0.1/VISE-Kelvaroq-1.0.1-windows-x64.zip"
                .to_string(),
        );

        let install = RunnerInstall {
            id: "coroq-hook-1".to_string(),
            launcher: "Coroq".to_string(),
            label: "Coroq (Script Hook)".to_string(),
            runner_dir: hook_dir.clone(),
            launcher_dir: Some(coroq_root.clone()),
            runner_exe: Some(coroq_root.join("Coroq.exe")),
            detected_by: "custom-hook".to_string(),
            source_path: Some(coroq_root.clone()),
            is_custom: true,
        };

        let plan = plan_update(&install, &InstalledBundle::default(), &release);
        assert!(plan.needs_update);

        // Build a genuine VISE-Kelvaroq zip (vise_kelvaroq_hook.dll, NO xinput1_4.dll)
        let manifest_json = serde_json::json!({
            "schema": "vise.bundle_manifest.v1",
            "version": "1.0.1",
            "abi": "1.10",
            "target_build": "1.0.2.1",
            "platform": "windows-x64",
            "entry_hook": KELVAROQ_HOOK_NAME,
            "bundled_plugins": ["plugins/vise-menu.asi"]
        });
        let manifest_bytes = serde_json::to_vec_pretty(&manifest_json).unwrap();
        let zip_path = tmp.path().join("VISE-Kelvaroq-1.0.1-windows-x64.zip");
        {
            let mut zw = zip::ZipWriter::new(File::create(&zip_path).unwrap());
            let opts = zip::write::SimpleFileOptions::default();
            let prefix = "VISE-Kelvaroq-1.0.1-windows-x64";
            let entries: Vec<(&str, &[u8])> = vec![
                (KELVAROQ_HOOK_NAME, b"MZ hook 1.0.1"),
                ("vise_core.dll", b"MZ core 1.0.1"),
                ("vise.ini", b"[vise]\nlog_level=info\n"),
                ("plugins/vise-menu.asi", b"MZ menu"),
                (MANIFEST_FILE_NAME, &manifest_bytes),
            ];
            let mut sums = String::new();
            for (rel, data) in &entries {
                zw.start_file(format!("{}/{}", prefix, rel), opts).unwrap();
                zw.write_all(data).unwrap();
                let mut h = Sha256::new();
                h.update(data);
                sums.push_str(&format!("{}  {}\n", hex::encode(h.finalize()), rel));
            }
            zw.start_file(format!("{}/{}", prefix, SHA256SUMS_NAME), opts)
                .unwrap();
            zw.write_all(sums.as_bytes()).unwrap();
            zw.finish().unwrap();
        }

        let res = perform_update_from_zip(&install, &release, &zip_path, &work, false, None).unwrap();
        assert!(res.ok && res.updated);
        assert!(hook_dir.join(KELVAROQ_HOOK_NAME).is_file());
        assert!(hook_dir.join("vise_core.dll").is_file());
        assert!(hook_dir.join("vise.ini").is_file());
        assert!(!hook_dir.join(PROXY_ENABLED_NAME).exists());
        assert!(!coroq_root.join(PROXY_ENABLED_NAME).exists());
        assert!(!coroq_root.join("vise_core.dll").exists());
    }
}
