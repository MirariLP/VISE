//! Client for browsing, SHA-256-verified downloading, installing, tracking,
//! updating, and uninstalling mods from the VISE Mod Hub (`vise.website`).
//!
//! Direct 1-to-1 Rust port of `vise_manager/hub.py`, backed by
//! `http_client::build_client` and `http_client::download_to_file_verified`
//! (Windows Schannel `native-tls` — zero bundled OpenSSL CA mismatches).

use crate::http_client::{build_client, download_to_file_verified, sha256_file};
use crate::models::{ViseError, ViseResult, MOD_PACKAGE_SCHEMA};
use crate::settings::DEFAULT_HUB_URL;
use chrono::Utc;
use once_cell::sync::Lazy;
use reqwest::Url;
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use zip::ZipArchive;

pub const MAX_HUB_MOD_BYTES: u64 = 512 * 1024 * 1024;
pub const MAX_HUB_UNCOMPRESSED_BYTES: u64 = 512 * 1024 * 1024;
pub const MAX_HUB_JSON_BYTES: u64 = 4 * 1024 * 1024;
pub const MAX_MOD_ARCHIVE_ENTRIES: usize = 4096;

/// Exact ledger filename matching `vise_manager/hub.py` (`LEDGER = "vise_hub_installed.json"`).
pub const LEDGER_FILE_NAME: &str = "vise_hub_installed.json";
pub const LEDGER: &str = LEDGER_FILE_NAME;

const DISABLED_DIR_NAME: &str = ".disabled";

static LEDGER_LOCK: Lazy<Mutex<()>> = Lazy::new(|| Mutex::new(()));

/// One installed Hub mod entry stored inside `<runner_dir>/vise_hub_installed.json`.
/// Schema matches Python `hub.py` 100% for seamless backwards compatibility.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq, Default)]
pub struct HubInstalledEntry {
    pub slug: String,
    #[serde(default)]
    pub title: String,
    #[serde(default)]
    pub version: String,
    #[serde(default)]
    pub sha256: String,
    #[serde(default)]
    pub files: Vec<String>,
    #[serde(default)]
    pub skipped_files: Vec<String>,
    #[serde(default)]
    pub hashes: BTreeMap<String, String>,
    #[serde(default)]
    pub installed_at: String,
    #[serde(default)]
    pub source_url: String,
}

// ---------------------------------------------------------------------------
// URL, slug, and SHA-256 validation
// ---------------------------------------------------------------------------

/// Validate and normalize a Hub base URL, defaulting to `https://vise.website`.
pub fn normalize_hub_url(raw: &str) -> ViseResult<String> {
    let text = raw.trim().trim_end_matches('/');
    if text.is_empty() {
        return Ok(DEFAULT_HUB_URL.to_string());
    }
    if text.contains('\\') || text.bytes().any(|b| b < 0x20 || b == 0x7F) {
        return Err(ViseError::hub(
            "Mod Hub URL must start with https:// or http:// and include a host.",
        ));
    }
    // Reject explicit empty/non-empty userinfo (`scheme://@host` or `scheme://user@host`).
    if let Some((_, after_scheme)) = text.split_once("://") {
        let authority = after_scheme.split('/').next().unwrap_or("");
        if authority.contains('@') {
            return Err(ViseError::hub(
                "Mod Hub URL must start with https:// or http:// and include a host.",
            ));
        }
    }
    let parsed = Url::parse(text).map_err(|_| {
        ViseError::hub("Mod Hub URL must start with https:// or http:// and include a host.")
    })?;
    if (parsed.scheme() != "https" && parsed.scheme() != "http")
        || parsed.host_str().is_none()
        || !parsed.username().is_empty()
        || parsed.password().is_some()
        || parsed.query().is_some()
        || parsed.fragment().is_some()
    {
        return Err(ViseError::hub(
            "Mod Hub URL must start with https:// or http:// and include a host.",
        ));
    }
    Ok(parsed.as_str().trim_end_matches('/').to_string())
}

/// Strictly validate a Hub slug (`^[a-z0-9][a-z0-9_-]{0,127}$`).
pub fn validate_slug(slug: &str) -> ViseResult<String> {
    let bytes = slug.as_bytes();
    if bytes.is_empty() || bytes.len() > 128 {
        return Err(ViseError::hub("Invalid Hub slug."));
    }
    let first = bytes[0];
    if !(first.is_ascii_lowercase() || first.is_ascii_digit()) {
        return Err(ViseError::hub("Invalid Hub slug."));
    }
    if !bytes
        .iter()
        .all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_' || b == b'-')
    {
        return Err(ViseError::hub("Invalid Hub slug."));
    }
    Ok(slug.to_string())
}

/// Return true iff `value` is a 64-character hexadecimal SHA-256 string.
pub fn is_valid_sha256(value: &str) -> bool {
    value.len() == 64 && value.bytes().all(|b| b.is_ascii_hexdigit())
}

/// Return true when remote `latest` differs from installed `item` by version or SHA-256.
pub fn changed(item: &HubInstalledEntry, latest: &Value) -> bool {
    let latest_version = latest
        .get("latest_version")
        .and_then(Value::as_str)
        .unwrap_or("");
    let latest_sha = latest.get("sha256").and_then(Value::as_str).unwrap_or("");
    (!latest_version.is_empty() && latest_version != item.version)
        || (!latest_sha.is_empty() && !latest_sha.eq_ignore_ascii_case(&item.sha256))
}

// ---------------------------------------------------------------------------
// HTTP JSON helpers (backed by http_client::build_client / Schannel)
// ---------------------------------------------------------------------------

enum HubHttpError {
    Status { status: u16, msg: String },
    InvalidJson(String),
    Other(String),
}

impl From<HubHttpError> for ViseError {
    fn from(e: HubHttpError) -> Self {
        match e {
            HubHttpError::Status { msg, .. }
            | HubHttpError::InvalidJson(msg)
            | HubHttpError::Other(msg) => ViseError::hub(msg),
        }
    }
}

fn hub_request(url: &str, timeout_secs: u64, body: Option<&Value>) -> Result<Value, HubHttpError> {
    let client = build_client(timeout_secs).map_err(|e| HubHttpError::Other(e.message))?;
    let mut req = if let Some(payload) = body {
        client.post(url).json(payload)
    } else {
        client.get(url)
    };
    req = req.header("Accept", "application/json");
    if body.is_some() {
        req = req.header("Content-Type", "application/json");
    }
    let resp = req
        .send()
        .map_err(|e| HubHttpError::Other(format!("Hub request failed at {}: {}", url, e)))?;
    let status = resp.status();
    if !status.is_success() {
        return Err(HubHttpError::Status {
            status: status.as_u16(),
            msg: format!("Hub request failed at {}: HTTP {}", url, status.as_u16()),
        });
    }
    let mut buf = Vec::new();
    resp.take(MAX_HUB_JSON_BYTES + 1)
        .read_to_end(&mut buf)
        .map_err(|e| HubHttpError::Other(format!("Hub request failed at {}: {}", url, e)))?;
    if buf.len() as u64 > MAX_HUB_JSON_BYTES {
        return Err(HubHttpError::Other(format!(
            "Hub response exceeded {} byte limit at {}",
            MAX_HUB_JSON_BYTES, url
        )));
    }
    serde_json::from_slice::<Value>(&buf)
        .map_err(|e| HubHttpError::InvalidJson(format!("Hub request failed at {}: {}", url, e)))
}

fn value_as_nonempty_str(v: Option<&Value>) -> Option<String> {
    match v {
        Some(Value::String(s)) if !s.is_empty() => Some(s.clone()),
        Some(Value::Number(n)) => Some(n.to_string()),
        _ => None,
    }
}

fn value_is_truthy(v: Option<&Value>) -> bool {
    match v {
        None | Some(Value::Null) => false,
        Some(Value::Bool(b)) => *b,
        Some(Value::Number(n)) => n.as_f64().map(|f| f != 0.0).unwrap_or(false),
        Some(Value::String(s)) => !s.is_empty(),
        Some(Value::Array(a)) => !a.is_empty(),
        Some(Value::Object(m)) => !m.is_empty(),
    }
}

fn value_to_u64(v: Option<&Value>) -> u64 {
    match v {
        Some(Value::Number(n)) => n
            .as_u64()
            .or_else(|| n.as_i64().and_then(|i| u64::try_from(i).ok()))
            .or_else(|| n.as_f64().map(|f| f.max(0.0) as u64))
            .unwrap_or(0),
        Some(Value::String(s)) => s.trim().parse::<u64>().unwrap_or(0),
        _ => 0,
    }
}

fn resolve_image_url(base: &str, value: Option<&Value>) -> String {
    let raw_str = match value {
        Some(Value::Object(obj)) => obj
            .get("url")
            .and_then(Value::as_str)
            .or_else(|| obj.get("src").and_then(Value::as_str)),
        Some(Value::String(s)) if !s.is_empty() => Some(s.as_str()),
        _ => None,
    };
    let Some(raw) = raw_str else {
        return String::new();
    };
    if raw.is_empty() {
        return String::new();
    }
    let Ok(base_url) = Url::parse(&format!("{}/", base)) else {
        return String::new();
    };
    let Ok(joined) = base_url.join(raw) else {
        return String::new();
    };
    if joined.scheme() == "http" || joined.scheme() == "https" {
        joined.into()
    } else {
        String::new()
    }
}

fn normalize_mod(base: &str, raw_val: &Value) -> ViseResult<Value> {
    let raw_obj = raw_val
        .as_object()
        .ok_or_else(|| ViseError::hub("Invalid Hub mod record."))?;
    let slug = raw_obj
        .get("slug")
        .and_then(Value::as_str)
        .ok_or_else(|| ViseError::hub("Invalid Hub slug."))?;
    let slug = validate_slug(slug)?;

    let mut merged: Map<String, Value> = raw_obj.clone();

    // Author object unpacking
    let mut author_str = String::new();
    if let Some(author_val) = merged.get("author").cloned() {
        match author_val {
            Value::Object(author_obj) => {
                let verified = author_obj.get("verified").cloned().unwrap_or(Value::Null);
                merged.insert("verified_author".into(), verified);
                author_str = value_as_nonempty_str(author_obj.get("display_name"))
                    .or_else(|| value_as_nonempty_str(author_obj.get("name")))
                    .unwrap_or_default();
            }
            Value::String(s) => author_str = s,
            _ => {}
        }
    }

    // Release unpacking (`latest_version` / `latest` / `version`)
    let release_val = merged
        .get("latest_version")
        .filter(|v| value_is_truthy(Some(v)))
        .or_else(|| merged.get("latest").filter(|v| value_is_truthy(Some(v))))
        .or_else(|| merged.get("version").filter(|v| value_is_truthy(Some(v))))
        .cloned();
    let release_str = match release_val {
        Some(Value::Object(rel_obj)) => {
            let ver = value_as_nonempty_str(rel_obj.get("version")).unwrap_or_default();
            for (k, v) in rel_obj {
                merged.insert(k, v);
            }
            merged.insert("slug".into(), Value::String(slug.clone()));
            ver
        }
        other => value_as_nonempty_str(other.as_ref()).unwrap_or_default(),
    };

    // File / download object unpacking (existing keys in `merged` take precedence, matching `{**file, **raw}`)
    let file_obj = merged
        .get("file")
        .filter(|v| v.is_object())
        .or_else(|| merged.get("download").filter(|v| v.is_object()))
        .cloned();
    if let Some(Value::Object(ref fobj)) = file_obj {
        for (k, v) in fobj {
            merged.entry(k.clone()).or_insert_with(|| v.clone());
        }
    }

    let first_ver = merged
        .get("versions")
        .and_then(Value::as_array)
        .and_then(|arr| arr.first())
        .and_then(Value::as_object)
        .cloned();

    let mut file_name = value_as_nonempty_str(merged.get("file_name"))
        .or_else(|| value_as_nonempty_str(merged.get("latest_file_name")))
        .or_else(|| value_as_nonempty_str(merged.get("filename")))
        .or_else(|| {
            first_ver
                .as_ref()
                .and_then(|fv| value_as_nonempty_str(fv.get("file_name")))
        })
        .unwrap_or_default();
    if file_name.is_empty() {
        if let Some(Value::Object(ref fobj)) = file_obj {
            file_name = value_as_nonempty_str(fobj.get("name")).unwrap_or_default();
        }
    }

    let screenshots_raw = merged
        .get("screenshots")
        .and_then(Value::as_array)
        .or_else(|| merged.get("gallery").and_then(Value::as_array))
        .or_else(|| merged.get("images").and_then(Value::as_array))
        .cloned()
        .unwrap_or_default();
    let screenshots: Vec<Value> = screenshots_raw
        .iter()
        .map(|src| Value::String(resolve_image_url(base, Some(src))))
        .collect();

    let title = value_as_nonempty_str(merged.get("title"))
        .or_else(|| value_as_nonempty_str(merged.get("name")))
        .unwrap_or_else(|| slug.clone());
    let author = value_as_nonempty_str(merged.get("author_display"))
        .or_else(|| value_as_nonempty_str(merged.get("author_display_name")))
        .unwrap_or(author_str);
    let verified_author = value_is_truthy(merged.get("verified_author"))
        || value_is_truthy(merged.get("author_verified"))
        || value_is_truthy(merged.get("verified"));
    let summary = value_as_nonempty_str(merged.get("summary"))
        .or_else(|| value_as_nonempty_str(merged.get("description")))
        .unwrap_or_default();
    let mod_type = value_as_nonempty_str(merged.get("type"))
        .or_else(|| value_as_nonempty_str(merged.get("mod_type")))
        .unwrap_or_else(|| file_name.rsplit('.').next().unwrap_or("").to_string());
    let cover_val = merged
        .get("cover_url")
        .filter(|v| value_is_truthy(Some(v)))
        .or_else(|| {
            merged
                .get("cover_image_url")
                .filter(|v| value_is_truthy(Some(v)))
        })
        .or_else(|| {
            merged
                .get("cover_image")
                .filter(|v| value_is_truthy(Some(v)))
        })
        .or_else(|| merged.get("cover").filter(|v| value_is_truthy(Some(v))));
    let cover_url = resolve_image_url(base, cover_val);
    let sha256 = value_as_nonempty_str(merged.get("sha256"))
        .or_else(|| value_as_nonempty_str(merged.get("latest_sha256")))
        .or_else(|| {
            first_ver
                .as_ref()
                .and_then(|fv| value_as_nonempty_str(fv.get("sha256")))
        })
        .unwrap_or_default()
        .to_ascii_lowercase();
    let downloads = {
        let primary = value_to_u64(merged.get("downloads"));
        if primary > 0 {
            primary
        } else {
            value_to_u64(merged.get("download_count"))
        }
    };

    merged.insert("slug".into(), Value::String(slug.clone()));
    merged.insert("title".into(), Value::String(title));
    merged.insert("author".into(), Value::String(author));
    merged.insert("verified_author".into(), Value::Bool(verified_author));
    merged.insert("summary".into(), Value::String(summary));
    merged.insert("latest_version".into(), Value::String(release_str));
    merged.insert("file_name".into(), Value::String(file_name));
    merged.insert("mod_type".into(), Value::String(mod_type));
    merged.insert("cover_url".into(), Value::String(cover_url));
    merged.insert("screenshots".into(), Value::Array(screenshots));
    merged.insert(
        "download_url".into(),
        Value::String(format!("{}/api/v1/mods/{}/download", base, slug)),
    );
    merged.insert("sha256".into(), Value::String(sha256));
    merged.insert("downloads".into(), json!(downloads));

    Ok(Value::Object(merged))
}

// ---------------------------------------------------------------------------
// Public Hub catalog, detail, update check, and download APIs
// ---------------------------------------------------------------------------

/// Fetch a paginated catalog page from `<hub_url>/api/v1/mods`.
pub fn fetch_hub_catalog(
    hub_url: &str,
    query: &str,
    category: &str,
    mod_type: &str,
    sort: &str,
    page: u32,
    limit: u32,
) -> ViseResult<Value> {
    let base = normalize_hub_url(hub_url)?;
    let clamped_limit = limit.clamp(1, 50);
    let clamped_page = page.max(1);

    let mut url = Url::parse(&format!("{}/api/v1/mods", base))
        .map_err(|e| ViseError::hub(format!("Invalid Hub URL: {}", e)))?;
    {
        let mut pairs = url.query_pairs_mut();
        pairs.append_pair("q", query.trim());
        pairs.append_pair("category", category);
        pairs.append_pair("type", mod_type);
        pairs.append_pair("sort", sort);
        pairs.append_pair("limit", &clamped_limit.to_string());
        pairs.append_pair("page", &clamped_page.to_string());
    }

    let mut payload = hub_request(url.as_str(), 12, None)?;
    if payload.is_array() {
        payload = json!({ "items": payload });
    }
    let payload_obj = payload
        .as_object()
        .ok_or_else(|| ViseError::hub("Invalid Hub catalog."))?;

    let entries = payload_obj
        .get("mods")
        .or_else(|| payload_obj.get("items"))
        .or_else(|| payload_obj.get("data"))
        .and_then(Value::as_array)
        .ok_or_else(|| ViseError::hub("Invalid Hub catalog."))?;

    let meta = payload_obj
        .get("pagination")
        .and_then(Value::as_object)
        .unwrap_or(payload_obj);

    let total = meta
        .get("total")
        .map(|v| value_to_u64(Some(v)))
        .unwrap_or(entries.len() as u64);
    let out_page = {
        let p = value_to_u64(meta.get("page"));
        if p > 0 {
            p
        } else {
            clamped_page as u64
        }
    };
    let out_pages = {
        let p = value_to_u64(meta.get("pages").or_else(|| meta.get("total_pages")));
        if p > 0 {
            p
        } else {
            let lim = clamped_limit as u64;
            total.div_ceil(lim).max(1)
        }
    };

    let mut items = Vec::with_capacity(entries.len());
    for entry in entries {
        items.push(normalize_mod(&base, entry)?);
    }

    let mut out = Map::new();
    out.insert("hub_url".into(), Value::String(base));
    out.insert("page".into(), json!(out_page));
    out.insert("total".into(), json!(total));
    out.insert("pages".into(), json!(out_pages));
    out.insert("items".into(), Value::Array(items));
    if let Some(cats) = payload_obj.get("categories") {
        out.insert("categories".into(), cats.clone());
    }
    Ok(Value::Object(out))
}

/// Fetch full mod details for one validated slug from `<hub_url>/api/v1/mods/<slug>`.
pub fn fetch_hub_mod_detail(hub_url: &str, slug: &str) -> ViseResult<Value> {
    let base = normalize_hub_url(hub_url)?;
    let clean_slug = validate_slug(slug)?;
    let url = format!("{}/api/v1/mods/{}", base, clean_slug);
    let payload = hub_request(&url, 12, None)?;
    let payload_obj = payload
        .as_object()
        .ok_or_else(|| ViseError::hub("Invalid Hub detail response."))?;

    let raw_inner = payload_obj
        .get("mod")
        .and_then(Value::as_object)
        .or_else(|| payload_obj.get("data").and_then(Value::as_object))
        .unwrap_or(payload_obj);

    let mut combined = payload_obj.clone();
    for (k, v) in raw_inner {
        combined.insert(k.clone(), v.clone());
    }
    let normalized = normalize_mod(&base, &Value::Object(combined))?;
    if normalized.get("slug").and_then(Value::as_str) != Some(clean_slug.as_str()) {
        return Err(ViseError::hub("Hub detail slug mismatch."));
    }
    Ok(normalized)
}

/// Alias matching `hub.py::fetch_hub_mod`.
pub fn fetch_hub_mod(hub_url: &str, slug: &str) -> ViseResult<Value> {
    fetch_hub_mod_detail(hub_url, slug)
}

fn is_allowed_release_host(host: &str) -> bool {
    let h = host.to_ascii_lowercase();
    h == "vise.website"
        || h.ends_with(".vise.website")
        || h == "github.com"
        || h == "objects.githubusercontent.com"
        || h == "release-assets.githubusercontent.com"
        || h == "codeload.github.com"
}

fn resolve_and_validate_download_url(download_url: &str, hub_url: &str) -> ViseResult<Url> {
    let base = normalize_hub_url(hub_url)?;
    let base_url = Url::parse(&format!("{}/", base))
        .map_err(|e| ViseError::hub(format!("Invalid Hub base URL: {}", e)))?;
    let trimmed = download_url.trim();
    if trimmed.is_empty()
        || trimmed.contains('\\')
        || trimmed.bytes().any(|b| b < 0x20 || b == 0x7F)
    {
        return Err(ViseError::hub(
            "Invalid mod download URL (only http/https URLs are permitted).",
        ));
    }
    let resolved = base_url.join(trimmed).map_err(|_| {
        ViseError::hub("Invalid mod download URL (only http/https URLs are permitted).")
    })?;
    if (resolved.scheme() != "https" && resolved.scheme() != "http")
        || resolved.host_str().is_none()
        || !resolved.username().is_empty()
        || resolved.password().is_some()
    {
        return Err(ViseError::hub(
            "Invalid mod download URL (only http/https URLs are permitted).",
        ));
    }

    let base_host = base_url.host_str().unwrap_or("");
    let res_host = resolved.host_str().unwrap_or("");
    let same_host = res_host.eq_ignore_ascii_case(base_host);
    let same_origin = resolved.scheme() == base_url.scheme()
        && same_host
        && resolved.port_or_known_default() == base_url.port_or_known_default();
    let allowed_https =
        resolved.scheme() == "https" && (same_host || is_allowed_release_host(res_host));
    if !same_origin && !allowed_https {
        return Err(ViseError::hub(format!(
            "Download URL host '{}' does not match configured Mod Hub '{}'.",
            res_host, base_host
        )));
    }
    Ok(resolved)
}

fn sanitize_download_filename(file_name: &str) -> ViseResult<String> {
    let trimmed = file_name.trim();
    let parts = validate_archive_parts(trimmed)?;
    if parts.len() != 1 {
        return Err(ViseError::hub("Invalid Hub filename."));
    }
    let leaf = &parts[0];
    if leaf.starts_with('.') || leaf.len() > 180 {
        return Err(ViseError::hub("Invalid Hub filename."));
    }
    Ok(leaf.clone())
}

/// Download a Hub mod package into `dest_dir/<file_name>` using
/// `http_client::download_to_file_verified`, validating URL origin, filename,
/// byte ceiling (`MAX_HUB_MOD_BYTES`), and SHA-256 digest.
pub fn download_hub_mod(
    download_url: &str,
    hub_url: &str,
    expected_sha256: Option<&str>,
    file_name: &str,
    dest_dir: &Path,
) -> ViseResult<(PathBuf, String)> {
    let resolved = resolve_and_validate_download_url(download_url, hub_url)?;
    let safe_name = sanitize_download_filename(file_name)?;
    let expected_norm = match expected_sha256 {
        Some(raw) => {
            let norm = raw.trim().to_ascii_lowercase();
            if !norm.is_empty() && !is_valid_sha256(&norm) {
                return Err(ViseError::hub(
                    "Missing or malformed expected SHA-256 checksum for mod package.",
                ));
            }
            if norm.is_empty() {
                None
            } else {
                Some(norm)
            }
        }
        None => None,
    };

    let dest_path = dest_dir.join(&safe_name);
    let (_bytes, actual_sha) = download_to_file_verified(
        resolved.as_str(),
        &dest_path,
        expected_norm.as_deref(),
        MAX_HUB_MOD_BYTES,
        60,
    )?;
    Ok((dest_path, actual_sha))
}

/// Download a mod package to `dest_path` and verify SHA-256 strictly, checking
/// both caller-supplied `expected_sha256` and `X-Mod-SHA256` / `X-VISE-SHA256`
/// response headers (exact parity with `hub.py::download_and_verify_mod`).
pub fn download_and_verify_mod(
    download_url: &str,
    expected_sha256: Option<&str>,
    dest_path: &Path,
    max_bytes: u64,
    timeout_secs: u64,
) -> ViseResult<(PathBuf, String)> {
    let trimmed = download_url.trim();
    let parsed = Url::parse(trimmed).map_err(|_| {
        ViseError::hub("Invalid mod download URL (only http/https URLs are permitted).")
    })?;
    if (parsed.scheme() != "https" && parsed.scheme() != "http") || parsed.host_str().is_none() {
        return Err(ViseError::hub(
            "Invalid mod download URL (only http/https URLs are permitted).",
        ));
    }

    let mut expected = expected_sha256.unwrap_or("").trim().to_ascii_lowercase();
    if !expected.is_empty() && !is_valid_sha256(&expected) {
        return Err(ViseError::hub(
            "Missing or malformed expected SHA-256 checksum for mod package.",
        ));
    }

    if let Some(parent) = dest_path.parent() {
        fs::create_dir_all(parent)?;
    }

    let client = build_client(timeout_secs)?;
    let mut resp = client
        .get(trimmed)
        .send()
        .map_err(|e| ViseError::hub(format!("Download network error: {}", e)))?;
    if !resp.status().is_success() {
        return Err(ViseError::hub(format!(
            "Download failed with HTTP {}.",
            resp.status().as_u16()
        )));
    }

    for header_name in ["X-Mod-SHA256", "X-VISE-SHA256"] {
        if let Some(val) = resp.headers().get(header_name) {
            let header = val.to_str().unwrap_or("").trim().to_ascii_lowercase();
            if !header.is_empty() {
                if !expected.is_empty() && header != expected {
                    return Err(ViseError::hub("Server SHA-256 header mismatch."));
                }
                expected = header;
            }
        }
    }
    if !is_valid_sha256(&expected) {
        return Err(ViseError::hub("Missing or malformed SHA-256 checksum."));
    }

    let tmp = dest_path.with_file_name(format!(
        "{}.part",
        dest_path
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("download")
    ));
    let mut out = File::create(&tmp)?;
    let mut hasher = Sha256::new();
    let mut total: u64 = 0;
    let mut buf = [0u8; 64 * 1024];
    loop {
        let n = match resp.read(&mut buf) {
            Ok(n) => n,
            Err(e) => {
                drop(out);
                let _ = fs::remove_file(&tmp);
                return Err(ViseError::hub(format!("Could not download mod file: {}", e)));
            }
        };
        if n == 0 {
            break;
        }
        total += n as u64;
        if total > max_bytes {
            drop(out);
            let _ = fs::remove_file(&tmp);
            return Err(ViseError::hub(format!(
                "Downloaded mod exceeds maximum size limit ({} MB).",
                max_bytes / (1024 * 1024)
            )));
        }
        hasher.update(&buf[..n]);
        if let Err(e) = out.write_all(&buf[..n]) {
            drop(out);
            let _ = fs::remove_file(&tmp);
            return Err(ViseError::hub(format!("Could not download mod file: {}", e)));
        }
    }
    out.sync_all()?;
    drop(out);

    let actual = hex::encode(hasher.finalize());
    if actual != expected {
        let _ = fs::remove_file(&tmp);
        return Err(ViseError::hub(format!(
            "SHA-256 checksum mismatch (expected {}..., got {}...). Install aborted.",
            &expected[..12],
            &actual[..12]
        )));
    }
    if let Err(e) = fs::rename(&tmp, dest_path) {
        let _ = fs::remove_file(&tmp);
        return Err(e.into());
    }
    Ok((dest_path.to_path_buf(), actual))
}

/// Check remote updates for an already-loaded Hub ledger, falling back to
/// per-slug detail fetches when `/api/v1/manager/check-updates` returns 404/405/501.
pub fn check_updates_for_ledger(
    hub_url: &str,
    installed: &BTreeMap<String, HubInstalledEntry>,
) -> ViseResult<Map<String, Value>> {
    if installed.is_empty() {
        return Ok(Map::new());
    }
    let base = normalize_hub_url(hub_url)?;
    let mods_payload: Vec<Value> = installed
        .values()
        .map(|item| {
            json!({
                "slug": item.slug,
                "version": item.version,
                "sha256": item.sha256,
            })
        })
        .collect();
    let batch_url = format!("{}/api/v1/manager/check-updates", base);
    let body = json!({ "installed": mods_payload });

    match hub_request(&batch_url, 12, Some(&body)) {
        Ok(result) => {
            let rows = match &result {
                Value::Object(obj) => obj
                    .get("updates")
                    .or_else(|| obj.get("results"))
                    .and_then(Value::as_array),
                Value::Array(arr) => Some(arr),
                _ => None,
            };
            if let Some(rows) = rows {
                let mut out = Map::new();
                for row in rows {
                    let Some(row_obj) = row.as_object() else {
                        continue;
                    };
                    let Some(slug) = row_obj.get("slug").and_then(Value::as_str) else {
                        continue;
                    };
                    if !installed.contains_key(slug) {
                        continue;
                    }
                    let available = row_obj
                        .get("update_available")
                        .or_else(|| row_obj.get("has_update"))
                        .map(|v| value_is_truthy(Some(v)))
                        .unwrap_or(true);
                    if available {
                        out.insert(slug.to_string(), row.clone());
                    }
                }
                return Ok(out);
            }
        }
        Err(HubHttpError::Status { status, .. }) if matches!(status, 404 | 405 | 501) => {}
        Err(HubHttpError::InvalidJson(_)) => {}
        Err(err) => return Err(err.into()),
    }

    let mut updates = Map::new();
    for (slug, item) in installed {
        let latest = fetch_hub_mod_detail(&base, slug)?;
        if changed(item, &latest) {
            updates.insert(slug.clone(), latest);
        }
    }
    Ok(updates)
}

/// Load installed Hub mods from `<runner_dir>/vise_hub_installed.json` and check
/// for updates against `hub_url`, returning a JSON object mapping `slug -> update`.
pub fn check_hub_updates(hub_url: &str, runner_dir: &Path) -> ViseResult<Value> {
    let installed = load_ledger(runner_dir)?;
    let updates = check_updates_for_ledger(hub_url, &installed)?;
    Ok(Value::Object(updates))
}

// ---------------------------------------------------------------------------
// Path security, routing, and archive planning (mirrors mods.py & hub.py)
// ---------------------------------------------------------------------------

const STREAM_EXTENSIONS: &[&str] = &[
    ".zft", ".zdr", ".ztd", ".zcd", ".zdd", ".zbn", ".zmap", ".ztyp", ".zmt", ".zvr", ".zpt",
    ".mrf", ".zfd", ".zmmd",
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
const PACKAGE_ASSET_DIRS: &[&str] = &["stream", "textures", "patches", "overrides"];
const LAUNCHER_WRAPPER_DIRS: &[&str] = &[
    "larp", "vodka", "vicehook", "bin", "game", "root", "release", "dist",
];
const RESERVED_PACKAGE_IDS: &[&str] = &["lib", "examples", ".data", ".disabled"];

fn is_windows_reserved_name(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    let stem = low.split('.').next().unwrap_or("");
    matches!(
        stem,
        "con"
            | "prn"
            | "aux"
            | "nul"
            | "conin$"
            | "conout$"
            | "com0"
            | "com1"
            | "com2"
            | "com3"
            | "com4"
            | "com5"
            | "com6"
            | "com7"
            | "com8"
            | "com9"
            | "lpt0"
            | "lpt1"
            | "lpt2"
            | "lpt3"
            | "lpt4"
            | "lpt5"
            | "lpt6"
            | "lpt7"
            | "lpt8"
            | "lpt9"
    )
}

fn file_suffix_lower(name: &str) -> String {
    let low = name.to_ascii_lowercase();
    match low.rfind('.') {
        Some(idx) if idx > 0 => low[idx..].to_string(),
        _ => String::new(),
    }
}

fn file_stem_str(name: &str) -> &str {
    match name.rfind('.') {
        Some(idx) if idx > 0 => &name[..idx],
        _ => name,
    }
}

fn is_protected_runtime_name(filename: &str) -> bool {
    let low = filename.to_ascii_lowercase();
    PROTECTED_CORE_NAMES.contains(&low.as_str())
        || (low.starts_with("scripthook") && low.ends_with(".dll"))
}

fn is_blocked_executable_name(filename: &str) -> bool {
    let ext = file_suffix_lower(filename);
    BLOCKED_EXECUTABLE_EXTENSIONS.contains(&ext.as_str())
}

fn is_doc_filename(filename: &str) -> bool {
    let low = filename.to_ascii_lowercase();
    let ext = file_suffix_lower(&low);
    if !SKIP_DOC_EXTS.contains(&ext.as_str()) {
        return false;
    }
    let stem = if ext.is_empty() {
        low.as_str()
    } else {
        file_stem_str(&low)
    };
    SKIP_DOC_STEMS.iter().any(|prefix| {
        stem == *prefix
            || stem.starts_with(&format!("{}-", prefix))
            || stem.starts_with(&format!("{}_", prefix))
            || stem.starts_with(&format!("{}.", prefix))
    })
}

fn is_always_skipped_entry(parts: &[String]) -> bool {
    if parts.is_empty() {
        return true;
    }
    for seg in &parts[..parts.len() - 1] {
        let low = seg.to_ascii_lowercase();
        if SKIP_JUNK_DIRS.contains(&low.as_str()) {
            return true;
        }
    }
    let leaf = parts.last().unwrap();
    let low = leaf.to_ascii_lowercase();
    if low.starts_with("._") || SKIP_EXACT_NAMES.contains(&low.as_str()) {
        return true;
    }
    if is_doc_filename(leaf) {
        return true;
    }
    let ext = file_suffix_lower(&low);
    SKIP_DEV_EXTENSIONS.contains(&ext.as_str())
}

fn is_valid_package_id(candidate: &str) -> bool {
    if candidate.is_empty() || candidate.len() > 64 {
        return false;
    }
    let bytes = candidate.as_bytes();
    if !bytes[0].is_ascii_alphanumeric() {
        return false;
    }
    if !bytes
        .iter()
        .all(|&b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-'))
    {
        return false;
    }
    if candidate.ends_with('.') || candidate.contains("..") {
        return false;
    }
    let low = candidate.to_ascii_lowercase();
    if RESERVED_PACKAGE_IDS.contains(&low.as_str()) {
        return false;
    }
    !is_windows_reserved_name(&low)
}

fn sanitize_package_id(raw: &str, replace_sep: Option<char>, fallback: &str) -> String {
    let text = raw.trim();
    let mut cleaned = String::new();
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
        let double = format!("{}{}", sep, sep);
        while cleaned.contains(&double) {
            cleaned = cleaned.replace(&double, &sep.to_string());
        }
    }
    let mut trimmed = cleaned
        .trim_start_matches(['.', '_', '-'])
        .trim_end_matches(['.', '-'])
        .to_string();
    if trimmed.len() > 64 {
        trimmed.truncate(64);
        trimmed = trimmed.trim_end_matches(['.', '-']).to_string();
    }
    if is_valid_package_id(&trimmed) {
        trimmed
    } else if is_valid_package_id(fallback) {
        fallback.to_string()
    } else {
        "mod".to_string()
    }
}

fn humanize_title(stem: &str, fallback: &str) -> String {
    let replaced: String = stem
        .trim()
        .chars()
        .map(|c| if c == '-' || c == '_' { ' ' } else { c })
        .collect();
    let collapsed: String = replaced.split_whitespace().collect::<Vec<_>>().join(" ");
    if collapsed.is_empty() {
        return fallback.to_string();
    }
    if collapsed == collapsed.to_lowercase() {
        collapsed
            .split(' ')
            .map(|word| {
                let mut chars = word.chars();
                match chars.next() {
                    Some(first) => first.to_uppercase().collect::<String>() + chars.as_str(),
                    None => String::new(),
                }
            })
            .collect::<Vec<_>>()
            .join(" ")
    } else {
        collapsed
    }
}

fn validate_archive_parts(name: &str) -> ViseResult<Vec<String>> {
    if name.is_empty() || name.contains('\0') || name.contains('\\') || name.starts_with('/') {
        return Err(ViseError::hub(format!("Unsafe archive entry: {:?}", name)));
    }
    let bytes = name.as_bytes();
    if bytes.len() >= 2 && bytes[1] == b':' && bytes[0].is_ascii_alphabetic() {
        return Err(ViseError::hub(format!(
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
            return Err(ViseError::hub(format!(
                "Unsafe archive entry (traversal): {:?}",
                name
            )));
        }
        if part.bytes().any(|b| b < 0x20 || b == 0x7F) {
            return Err(ViseError::hub(format!(
                "Unsafe archive entry (control char): {:?}",
                name
            )));
        }
        if part.ends_with(' ')
            || part.ends_with('.')
            || is_windows_reserved_name(part)
            || part
                .chars()
                .any(|c| matches!(c, '<' | '>' | '?' | '"' | '*' | '|' | '~'))
        {
            return Err(ViseError::hub(format!("Unsafe package path: {}", name)));
        }
        parts.push(part.to_string());
    }
    if parts.is_empty() {
        return Err(ViseError::hub(format!("Unsafe archive entry: {:?}", name)));
    }
    Ok(parts)
}

fn route_single_mod_name(filename: &str) -> ViseResult<Option<String>> {
    let low = filename.to_ascii_lowercase();
    if is_protected_runtime_name(filename) {
        return Err(ViseError::hub(format!(
            "Refusing to overwrite protected VISE runtime file: {}",
            filename
        )));
    }
    if is_blocked_executable_name(filename) {
        return Err(ViseError::hub(format!(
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
    let ext = file_suffix_lower(&low);
    if STREAM_EXTENSIONS.contains(&ext.as_str()) {
        return Ok(Some(format!("mods/stream/{}", filename)));
    }
    Ok(None)
}

fn validate_routed_dest(dest: &str, allow_disabled: bool) -> ViseResult<String> {
    let parts = validate_archive_parts(dest)?;
    let leaf = parts.last().unwrap();
    if is_protected_runtime_name(leaf) {
        return Err(ViseError::hub(format!(
            "Protected runtime file is not allowed: {}",
            dest
        )));
    }
    if is_blocked_executable_name(leaf) {
        return Err(ViseError::hub(format!(
            "Blocked executable file is not allowed: {}",
            dest
        )));
    }
    if !allow_disabled
        && parts
            .iter()
            .any(|p| p.eq_ignore_ascii_case(DISABLED_DIR_NAME))
    {
        return Err(ViseError::hub(format!(
            "Packages cannot manage disabled files directly: {}",
            dest
        )));
    }
    if parts.len() < 2 {
        return Err(ViseError::hub(format!(
            "Unsupported mod destination: {}",
            dest
        )));
    }
    match parts[0].as_str() {
        "plugins" | "scripts" | "mods" => Ok(parts.join("/")),
        "packages" if parts.len() >= 3 => {
            if parts[1] == DISABLED_DIR_NAME {
                if allow_disabled && parts.len() >= 4 && is_valid_package_id(&parts[2]) {
                    return Ok(parts.join("/"));
                }
                return Err(ViseError::hub(format!(
                    "Unsupported mod destination: {}",
                    dest
                )));
            }
            if is_valid_package_id(&parts[1]) {
                return Ok(parts.join("/"));
            }
            Err(ViseError::hub(format!(
                "Unsupported mod destination: {}",
                dest
            )))
        }
        _ => Err(ViseError::hub(format!(
            "Unsupported mod destination: {}",
            dest
        ))),
    }
}

fn route_hub_name(name: &str) -> ViseResult<String> {
    let parts = validate_archive_parts(name)?;
    let leaf = parts.last().unwrap();
    if is_protected_runtime_name(leaf) {
        return Err(ViseError::hub(format!(
            "Protected runtime file is not allowed: {}",
            name
        )));
    }
    if is_blocked_executable_name(leaf) {
        return Err(ViseError::hub(format!(
            "Blocked executable file is not allowed: {}",
            name
        )));
    }
    if parts.len() == 1 {
        if let Some(target) = route_single_mod_name(name)? {
            return Ok(target);
        }
        return Err(ViseError::hub(format!("Unsupported Hub file: {}", name)));
    }
    validate_routed_dest(name, true)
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

fn resolve_ledger_target(root: &Path, name: &str) -> ViseResult<PathBuf> {
    let rel = route_hub_name(name)?;
    if rel != name {
        return Err(ViseError::hub("Invalid ledger path."));
    }
    if is_link(root) {
        return Err(ViseError::hub(format!(
            "Unsafe linked path: {}",
            root.display()
        )));
    }
    let mut cur = root.to_path_buf();
    let mut deepest_existing = root.to_path_buf();
    for part in rel.split('/') {
        cur.push(part);
        if is_link(&cur) {
            return Err(ViseError::hub(format!(
                "Unsafe linked path: {}",
                cur.display()
            )));
        }
        if cur.exists() {
            deepest_existing = cur.clone();
        }
    }
    if root.exists() {
        let canon_root = fs::canonicalize(root)?;
        let canon_existing = fs::canonicalize(&deepest_existing)?;
        if !canon_existing.starts_with(&canon_root) {
            return Err(ViseError::hub(format!(
                "Unsafe destination: {}",
                cur.display()
            )));
        }
    }
    Ok(cur)
}

fn disabled_counterparts(root: &Path, name: &str) -> ViseResult<Vec<PathBuf>> {
    let parts = validate_archive_parts(name)?;
    let mut candidates: Vec<String> = Vec::new();
    if parts.len() == 2 && (parts[0] == "scripts" || parts[0] == "plugins") {
        candidates.push(format!("{}/{}/{}", parts[0], DISABLED_DIR_NAME, parts[1]));
    } else if parts.len() >= 3 && parts[0] == "packages" && parts[1] != DISABLED_DIR_NAME {
        candidates.push(format!(
            "packages/{}/{}",
            DISABLED_DIR_NAME,
            parts[1..].join("/")
        ));
        if parts.len() >= 4
            && PACKAGE_ASSET_DIRS.contains(&parts[2].as_str())
            && parts[3] != DISABLED_DIR_NAME
        {
            candidates.push(format!(
                "packages/{}/{}/{}/{}",
                parts[1],
                parts[2],
                DISABLED_DIR_NAME,
                parts[3..].join("/")
            ));
            candidates.push(format!(
                "packages/{}/{}/{}/{}/{}",
                DISABLED_DIR_NAME,
                parts[1],
                parts[2],
                DISABLED_DIR_NAME,
                parts[3..].join("/")
            ));
        }
    } else if parts.len() >= 3 && parts[0] == "mods" {
        if matches!(parts[1].as_str(), "stream" | "textures" | "patches")
            && parts[2] != DISABLED_DIR_NAME
        {
            candidates.push(format!(
                "mods/{}/{}/{}",
                parts[1],
                DISABLED_DIR_NAME,
                parts[2..].join("/")
            ));
        } else if parts[1] != DISABLED_DIR_NAME {
            candidates.push(format!("mods/{}/{}", DISABLED_DIR_NAME, parts[1..].join("/")));
        }
    }
    let mut resolved = Vec::with_capacity(candidates.len());
    for cand in candidates {
        resolved.push(resolve_ledger_target(root, &cand)?);
    }
    Ok(resolved)
}

fn prune_empty_parents(start: &Path, stop: &Path) {
    let mut cur = start.to_path_buf();
    while cur != stop {
        let Ok(mut rd) = fs::read_dir(&cur) else {
            break;
        };
        if rd.next().is_some() {
            break;
        }
        if fs::remove_dir(&cur).is_err() {
            break;
        }
        match cur.parent() {
            Some(parent) if parent != cur => cur = parent.to_path_buf(),
            _ => break,
        }
    }
}

fn prune_removed_paths(root: &Path, removed: &[PathBuf]) {
    let prune_stops = [
        root.join("packages"),
        root.join("plugins"),
        root.join("scripts"),
        root.join("mods").join("stream"),
        root.join("mods").join("textures"),
        root.join("mods").join("patches"),
        root.join("mods"),
    ];
    for path in removed {
        let Some(parent) = path.parent() else {
            continue;
        };
        for stop in &prune_stops {
            if path.starts_with(stop) {
                prune_empty_parents(parent, stop);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Ledger persistence (vise_hub_installed.json)
// ---------------------------------------------------------------------------

/// Strictly load `<runner_dir>/vise_hub_installed.json`, failing on symlinked
/// or corrupt ledger files (exact parity with `hub.py::load_ledger`).
pub fn load_ledger(runner_dir: &Path) -> ViseResult<BTreeMap<String, HubInstalledEntry>> {
    let path = runner_dir.join(LEDGER_FILE_NAME);
    if is_link(&path) {
        return Err(ViseError::hub("Unsafe Hub ledger."));
    }
    if !path.exists() {
        return Ok(BTreeMap::new());
    }
    let raw = fs::read_to_string(&path)
        .map_err(|e| ViseError::hub(format!("Failed to read Hub ledger: {}", e)))?;
    let cleaned = raw.strip_prefix('\u{FEFF}').unwrap_or(&raw);
    let val: Value = serde_json::from_str(cleaned)
        .map_err(|e| ViseError::hub(format!("Invalid Hub ledger: {}", e)))?;
    let obj = val
        .as_object()
        .ok_or_else(|| ViseError::hub("Invalid Hub ledger."))?;

    let mut out = BTreeMap::new();
    for (slug, rec_val) in obj {
        let valid_slug = validate_slug(slug)?;
        let rec_obj = rec_val
            .as_object()
            .ok_or_else(|| ViseError::hub("Invalid Hub record."))?;
        if rec_obj.get("slug").and_then(Value::as_str) != Some(valid_slug.as_str()) {
            return Err(ViseError::hub("Invalid Hub record."));
        }
        let entry: HubInstalledEntry = serde_json::from_value(rec_val.clone())
            .map_err(|_| ViseError::hub("Invalid Hub record."))?;
        out.insert(valid_slug, entry);
    }
    Ok(out)
}

/// Load installed Hub mods from `<runner_dir>/vise_hub_installed.json`,
/// returning an empty map if the file does not exist or cannot be read.
pub fn load_installed_hub_mods(runner_dir: &Path) -> BTreeMap<String, HubInstalledEntry> {
    load_ledger(runner_dir).unwrap_or_default()
}

fn write_ledger_atomic(
    runner_dir: &Path,
    ledger: &BTreeMap<String, HubInstalledEntry>,
) -> ViseResult<()> {
    let target = runner_dir.join(LEDGER_FILE_NAME);
    if is_link(&target) {
        return Err(ViseError::hub("Unsafe Hub ledger."));
    }
    fs::create_dir_all(runner_dir)?;
    let body = serde_json::to_string_pretty(ledger)?;
    let tmp = runner_dir.join(format!("{}.tmp", LEDGER_FILE_NAME));
    let res: std::io::Result<()> = (|| {
        let mut f = File::create(&tmp)?;
        f.write_all(body.as_bytes())?;
        f.flush()?;
        f.sync_all()?;
        drop(f);
        fs::rename(&tmp, &target)?;
        Ok(())
    })();
    if let Err(e) = res {
        let _ = fs::remove_file(&tmp);
        return Err(e.into());
    }
    Ok(())
}

/// Record (or update) an installed Hub mod entry in `<runner_dir>/vise_hub_installed.json`.
pub fn record_hub_mod_install(
    runner_dir: &Path,
    slug: &str,
    title: &str,
    version: &str,
    sha256: &str,
    files: &[String],
    hub_url: &str,
) -> ViseResult<()> {
    let _guard = LEDGER_LOCK
        .lock()
        .map_err(|_| ViseError::hub("Hub ledger lock poisoned."))?;
    let clean_slug = validate_slug(slug)?;
    let base = normalize_hub_url(hub_url)?;
    let mut ledger = load_ledger(runner_dir)?;

    let mut normalized_files = Vec::with_capacity(files.len());
    let mut hashes = BTreeMap::new();
    for raw_file in files {
        let posix = raw_file.replace('\\', "/");
        let routed = route_hub_name(&posix)?;
        let target = resolve_ledger_target(runner_dir, &routed)?;
        let mut active_path = target;
        if !active_path.exists() {
            for alt in disabled_counterparts(runner_dir, &routed)? {
                if alt.exists() {
                    active_path = alt;
                    break;
                }
            }
        }
        if active_path.is_file() {
            hashes.insert(routed.clone(), sha256_file(&active_path)?);
        }
        normalized_files.push(routed);
    }

    let entry = HubInstalledEntry {
        slug: clean_slug.clone(),
        title: if title.trim().is_empty() {
            clean_slug.clone()
        } else {
            title.to_string()
        },
        version: version.to_string(),
        sha256: sha256.trim().to_ascii_lowercase(),
        files: normalized_files,
        skipped_files: Vec::new(),
        hashes,
        installed_at: Utc::now().to_rfc3339(),
        source_url: format!("{}/api/v1/mods/{}/download", base, clean_slug),
    };
    ledger.insert(clean_slug, entry);
    write_ledger_atomic(runner_dir, &ledger)
}

/// Safely uninstall a tracked Hub mod: verifies every tracked path stays inside
/// `runner_dir`, refuses to overwrite locally modified files, handles `.disabled/`
/// counterparts, rolls back on failure, prunes empty parent directories, and
/// updates `<runner_dir>/vise_hub_installed.json`.
pub fn uninstall_hub_mod(runner_dir: &Path, slug: &str) -> ViseResult<Vec<String>> {
    let _guard = LEDGER_LOCK
        .lock()
        .map_err(|_| ViseError::hub("Hub ledger lock poisoned."))?;
    let clean_slug = validate_slug(slug)?;
    let mut ledger = load_ledger(runner_dir)?;
    if !ledger.contains_key(&clean_slug) {
        return Err(ViseError::hub("Mod is not installed."));
    }
    let stage = tempfile::tempdir_in(runner_dir)?;
    commit_ledger_change(
        runner_dir,
        &mut ledger,
        &clean_slug,
        None,
        &BTreeMap::new(),
        stage.path(),
    )
}

// ---------------------------------------------------------------------------
// Transactional Hub package staging & installation (mirrors hub.py::install)
// ---------------------------------------------------------------------------

struct ZipItem {
    index: usize,
    orig_posix: String,
    parts: Vec<String>,
}

enum PlannedSource {
    ZipIndex(usize),
    Generated(Vec<u8>),
}

struct PlannedEntry {
    dest: String,
    source: PlannedSource,
    is_metadata_only: bool,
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
    low.ends_with(".asi")
        || low.ends_with(".luau")
        || low.ends_with(".dgtex")
        || low.ends_with(".vpatch.json")
        || STREAM_EXTENSIONS.contains(&file_suffix_lower(&low).as_str())
}

fn plan_mod_archive<R: Read + std::io::Seek>(
    archive: &mut ZipArchive<R>,
    archive_name: &str,
    max_entries: usize,
    max_bytes: u64,
) -> ViseResult<(Vec<PlannedEntry>, Vec<String>)> {
    if archive.len() > max_entries {
        return Err(ViseError::hub("Archive exceeds installation limits."));
    }
    let mut total_uncompressed: u64 = 0;
    let mut skipped_files: Vec<String> = Vec::new();
    let mut skipped_protected: Vec<String> = Vec::new();
    let mut kept: Vec<ZipItem> = Vec::new();

    for i in 0..archive.len() {
        let entry = archive
            .by_index(i)
            .map_err(|e| ViseError::hub(format!("Invalid mod archive '{}': {}", archive_name, e)))?;
        total_uncompressed = total_uncompressed.saturating_add(entry.size());
        if total_uncompressed > max_bytes {
            return Err(ViseError::hub("Archive exceeds installation limits."));
        }
        let orig = entry.name().to_string();
        let parts = validate_archive_parts(&orig)?;
        if entry.is_symlink() {
            return Err(ViseError::hub(format!(
                "Archive links are unsupported: {:?}",
                orig
            )));
        }
        if parts
            .iter()
            .any(|p| p.eq_ignore_ascii_case(DISABLED_DIR_NAME))
        {
            return Err(ViseError::hub(
                "Packages cannot manage disabled files directly.",
            ));
        }
        if entry.is_dir() || orig.ends_with('/') {
            continue;
        }
        let leaf = parts.last().unwrap();
        if is_blocked_executable_name(leaf) {
            return Err(ViseError::hub(format!(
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
        kept.push(ZipItem {
            index: i,
            orig_posix,
            parts,
        });
    }

    // Step 2: Strip wrapper directories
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
            let top = *tops.iter().next().unwrap();
            let top_low = top.to_ascii_lowercase();
            let preserved = KNOWN_ROOTS.contains(&top_low.as_str())
                || PACKAGE_ASSET_DIRS.contains(&top_low.as_str())
                || top_low == "addon";
            if !preserved {
                if wrapper_name.is_none() && !LAUNCHER_WRAPPER_DIRS.contains(&top_low.as_str()) {
                    wrapper_name = Some(top.to_string());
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

        let has_known = top_dirs_now
            .iter()
            .any(|d| KNOWN_ROOTS.contains(&d.as_str()));
        if !has_known
            && !top_files_now.contains("vise.mod.json")
            && !top_files_now.contains("vise-package.json")
            && !top_files_now.contains("preset.json")
        {
            let launcher_candidates: Vec<String> = top_dirs_now
                .iter()
                .filter(|d| {
                    LAUNCHER_WRAPPER_DIRS.contains(&d.as_str())
                        && logical.iter().any(|item| {
                            item.parts.len() >= 2
                                && item.parts[0].eq_ignore_ascii_case(d)
                                && ((item.parts.len() > 2
                                    && KNOWN_ROOTS
                                        .contains(&item.parts[1].to_ascii_lowercase().as_str()))
                                    || (item.parts.len() == 2
                                        && matches!(
                                            item.parts[1].to_ascii_lowercase().as_str(),
                                            "vise.mod.json" | "vise-package.json"
                                        )))
                        })
                })
                .cloned()
                .collect();
            if launcher_candidates.len() == 1 {
                let wrap_dir = &launcher_candidates[0];
                let outside_has_mod = logical.iter().any(|item| {
                    !item.parts[0].eq_ignore_ascii_case(wrap_dir)
                        && is_direct_mod_file(item.parts.last().unwrap())
                });
                if !outside_has_mod {
                    let mut next = Vec::new();
                    for mut item in logical {
                        if item.parts[0].eq_ignore_ascii_case(wrap_dir) {
                            item.parts.remove(0);
                            next.push(item);
                        } else {
                            skipped_files.push(item.orig_posix);
                        }
                    }
                    logical = next;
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

    let archive_stem = file_stem_str(archive_name);
    let slug = sanitize_package_id(archive_stem, Some('-'), "mod");

    let mut planned: Vec<PlannedEntry> = Vec::new();
    let mut add_entry =
        |dest: String, source: PlannedSource, is_metadata_only: bool| -> ViseResult<()> {
            let valid = validate_routed_dest(&dest, false)?;
            planned.push(PlannedEntry {
                dest: valid,
                source,
                is_metadata_only,
            });
            Ok(())
        };

    // Step 3: Layout detection & routing
    if top_files.contains("vise.mod.json") || top_files.contains("vise-package.json") {
        let fallback_id = sanitize_package_id(
            wrapper_name.as_deref().unwrap_or(archive_stem),
            Some('-'),
            "mod",
        );
        let mut pkg_id = fallback_id.clone();
        for item in &logical {
            if item.parts.len() == 1
                && matches!(
                    item.parts[0].to_ascii_lowercase().as_str(),
                    "vise.mod.json" | "vise-package.json"
                )
            {
                if let Ok(f) = archive.by_index(item.index) {
                    let mut buf = Vec::new();
                    if f.take(64 * 1024).read_to_end(&mut buf).is_ok() {
                        if let Ok(text) = String::from_utf8(buf) {
                            let clean = text.strip_prefix('\u{FEFF}').unwrap_or(&text);
                            if let Ok(Value::Object(meta)) = serde_json::from_str::<Value>(clean) {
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
                && matches!(
                    item.parts[0].to_ascii_lowercase().as_str(),
                    "vise.mod.json" | "vise-package.json"
                );
            add_entry(
                format!("packages/{}/{}", pkg_id, item.parts.join("/")),
                PlannedSource::ZipIndex(item.index),
                is_meta,
            )?;
        }
    } else if top_files.contains("preset.json") {
        for item in &logical {
            let is_meta = item.parts.len() == 1 && item.parts[0].eq_ignore_ascii_case("preset.json");
            add_entry(
                format!("mods/patches/{}/{}", slug, item.parts.join("/")),
                PlannedSource::ZipIndex(item.index),
                is_meta,
            )?;
        }
    } else if top_dirs.iter().any(|d| KNOWN_ROOTS.contains(&d.as_str())) {
        let mods_asi_stems: HashSet<String> = logical
            .iter()
            .filter(|i| {
                i.parts.len() == 2
                    && i.parts[0].eq_ignore_ascii_case("mods")
                    && i.parts[1].to_ascii_lowercase().ends_with(".asi")
            })
            .map(|i| file_stem_str(&i.parts[1]).to_ascii_lowercase())
            .collect();
        let root_asi_present = logical
            .iter()
            .any(|i| i.parts.len() == 1 && i.parts[0].to_ascii_lowercase().ends_with(".asi"));

        for item in &logical {
            let first = item.parts[0].to_ascii_lowercase();
            if item.parts.len() >= 2 && (first == "plugins" || first == "scripts") {
                add_entry(
                    format!("{}/{}", first, item.parts[1..].join("/")),
                    PlannedSource::ZipIndex(item.index),
                    false,
                )?;
            } else if item.parts.len() >= 2 && first == "mods" {
                let p1_low = item.parts[1].to_ascii_lowercase();
                if item.parts.len() == 2 && p1_low.ends_with(".asi") {
                    add_entry(
                        format!("plugins/{}", item.parts[1]),
                        PlannedSource::ZipIndex(item.index),
                        false,
                    )?;
                } else if item.parts.len() == 2
                    && mods_asi_stems.contains(&file_stem_str(&item.parts[1]).to_ascii_lowercase())
                    && COMPANION_CONFIG_EXTENSIONS.contains(&file_suffix_lower(&p1_low).as_str())
                {
                    add_entry(
                        format!("plugins/{}", item.parts[1]),
                        PlannedSource::ZipIndex(item.index),
                        false,
                    )?;
                } else {
                    let sub = if matches!(p1_low.as_str(), "stream" | "textures" | "patches") {
                        p1_low
                    } else {
                        item.parts[1].clone()
                    };
                    let dest = if item.parts.len() == 2 {
                        format!("mods/{}", sub)
                    } else {
                        format!("mods/{}/{}", sub, item.parts[2..].join("/"))
                    };
                    add_entry(dest, PlannedSource::ZipIndex(item.index), false)?;
                }
            } else if item.parts.len() >= 3 && first == "packages" {
                let is_meta = item.parts.len() == 3
                    && matches!(
                        item.parts[2].to_ascii_lowercase().as_str(),
                        "vise.mod.json" | "vise-package.json"
                    );
                add_entry(
                    format!("packages/{}", item.parts[1..].join("/")),
                    PlannedSource::ZipIndex(item.index),
                    is_meta,
                )?;
            } else if item.parts.len() == 1 {
                if let Some(routed) = route_single_mod_name(&item.parts[0])? {
                    add_entry(routed, PlannedSource::ZipIndex(item.index), false)?;
                } else if root_asi_present
                    && COMPANION_CONFIG_EXTENSIONS
                        .contains(&file_suffix_lower(&item.parts[0]).as_str())
                {
                    add_entry(
                        format!("plugins/{}", item.parts[0]),
                        PlannedSource::ZipIndex(item.index),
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
                    PlannedSource::ZipIndex(item.index),
                    false,
                )?;
            } else if item.parts.len() >= 3 && first == "overrides" {
                add_entry(
                    format!("mods/{}", item.parts[1..].join("/")),
                    PlannedSource::ZipIndex(item.index),
                    false,
                )?;
            } else {
                skipped_files.push(item.orig_posix.clone());
            }
        }
    } else {
        // Layout 5: Flat / loose-file archives
        let asi_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| i.parts.last().unwrap().to_ascii_lowercase().ends_with(".asi"))
            .map(|(k, _)| k)
            .collect();
        let luau_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| {
                i.parts
                    .last()
                    .unwrap()
                    .to_ascii_lowercase()
                    .ends_with(".luau")
            })
            .map(|(k, _)| k)
            .collect();
        let stream_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| {
                STREAM_EXTENSIONS.contains(&file_suffix_lower(i.parts.last().unwrap()).as_str())
            })
            .map(|(k, _)| k)
            .collect();
        let tex_indices: Vec<usize> = logical
            .iter()
            .enumerate()
            .filter(|(_, i)| {
                i.parts
                    .last()
                    .unwrap()
                    .to_ascii_lowercase()
                    .ends_with(".dgtex")
            })
            .map(|(k, _)| k)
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
            .map(|(k, _)| k)
            .collect();

        let has_asi = !asi_indices.is_empty();
        let has_luau = !luau_indices.is_empty();
        let asset_type_count = (!stream_indices.is_empty() as usize)
            + (!tex_indices.is_empty() as usize)
            + (!patch_indices.is_empty() as usize);
        let has_pkg_asset_dirs = top_dirs
            .iter()
            .any(|d| PACKAGE_ASSET_DIRS.contains(&d.as_str()));

        if (!has_asi && has_pkg_asset_dirs) || (!has_asi && !has_luau && asset_type_count >= 2) {
            let title = humanize_title(archive_stem, &slug);
            let mut manifest = json!({
                "schema": MOD_PACKAGE_SCHEMA,
                "id": slug,
                "name": title,
                "version": "1.0.0",
            });
            let root_luaus: Vec<&str> = luau_indices
                .iter()
                .filter(|&&idx| logical[idx].parts.len() == 1)
                .map(|&idx| logical[idx].parts[0].as_str())
                .collect();
            if !root_luaus.is_empty() {
                let preferred = root_luaus
                    .iter()
                    .copied()
                    .find(|n| {
                        n.eq_ignore_ascii_case("main.luau") || n.eq_ignore_ascii_case("init.luau")
                    })
                    .unwrap_or(root_luaus[0]);
                manifest
                    .as_object_mut()
                    .unwrap()
                    .insert("entry".into(), json!(format!("scripts/{}", preferred)));
            }
            let manifest_bytes = format!("{}\n", serde_json::to_string_pretty(&manifest)?).into_bytes();
            add_entry(
                format!("packages/{}/vise.mod.json", slug),
                PlannedSource::Generated(manifest_bytes),
                true,
            )?;

            if has_pkg_asset_dirs {
                for item in &logical {
                    let first = item.parts[0].to_ascii_lowercase();
                    if item.parts.len() > 1
                        && (PACKAGE_ASSET_DIRS.contains(&first.as_str()) || first == "assets")
                    {
                        add_entry(
                            format!("packages/{}/{}/{}", slug, first, item.parts[1..].join("/")),
                            PlannedSource::ZipIndex(item.index),
                            false,
                        )?;
                    } else {
                        let leaf = item.parts.last().unwrap();
                        let low = leaf.to_ascii_lowercase();
                        let ext = file_suffix_lower(&low);
                        let dest = if low.ends_with(".dgtex") {
                            format!("packages/{}/textures/{}", slug, leaf)
                        } else if low.ends_with(".vpatch.json") {
                            format!("packages/{}/patches/{}", slug, item.parts.join("/"))
                        } else if STREAM_EXTENSIONS.contains(&ext.as_str()) {
                            format!("packages/{}/stream/{}", slug, stream_subpath(&item.parts))
                        } else if low.ends_with(".luau") {
                            format!("packages/{}/scripts/{}", slug, item.parts.join("/"))
                        } else {
                            format!("packages/{}/{}", slug, item.parts.join("/"))
                        };
                        add_entry(dest, PlannedSource::ZipIndex(item.index), false)?;
                    }
                }
            } else {
                let mut handled = HashSet::new();
                for &idx in &stream_indices {
                    add_entry(
                        format!("packages/{}/stream/{}", slug, stream_subpath(&logical[idx].parts)),
                        PlannedSource::ZipIndex(logical[idx].index),
                        false,
                    )?;
                    handled.insert(idx);
                }
                for &idx in &tex_indices {
                    add_entry(
                        format!("packages/{}/textures/{}", slug, logical[idx].parts.join("/")),
                        PlannedSource::ZipIndex(logical[idx].index),
                        false,
                    )?;
                    handled.insert(idx);
                }
                for &idx in &patch_indices {
                    add_entry(
                        format!("packages/{}/patches/{}", slug, logical[idx].parts.join("/")),
                        PlannedSource::ZipIndex(logical[idx].index),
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
            let mut handled = HashSet::new();
            route_grouped_assets(
                &logical,
                &slug,
                &stream_indices,
                &tex_indices,
                &patch_indices,
                &mut handled,
                &mut add_entry,
            )?;
            for (idx, item) in logical.iter().enumerate() {
                if handled.contains(&idx) {
                    continue;
                }
                let leaf = item.parts.last().unwrap();
                let low = leaf.to_ascii_lowercase();
                let dest = if low.ends_with(".luau") {
                    format!("scripts/{}", item.parts.join("/"))
                } else if low.ends_with(".asi") {
                    format!("plugins/{}", leaf)
                } else {
                    format!("plugins/{}", item.parts.join("/"))
                };
                add_entry(dest, PlannedSource::ZipIndex(item.index), false)?;
            }
        } else if has_luau {
            let root_luaus: Vec<&str> = luau_indices
                .iter()
                .filter(|&&idx| logical[idx].parts.len() == 1)
                .map(|&idx| logical[idx].parts[0].as_str())
                .collect();
            let has_non_luau_companions = logical.iter().any(|item| {
                let leaf = item.parts.last().unwrap();
                let low = leaf.to_ascii_lowercase();
                !low.ends_with(".luau")
                    && !STREAM_EXTENSIONS.contains(&file_suffix_lower(&low).as_str())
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
                let entry_file = single_entry.unwrap();
                let title = humanize_title(archive_stem, &slug);
                let manifest = json!({
                    "schema": MOD_PACKAGE_SCHEMA,
                    "id": slug,
                    "name": title,
                    "version": "1.0.0",
                    "entry": format!("scripts/{}", entry_file),
                });
                let manifest_bytes =
                    format!("{}\n", serde_json::to_string_pretty(&manifest)?).into_bytes();
                add_entry(
                    format!("packages/{}/vise.mod.json", slug),
                    PlannedSource::Generated(manifest_bytes),
                    true,
                )?;
                for item in &logical {
                    let leaf = item.parts.last().unwrap();
                    let low = leaf.to_ascii_lowercase();
                    let ext = file_suffix_lower(&low);
                    let dest = if low.ends_with(".luau") {
                        format!("packages/{}/scripts/{}", slug, item.parts.join("/"))
                    } else if STREAM_EXTENSIONS.contains(&ext.as_str()) {
                        format!("packages/{}/stream/{}", slug, stream_subpath(&item.parts))
                    } else if low.ends_with(".dgtex") {
                        format!("packages/{}/textures/{}", slug, leaf)
                    } else if low.ends_with(".vpatch.json") {
                        format!("packages/{}/patches/{}", slug, item.parts.join("/"))
                    } else {
                        format!("packages/{}/{}", slug, item.parts.join("/"))
                    };
                    add_entry(dest, PlannedSource::ZipIndex(item.index), false)?;
                }
            } else {
                let mut handled = HashSet::new();
                route_grouped_assets(
                    &logical,
                    &slug,
                    &stream_indices,
                    &tex_indices,
                    &patch_indices,
                    &mut handled,
                    &mut add_entry,
                )?;
                for (idx, item) in logical.iter().enumerate() {
                    if handled.contains(&idx) {
                        continue;
                    }
                    add_entry(
                        format!("scripts/{}", item.parts.join("/")),
                        PlannedSource::ZipIndex(item.index),
                        false,
                    )?;
                }
            }
        } else {
            // Pure loose stream / texture / patch archive
            let mut handled = HashSet::new();
            if stream_indices.len() >= 2 {
                for &idx in &stream_indices {
                    add_entry(
                        format!("mods/stream/{}/{}", slug, stream_subpath(&logical[idx].parts)),
                        PlannedSource::ZipIndex(logical[idx].index),
                        false,
                    )?;
                    handled.insert(idx);
                }
            } else if stream_indices.len() == 1 {
                let idx = stream_indices[0];
                let parts = &logical[idx].parts;
                let dest = if parts.len() == 1 {
                    format!("mods/stream/{}", parts[0])
                } else if parts.len() >= 2 && parts[parts.len() - 2].eq_ignore_ascii_case("addon") {
                    format!("mods/stream/addon/{}", parts.last().unwrap())
                } else {
                    format!("mods/stream/{}", parts.last().unwrap())
                };
                add_entry(dest, PlannedSource::ZipIndex(logical[idx].index), false)?;
                handled.insert(idx);
            }

            if tex_indices.len() >= 2 {
                for &idx in &tex_indices {
                    let sub = strip_leading_dir(&logical[idx].parts, "textures").join("/");
                    add_entry(
                        format!("mods/textures/{}/{}", slug, sub),
                        PlannedSource::ZipIndex(logical[idx].index),
                        false,
                    )?;
                    handled.insert(idx);
                }
            } else if tex_indices.len() == 1 {
                let idx = tex_indices[0];
                add_entry(
                    format!("mods/textures/{}", logical[idx].parts.last().unwrap()),
                    PlannedSource::ZipIndex(logical[idx].index),
                    false,
                )?;
                handled.insert(idx);
            }

            if patch_indices.len() >= 2 {
                for &idx in &patch_indices {
                    let sub = strip_leading_dir(&logical[idx].parts, "patches").join("/");
                    add_entry(
                        format!("mods/patches/{}/{}", slug, sub),
                        PlannedSource::ZipIndex(logical[idx].index),
                        false,
                    )?;
                    handled.insert(idx);
                }
            } else if patch_indices.len() == 1 {
                let idx = patch_indices[0];
                add_entry(
                    format!("mods/patches/{}", logical[idx].parts.last().unwrap()),
                    PlannedSource::ZipIndex(logical[idx].index),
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
    }

    // Step 4: Ensure at least one real mod payload remains & destinations are unique
    let has_real_mod = planned.iter().any(|e| !e.is_metadata_only);
    if planned.is_empty() || !has_real_mod {
        if !skipped_protected.is_empty() {
            let listed = skipped_protected
                .iter()
                .take(5)
                .cloned()
                .collect::<Vec<_>>()
                .join(", ");
            return Err(ViseError::hub(format!(
                "Refusing to install archive containing only protected runtime file(s): {}",
                listed
            )));
        }
        if !skipped_files.is_empty() {
            let preview = skipped_files
                .iter()
                .take(5)
                .cloned()
                .collect::<Vec<_>>()
                .join(", ");
            return Err(ViseError::hub(format!(
                "No installable mod files found in '{}' (skipped {} non-runtime file(s): {}).",
                archive_name,
                skipped_files.len(),
                preview
            )));
        }
        return Err(ViseError::hub(format!(
            "No supported mod files found in '{}' (expected .asi, .luau, .dgtex, .vpatch.json, preset.json, vise.mod.json, or plugins/scripts/mods/packages).",
            archive_name
        )));
    }

    let mut seen_dests = HashSet::new();
    for entry in &planned {
        let key = entry.dest.to_lowercase();
        if !seen_dests.insert(key) {
            return Err(ViseError::hub(format!(
                "Duplicate destination in archive '{}': {}",
                archive_name, entry.dest
            )));
        }
    }
    Ok((planned, skipped_files))
}

fn route_grouped_assets<F>(
    logical: &[ZipItem],
    slug: &str,
    stream_indices: &[usize],
    tex_indices: &[usize],
    patch_indices: &[usize],
    handled: &mut HashSet<usize>,
    add_entry: &mut F,
) -> ViseResult<()>
where
    F: FnMut(String, PlannedSource, bool) -> ViseResult<()>,
{
    if stream_indices.len() >= 2 {
        for &idx in stream_indices {
            add_entry(
                format!("mods/stream/{}/{}", slug, stream_subpath(&logical[idx].parts)),
                PlannedSource::ZipIndex(logical[idx].index),
                false,
            )?;
            handled.insert(idx);
        }
    } else if stream_indices.len() == 1 {
        let idx = stream_indices[0];
        add_entry(
            format!("mods/stream/{}", stream_subpath(&logical[idx].parts)),
            PlannedSource::ZipIndex(logical[idx].index),
            false,
        )?;
        handled.insert(idx);
    }

    if tex_indices.len() >= 2 {
        for &idx in tex_indices {
            let sub = strip_leading_dir(&logical[idx].parts, "textures").join("/");
            add_entry(
                format!("mods/textures/{}/{}", slug, sub),
                PlannedSource::ZipIndex(logical[idx].index),
                false,
            )?;
            handled.insert(idx);
        }
    } else if tex_indices.len() == 1 {
        let idx = tex_indices[0];
        add_entry(
            format!("mods/textures/{}", logical[idx].parts.last().unwrap()),
            PlannedSource::ZipIndex(logical[idx].index),
            false,
        )?;
        handled.insert(idx);
    }

    if patch_indices.len() >= 2 {
        for &idx in patch_indices {
            let sub = strip_leading_dir(&logical[idx].parts, "patches").join("/");
            add_entry(
                format!("mods/patches/{}/{}", slug, sub),
                PlannedSource::ZipIndex(logical[idx].index),
                false,
            )?;
            handled.insert(idx);
        }
    } else if patch_indices.len() == 1 {
        let idx = patch_indices[0];
        add_entry(
            format!("mods/patches/{}", logical[idx].parts.last().unwrap()),
            PlannedSource::ZipIndex(logical[idx].index),
            false,
        )?;
        handled.insert(idx);
    }

    Ok(())
}

fn stage_hub_package(
    package: &Path,
    filename: &str,
    stage_dir: &Path,
) -> ViseResult<(BTreeMap<String, PathBuf>, Vec<String>)> {
    if validate_archive_parts(filename)?.len() != 1 {
        return Err(ViseError::hub("Invalid Hub filename."));
    }
    if !filename.to_ascii_lowercase().ends_with(".zip") {
        let target = route_hub_name(filename)?;
        let mut planned = BTreeMap::new();
        planned.insert(target, package.to_path_buf());
        return Ok((planned, Vec::new()));
    }

    let file = File::open(package)
        .map_err(|e| ViseError::hub(format!("Invalid mod archive '{}': {}", filename, e)))?;
    let mut archive = ZipArchive::new(file)
        .map_err(|e| ViseError::hub(format!("Invalid mod archive '{}': {}", filename, e)))?;
    let (entries, skipped_files) = plan_mod_archive(
        &mut archive,
        filename,
        MAX_MOD_ARCHIVE_ENTRIES,
        MAX_HUB_UNCOMPRESSED_BYTES,
    )?;

    let mut planned: BTreeMap<String, PathBuf> = BTreeMap::new();
    let mut remaining_bytes = MAX_HUB_UNCOMPRESSED_BYTES;
    for entry in entries {
        let name = route_hub_name(&entry.dest)?;
        let dest = stage_dir.join(planned.len().to_string());
        let mut out = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&dest)?;
        match entry.source {
            PlannedSource::ZipIndex(idx) => {
                let zf = archive.by_index(idx).map_err(|e| {
                    ViseError::hub(format!("Invalid mod archive '{}': {}", filename, e))
                })?;
                let copied = std::io::copy(&mut zf.take(remaining_bytes + 1), &mut out)?;
                if copied > remaining_bytes {
                    return Err(ViseError::hub("Archive exceeds installation limits."));
                }
                remaining_bytes -= copied;
            }
            PlannedSource::Generated(bytes) => {
                if bytes.len() as u64 > remaining_bytes {
                    return Err(ViseError::hub("Archive exceeds installation limits."));
                }
                out.write_all(&bytes)?;
                remaining_bytes -= bytes.len() as u64;
            }
        }
        planned.insert(name, dest);
    }

    let unique_lower: HashSet<String> = planned.keys().map(|k| k.to_lowercase()).collect();
    if planned.is_empty() || unique_lower.len() != planned.len() {
        return Err(ViseError::hub("Empty or duplicate archive paths."));
    }
    Ok((planned, skipped_files))
}

fn commit_ledger_change(
    root: &Path,
    ledger: &mut BTreeMap<String, HubInstalledEntry>,
    slug: &str,
    new_record: Option<HubInstalledEntry>,
    planned: &BTreeMap<String, PathBuf>,
    stage: &Path,
) -> ViseResult<Vec<String>> {
    let previous = ledger.remove(slug);
    let mut old: HashMap<String, PathBuf> = HashMap::new();

    if let Some(prev) = &previous {
        for name in &prev.files {
            let mut path = resolve_ledger_target(root, name)?;
            if !path.exists() {
                for alt in disabled_counterparts(root, name)? {
                    if alt.exists() {
                        path = alt;
                        break;
                    }
                }
            }
            if path.exists() {
                if !path.is_file() {
                    return Err(ViseError::hub(format!("Locally modified file: {}", name)));
                }
                if let Some(expected_hash) = prev.hashes.get(name) {
                    if !expected_hash.is_empty() && sha256_file(&path)? != *expected_hash {
                        return Err(ViseError::hub(format!("Locally modified file: {}", name)));
                    }
                }
                old.insert(name.clone(), path);
            }
        }
    }

    let old_paths: HashSet<PathBuf> = old.values().cloned().collect();
    let mut targets: Vec<(PathBuf, PathBuf)> = Vec::with_capacity(planned.len());
    let mut target_set: HashSet<PathBuf> = HashSet::with_capacity(planned.len());
    for (name, source) in planned {
        let mut path = resolve_ledger_target(root, name)?;
        for alt in disabled_counterparts(root, name)? {
            if alt.exists() {
                path = alt;
                break;
            }
        }
        if path.exists() && !old_paths.contains(&path) {
            return Err(ViseError::hub(format!("File already exists: {}", name)));
        }
        target_set.insert(path.clone());
        targets.push((path, source.clone()));
    }

    if let Some(record) = new_record {
        ledger.insert(slug.to_string(), record);
    }

    let pending = stage.join("ledger.json");
    let ledger_body = serde_json::to_string_pretty(ledger)?;
    {
        let mut f = File::create(&pending)?;
        f.write_all(ledger_body.as_bytes())?;
        f.flush()?;
        f.sync_all()?;
    }

    let mut backups: Vec<(PathBuf, PathBuf)> = Vec::new();
    let mut created: Vec<PathBuf> = Vec::new();
    let apply_res: ViseResult<()> = (|| {
        for path in old.values() {
            let backup = stage.join(format!("backup-{}", backups.len()));
            fs::rename(path, &backup)?;
            backups.push((path.clone(), backup));
        }
        for (path, source) in &targets {
            if let Some(parent) = path.parent() {
                fs::create_dir_all(parent)?;
            }
            let mut out = OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(path)?;
            created.push(path.clone());
            let mut src = File::open(source)?;
            std::io::copy(&mut src, &mut out)?;
        }
        let ledger_path = root.join(LEDGER_FILE_NAME);
        if is_link(&ledger_path) {
            return Err(ViseError::hub("Unsafe Hub ledger."));
        }
        fs::rename(&pending, &ledger_path)?;
        Ok(())
    })();

    if let Err(err) = apply_res {
        for path in &created {
            let _ = fs::remove_file(path);
        }
        for (orig, backup) in backups.into_iter().rev() {
            let _ = fs::rename(&backup, &orig);
        }
        return Err(err);
    }

    let removed_paths: Vec<PathBuf> = old
        .values()
        .filter(|p| !target_set.contains(*p))
        .cloned()
        .collect();
    prune_removed_paths(root, &removed_paths);

    let removed_names: Vec<String> = old
        .into_iter()
        .filter(|(_, p)| !target_set.contains(p))
        .map(|(name, _)| name)
        .collect();
    Ok(removed_names)
}

/// Transactionally install a downloaded Hub mod package (single file or ZIP)
/// into `runner_dir`, recording all installed files and SHA-256 hashes in
/// `<runner_dir>/vise_hub_installed.json` (exact parity with `hub.py::install`).
pub fn install_hub_package(
    runner_dir: &Path,
    item: &Value,
    package_path: &Path,
) -> ViseResult<HubInstalledEntry> {
    let item_obj = item
        .as_object()
        .ok_or_else(|| ViseError::hub("Invalid Hub item metadata."))?;
    let slug = validate_slug(
        item_obj
            .get("slug")
            .and_then(Value::as_str)
            .ok_or_else(|| ViseError::hub("Invalid Hub slug."))?,
    )?;
    let file_name = item_obj
        .get("file_name")
        .and_then(Value::as_str)
        .ok_or_else(|| ViseError::hub("Invalid Hub filename."))?;
    let title = item_obj
        .get("title")
        .and_then(Value::as_str)
        .unwrap_or(&slug)
        .to_string();
    let version = item_obj
        .get("latest_version")
        .and_then(Value::as_str)
        .unwrap_or("")
        .to_string();
    let source_url = item_obj
        .get("download_url")
        .and_then(Value::as_str)
        .unwrap_or("")
        .to_string();

    fs::create_dir_all(runner_dir)?;
    let stage = tempfile::tempdir_in(runner_dir)?;
    let (planned, skipped_files) = stage_hub_package(package_path, file_name, stage.path())?;

    let mut hashes = BTreeMap::new();
    for (name, staged_path) in &planned {
        hashes.insert(name.clone(), sha256_file(staged_path)?);
    }
    let record = HubInstalledEntry {
        slug: slug.clone(),
        title,
        version,
        sha256: sha256_file(package_path)?,
        files: planned.keys().cloned().collect(),
        skipped_files,
        hashes,
        installed_at: Utc::now().to_rfc3339(),
        source_url,
    };

    let _guard = LEDGER_LOCK
        .lock()
        .map_err(|_| ViseError::hub("Hub ledger lock poisoned."))?;
    let mut ledger = load_ledger(runner_dir)?;
    commit_ledger_change(
        runner_dir,
        &mut ledger,
        &slug,
        Some(record.clone()),
        &planned,
        stage.path(),
    )?;
    Ok(record)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{BufRead, BufReader, Cursor};
    use std::net::TcpListener;
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::Arc;
    use std::thread;
    use zip::write::SimpleFileOptions;

    fn start_mock_http_server<F>(handler: F) -> (String, Arc<AtomicBool>, thread::JoinHandle<()>)
    where
        F: Fn(&str, &str, &str) -> (u16, Vec<(String, String)>, Vec<u8>) + Send + Sync + 'static,
    {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        listener.set_nonblocking(true).unwrap();
        let stop = Arc::new(AtomicBool::new(false));
        let stop_bg = Arc::clone(&stop);

        let handle = thread::spawn(move || {
            while !stop_bg.load(Ordering::Relaxed) {
                match listener.accept() {
                    Ok((mut stream, _)) => {
                        let _ = stream.set_nonblocking(false);
                        let mut reader = BufReader::new(stream.try_clone().unwrap());
                        let mut req_line = String::new();
                        if reader.read_line(&mut req_line).is_err() || req_line.is_empty() {
                            continue;
                        }
                        let mut parts = req_line.split_whitespace();
                        let method = parts.next().unwrap_or("GET").to_string();
                        let target = parts.next().unwrap_or("/").to_string();
                        let mut content_len: usize = 0;
                        loop {
                            let mut hline = String::new();
                            if reader.read_line(&mut hline).unwrap_or(0) == 0 {
                                break;
                            }
                            let trimmed = hline.trim();
                            if trimmed.is_empty() {
                                break;
                            }
                            if let Some((k, v)) = trimmed.split_once(':') {
                                if k.eq_ignore_ascii_case("content-length") {
                                    content_len = v.trim().parse().unwrap_or(0);
                                }
                            }
                        }
                        let mut body_bytes = vec![0u8; content_len];
                        if content_len > 0 {
                            let _ = reader.read_exact(&mut body_bytes);
                        }
                        let body_str = String::from_utf8_lossy(&body_bytes).into_owned();
                        let (status, headers, resp_body) = handler(&method, &target, &body_str);
                        let reason = match status {
                            200 => "OK",
                            404 => "Not Found",
                            500 => "Internal Server Error",
                            _ => "Status",
                        };
                        let mut resp = format!(
                            "HTTP/1.1 {} {}\r\nContent-Length: {}\r\nConnection: close\r\n",
                            status,
                            reason,
                            resp_body.len()
                        );
                        for (k, v) in headers {
                            resp.push_str(&format!("{}: {}\r\n", k, v));
                        }
                        resp.push_str("\r\n");
                        let _ = stream.write_all(resp.as_bytes());
                        let _ = stream.write_all(&resp_body);
                        let _ = stream.flush();
                    }
                    Err(ref e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        thread::sleep(std::time::Duration::from_millis(10));
                    }
                    Err(_) => break,
                }
            }
        });

        (format!("http://127.0.0.1:{}", addr.port()), stop, handle)
    }

    fn make_zip_bytes(files: &[(&str, &[u8])]) -> Vec<u8> {
        let mut cursor = Cursor::new(Vec::new());
        {
            let mut writer = zip::ZipWriter::new(&mut cursor);
            let opts = SimpleFileOptions::default();
            for (name, data) in files {
                writer.start_file(*name, opts).unwrap();
                writer.write_all(data).unwrap();
            }
            writer.finish().unwrap();
        }
        cursor.into_inner()
    }

    #[test]
    fn normalize_url_and_slug_validation() {
        assert_eq!(normalize_hub_url("").unwrap(), DEFAULT_HUB_URL);
        assert_eq!(
            normalize_hub_url("https://vise.website/").unwrap(),
            "https://vise.website"
        );
        assert_eq!(
            normalize_hub_url("http://127.0.0.1:3419/").unwrap(),
            "http://127.0.0.1:3419"
        );
        assert!(normalize_hub_url("file:///C:/Windows/System32").is_err());
        assert!(normalize_hub_url("javascript:alert(1)").is_err());
        assert!(normalize_hub_url("https://user@vise.website").is_err());
        assert!(normalize_hub_url("https://vise.website?x=1").is_err());
        assert!(normalize_hub_url("https://vise.website\\evil").is_err());

        assert_eq!(validate_slug("vice-tuner_2").unwrap(), "vice-tuner_2");
        for bad in [
            "",
            "Upper",
            "-lead",
            "a/b",
            "../x",
            "abc.exe",
            "a".repeat(129).as_str(),
        ] {
            assert!(validate_slug(bad).is_err(), "expected error for {:?}", bad);
        }
    }

    #[test]
    fn catalog_detail_download_and_updates_e2e() {
        let payload = b"-- Vice Tuner Suite v1.4.2\nprint('ok')\n".to_vec();
        let sha = hex::encode(Sha256::digest(&payload));
        let payload_srv = payload.clone();
        let sha_srv = sha.clone();
        let fallback_mode = Arc::new(AtomicBool::new(false));
        let fallback_srv = Arc::clone(&fallback_mode);

        let (base_url, stop, handle) = start_mock_http_server(move |method, target, _body| {
            let json_hdr = vec![("Content-Type".into(), "application/json".into())];
            if method == "GET" && target.starts_with("/api/v1/mods?") {
                let body = json!({
                    "mods": [{
                        "slug": "vice-tuner",
                        "title": "Vice Tuner",
                        "author": {"display_name": "LetiLav", "verified": true},
                        "version": "1.4.2",
                        "file_name": "vice_tuner.luau",
                        "sha256": sha_srv,
                        "cover_url": "/media/tuner.png",
                        "screenshots": ["/media/s1.png"],
                        "downloads": 4200
                    }],
                    "pagination": {"total": 27, "page": 2},
                    "categories": ["tuning", "scripts"]
                });
                return (200, json_hdr, body.to_string().into_bytes());
            }
            if method == "GET" && target == "/api/v1/mods/vice-tuner" {
                let body = json!({
                    "mod": {
                        "slug": "vice-tuner",
                        "title": "Vice Tuner",
                        "author": {"display_name": "LetiLav", "verified": true},
                        "version": "2.0.0",
                        "file_name": "vice_tuner.luau",
                        "sha256": sha_srv,
                        "cover_url": "/media/tuner.png"
                    }
                });
                return (200, json_hdr, body.to_string().into_bytes());
            }
            if method == "GET" && target == "/api/v1/mods/vice-tuner/download" {
                return (
                    200,
                    vec![
                        ("Content-Type".into(), "application/octet-stream".into()),
                        ("X-VISE-SHA256".into(), sha_srv.clone()),
                    ],
                    payload_srv.clone(),
                );
            }
            if method == "POST" && target == "/api/v1/manager/check-updates" {
                if fallback_srv.load(Ordering::Relaxed) {
                    return (404, vec![], Vec::new());
                }
                let body = json!({
                    "updates": [{"slug": "vice-tuner", "latest_version": "2.0.0"}]
                });
                return (200, json_hdr, body.to_string().into_bytes());
            }
            (404, vec![], Vec::new())
        });

        // 1. Catalog query & pagination math
        let cat = fetch_hub_catalog(&base_url, "tuner", "tuning", "script", "downloads", 2, 10)
            .unwrap();
        assert_eq!(cat["pages"], 3);
        assert_eq!(cat["total"], 27);
        assert_eq!(cat["items"][0]["slug"], "vice-tuner");
        assert_eq!(cat["items"][0]["verified_author"], true);
        assert_eq!(cat["items"][0]["author"], "LetiLav");
        assert_eq!(
            cat["items"][0]["cover_url"],
            format!("{}/media/tuner.png", base_url)
        );
        assert_eq!(
            cat["items"][0]["download_url"],
            format!("{}/api/v1/mods/vice-tuner/download", base_url)
        );

        // 2. Detail fetch
        let detail = fetch_hub_mod_detail(&base_url, "vice-tuner").unwrap();
        assert_eq!(detail["latest_version"], "2.0.0");

        // 3. Download (relative URL + SHA-256 verified)
        let tmp = tempfile::tempdir().unwrap();
        let (dl_path, actual_sha) = download_hub_mod(
            "/api/v1/mods/vice-tuner/download",
            &base_url,
            Some(&sha),
            "vice_tuner.luau",
            tmp.path(),
        )
        .unwrap();
        assert_eq!(actual_sha, sha);
        assert_eq!(fs::read(&dl_path).unwrap(), payload);

        // Cross-origin download rejected
        assert!(download_hub_mod(
            "https://evil.invalid/mod.luau",
            &base_url,
            Some(&sha),
            "mod.luau",
            tmp.path(),
        )
        .is_err());

        // Bad SHA-256 rejected
        assert!(download_hub_mod(
            "/api/v1/mods/vice-tuner/download",
            &base_url,
            Some(&"0".repeat(64)),
            "bad.luau",
            tmp.path(),
        )
        .is_err());
        assert!(!tmp.path().join("bad.luau").exists());

        // 4. Ledger record + check_hub_updates (batch + 404 fallback)
        let runner = tmp.path().join("runner");
        fs::create_dir_all(runner.join("scripts")).unwrap();
        fs::write(runner.join("scripts/vice_tuner.luau"), &payload).unwrap();
        record_hub_mod_install(
            &runner,
            "vice-tuner",
            "Vice Tuner",
            "1.4.2",
            &sha,
            &["scripts/vice_tuner.luau".to_string()],
            &base_url,
        )
        .unwrap();
        assert!(runner.join(LEDGER_FILE_NAME).is_file());

        let loaded = load_installed_hub_mods(&runner);
        assert_eq!(loaded["vice-tuner"].version, "1.4.2");

        let batch_updates = check_hub_updates(&base_url, &runner).unwrap();
        assert_eq!(batch_updates["vice-tuner"]["latest_version"], "2.0.0");

        fallback_mode.store(true, Ordering::Relaxed);
        let fb_updates = check_hub_updates(&base_url, &runner).unwrap();
        assert_eq!(fb_updates["vice-tuner"]["latest_version"], "2.0.0");

        // 5. Uninstall preserves locally modified file, removes clean file
        fs::write(runner.join("scripts/vice_tuner.luau"), b"user edit").unwrap();
        assert!(uninstall_hub_mod(&runner, "vice-tuner").is_err());
        assert!(runner.join("scripts/vice_tuner.luau").is_file());

        fs::write(runner.join("scripts/vice_tuner.luau"), &payload).unwrap();
        let removed = uninstall_hub_mod(&runner, "vice-tuner").unwrap();
        assert_eq!(removed, vec!["scripts/vice_tuner.luau"]);
        assert!(!runner.join("scripts/vice_tuner.luau").exists());
        assert!(load_installed_hub_mods(&runner).is_empty());

        stop.store(true, Ordering::Relaxed);
        let _ = handle.join();
    }

    #[test]
    fn install_hub_zip_routes_packages_skips_dev_and_uninstalls_cleanly() {
        let tmp = tempfile::tempdir().unwrap();
        let runner = tmp.path().join("runner");
        fs::create_dir_all(&runner).unwrap();

        let zip_bytes = make_zip_bytes(&[
            ("BetterExhaust.asi", b"MZ-EXHAUST"),
            ("BetterExhaust.ini", b"[flames]\nscale=2.0\n"),
            ("locales/en.json", br#"{"title":"Flames"}"#),
            ("README.md", b"# readme"),
            ("build.py", b"print(1)"),
        ]);
        let zip_path = tmp.path().join("better-exhaust.zip");
        fs::write(&zip_path, &zip_bytes).unwrap();

        let item = json!({
            "slug": "better-exhaust",
            "title": "Better Exhaust",
            "latest_version": "1.0.0",
            "file_name": "better-exhaust.zip",
            "download_url": "https://vise.website/api/v1/mods/better-exhaust/download"
        });

        let rec = install_hub_package(&runner, &item, &zip_path).unwrap();
        assert_eq!(rec.files.len(), 3);
        assert_eq!(rec.skipped_files.len(), 2);
        assert!(runner.join("plugins/BetterExhaust.asi").is_file());
        assert!(runner.join("plugins/BetterExhaust.ini").is_file());
        assert!(runner.join("plugins/locales/en.json").is_file());
        assert!(!runner.join("plugins/build.py").exists());

        // Move one file to .disabled and ensure uninstall still cleans it up!
        fs::create_dir_all(runner.join("plugins/.disabled")).unwrap();
        fs::rename(
            runner.join("plugins/BetterExhaust.asi"),
            runner.join("plugins/.disabled/BetterExhaust.asi"),
        )
        .unwrap();

        let removed = uninstall_hub_mod(&runner, "better-exhaust").unwrap();
        assert_eq!(removed.len(), 3);
        assert!(!runner.join("plugins/.disabled/BetterExhaust.asi").exists());
        assert!(!runner.join("plugins/locales").exists());
        assert!(runner.join("plugins").is_dir());
    }

    #[test]
    fn zip_traversal_and_blocked_executables_rejected() {
        let tmp = tempfile::tempdir().unwrap();
        let runner = tmp.path().join("runner");
        fs::create_dir_all(&runner).unwrap();

        let bad_zip = make_zip_bytes(&[
            ("scripts/good.luau", b"ok"),
            ("../escape.luau", b"evil"),
        ]);
        let bad_path = tmp.path().join("bad.zip");
        fs::write(&bad_path, &bad_zip).unwrap();

        let item = json!({
            "slug": "evil",
            "title": "Evil",
            "latest_version": "1.0.0",
            "file_name": "bad.zip",
            "download_url": "https://vise.website/api/v1/mods/evil/download"
        });
        assert!(install_hub_package(&runner, &item, &bad_path).is_err());
        assert!(!runner.join("scripts/good.luau").exists());
        assert!(!tmp.path().join("escape.luau").exists());

        let exe_zip = make_zip_bytes(&[("Mod.asi", b"MZ"), ("installer.exe", b"MZ-EXE")]);
        let exe_path = tmp.path().join("exe.zip");
        fs::write(&exe_path, &exe_zip).unwrap();
        let exe_item = json!({
            "slug": "exe-mod",
            "title": "Exe",
            "latest_version": "1.0.0",
            "file_name": "exe.zip",
            "download_url": "https://vise.website/api/v1/mods/exe-mod/download"
        });
        assert!(install_hub_package(&runner, &exe_item, &exe_path).is_err());
        assert!(!runner.join("plugins/Mod.asi").exists());
    }

    #[test]
    fn download_and_verify_mod_headers_and_limits() {
        let payload = b"print('verified')\n".to_vec();
        let real_sha = hex::encode(Sha256::digest(&payload));
        let payload_srv = payload.clone();
        let sha_srv = real_sha.clone();

        let (base_url, stop, handle) = start_mock_http_server(move |_method, target, _body| {
            match target {
                "/ok-header" => (
                    200,
                    vec![("X-Mod-SHA256".into(), sha_srv.clone())],
                    payload_srv.clone(),
                ),
                "/bad-header" => (
                    200,
                    vec![("X-VISE-SHA256".into(), "a".repeat(64))],
                    payload_srv.clone(),
                ),
                "/no-header" => (200, vec![], payload_srv.clone()),
                "/tampered" => (
                    200,
                    vec![("X-VISE-SHA256".into(), sha_srv.clone())],
                    b"tampered!".to_vec(),
                ),
                _ => (404, vec![], Vec::new()),
            }
        });

        let tmp = tempfile::tempdir().unwrap();

        // Header-only verification succeeds
        let dest1 = tmp.path().join("hdr.luau");
        let (_, sha1) = download_and_verify_mod(
            &format!("{}/ok-header", base_url),
            None,
            &dest1,
            1024,
            15,
        )
        .unwrap();
        assert_eq!(sha1, real_sha);
        assert_eq!(fs::read(&dest1).unwrap(), payload);

        // Conflicting header vs caller SHA fails
        let dest2 = tmp.path().join("conflict.luau");
        assert!(download_and_verify_mod(
            &format!("{}/bad-header", base_url),
            Some(&real_sha),
            &dest2,
            1024,
            15,
        )
        .is_err());
        assert!(!dest2.exists());

        // Neither caller nor header SHA -> rejected
        let dest3 = tmp.path().join("nosha.luau");
        assert!(download_and_verify_mod(
            &format!("{}/no-header", base_url),
            None,
            &dest3,
            1024,
            15,
        )
        .is_err());
        assert!(!dest3.exists());

        // Tampered payload rejected
        let dest4 = tmp.path().join("tampered.luau");
        assert!(download_and_verify_mod(
            &format!("{}/tampered", base_url),
            Some(&real_sha),
            &dest4,
            1024,
            15,
        )
        .is_err());
        assert!(!dest4.exists());

        // Size ceiling enforced
        let dest5 = tmp.path().join("overlimit.luau");
        assert!(download_and_verify_mod(
            &format!("{}/ok-header", base_url),
            Some(&real_sha),
            &dest5,
            4,
            15,
        )
        .is_err());
        assert!(!dest5.exists());

        stop.store(true, Ordering::Relaxed);
        let _ = handle.join();
    }

    #[test]
    fn unified_package_vicehook_migration_and_tampered_ledger_safety() {
        let tmp = tempfile::tempdir().unwrap();
        let runner = tmp.path().join("runner");
        fs::create_dir_all(&runner).unwrap();

        // 1. Unified vise.mod.json package wrapped in outer folder
        let pkg_zip = make_zip_bytes(&[
            (
                "wrap/vise.mod.json",
                br#"{"schema":"vise.mod.v1","id":"com.vice.drift","name":"Drift","version":"1.0.0"}"#,
            ),
            ("wrap/scripts/main.luau", b"return true\n"),
            ("wrap/textures/livery.dgtex", b"DGTX"),
        ]);
        let pkg_path = tmp.path().join("drift_pkg.zip");
        fs::write(&pkg_path, &pkg_zip).unwrap();
        let pkg_item = json!({
            "slug": "drift-pkg",
            "title": "Drift Package",
            "latest_version": "1.0.0",
            "file_name": "drift_pkg.zip",
            "download_url": "https://vise.website/api/v1/mods/drift-pkg/download"
        });
        let rec = install_hub_package(&runner, &pkg_item, &pkg_path).unwrap();
        assert_eq!(rec.files.len(), 3);
        assert!(runner
            .join("packages/com.vice.drift/scripts/main.luau")
            .is_file());
        assert!(!runner.join("scripts/main.luau").exists());

        // Disable package folder and uninstall cleanly
        fs::create_dir_all(runner.join("packages/.disabled")).unwrap();
        fs::rename(
            runner.join("packages/com.vice.drift"),
            runner.join("packages/.disabled/com.vice.drift"),
        )
        .unwrap();
        let removed = uninstall_hub_mod(&runner, "drift-pkg").unwrap();
        assert_eq!(removed.len(), 3);
        assert!(!runner.join("packages/.disabled/com.vice.drift").exists());

        // 2. ViceHook mods/*.asi + Larp/ wrapper + protected runtime skipped
        let vh_zip = make_zip_bytes(&[
            ("Larp/mods/LeonidaFPV.asi", b"MZ-FPV"),
            ("Larp/mods/LeonidaFPV.ini", b"[fpv]\nfov=90\n"),
            ("Larp/dinput8.dll", b"MZ-LOADER"),
            ("SHA256SUMS.txt", b"deadbeef  LeonidaFPV.asi\n"),
        ]);
        let vh_path = tmp.path().join("leonida-fpv.zip");
        fs::write(&vh_path, &vh_zip).unwrap();
        let vh_item = json!({
            "slug": "leonida-fpv",
            "title": "Leonida FPV",
            "latest_version": "1.0.0",
            "file_name": "leonida-fpv.zip",
            "download_url": "https://vise.website/api/v1/mods/leonida-fpv/download"
        });
        let vh_rec = install_hub_package(&runner, &vh_item, &vh_path).unwrap();
        assert_eq!(
            vh_rec.files,
            vec!["plugins/LeonidaFPV.asi", "plugins/LeonidaFPV.ini"]
        );
        assert_eq!(vh_rec.skipped_files.len(), 2);
        assert!(runner.join("plugins/LeonidaFPV.asi").is_file());
        assert!(!runner.join("Larp").exists());

        // 3. Tampered ledger entry attempting traversal cannot remove outside files
        let outside = tmp.path().join("untouched.luau");
        fs::write(&outside, b"safe").unwrap();
        let mut ledger = load_ledger(&runner).unwrap();
        ledger
            .get_mut("leonida-fpv")
            .unwrap()
            .files
            .push("../untouched.luau".to_string());
        write_ledger_atomic(&runner, &ledger).unwrap();
        assert!(uninstall_hub_mod(&runner, "leonida-fpv").is_err());
        assert_eq!(fs::read(&outside).unwrap(), b"safe");
        assert!(runner.join("plugins/LeonidaFPV.asi").is_file());
    }
}
