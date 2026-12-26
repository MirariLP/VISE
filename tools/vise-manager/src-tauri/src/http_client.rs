use crate::models::{APP_VERSION, ViseError, ViseResult};
use reqwest::blocking::Client;
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::Path;
use std::time::Duration;

/// Build a blocking HTTP client backed by Windows Schannel (`native-tls`),
/// automatically respecting the Windows system trusted root certificate store
/// and user proxy configuration without bundled OpenSSL CA mismatches.
pub fn build_client(timeout_secs: u64) -> ViseResult<Client> {
    Client::builder()
        .user_agent(format!("VISE-Manager/{}", APP_VERSION))
        .connect_timeout(Duration::from_secs(15))
        .timeout(Duration::from_secs(timeout_secs))
        .build()
        .map_err(|e| ViseError::new("http", format!("Failed to initialize HTTP client: {}", e)))
}

pub fn download_to_file_verified(
    url: &str,
    dest: &Path,
    expected_sha256: Option<&str>,
    max_bytes: u64,
    timeout_secs: u64,
) -> ViseResult<(u64, String)> {
    let client = build_client(timeout_secs)?;
    let mut resp = client.get(url).send().map_err(|e| {
        let raw = e.to_string();
        let low = raw.to_ascii_lowercase();
        let hint = if low.contains("cert") || low.contains("expired") || low.contains("tls") {
            " (check your Windows date/time clock and Windows Update root certificates)"
        } else {
            ""
        };
        ViseError::new("http", format!("Download failed: {}{}", raw, hint))
    })?;
    if !resp.status().is_success() {
        return Err(ViseError::new(
            "http",
            format!("HTTP {} while downloading {}", resp.status().as_u16(), url),
        ));
    }
    if let Some(len) = resp.content_length() {
        if len > max_bytes {
            return Err(ViseError::new(
                "http",
                format!("Download exceeds maximum allowed size ({} bytes).", max_bytes),
            ));
        }
    }
    if let Some(parent) = dest.parent() {
        fs::create_dir_all(parent)?;
    }
    let tmp = dest.with_file_name(format!(
        "{}.part",
        dest.file_name().and_then(|s| s.to_str()).unwrap_or("download")
    ));
    let mut file = File::create(&tmp)?;
    let mut hasher = Sha256::new();
    let mut total: u64 = 0;
    let mut buf = [0u8; 64 * 1024];
    loop {
        let n = resp
            .read(&mut buf)
            .map_err(|e| ViseError::new("http", format!("Network read error: {}", e)))?;
        if n == 0 {
            break;
        }
        total += n as u64;
        if total > max_bytes {
            drop(file);
            let _ = fs::remove_file(&tmp);
            return Err(ViseError::new(
                "http",
                format!("Download exceeded {} byte safety limit.", max_bytes),
            ));
        }
        file.write_all(&buf[..n])?;
        hasher.update(&buf[..n]);
    }
    file.sync_all()?;
    drop(file);

    let actual_hex = hex::encode(hasher.finalize());
    if let Some(expected) = expected_sha256 {
        let norm = expected.trim().to_ascii_lowercase();
        if !norm.is_empty() && norm != actual_hex {
            let _ = fs::remove_file(&tmp);
            return Err(ViseError::new(
                "sha256",
                format!(
                    "SHA-256 verification failed (expected {}, got {}).",
                    norm, actual_hex
                ),
            ));
        }
    }
    if let Err(e) = fs::rename(&tmp, dest) {
        let _ = fs::remove_file(&tmp);
        return Err(e.into());
    }
    Ok((total, actual_hex))
}

pub fn sha256_file(path: &Path) -> ViseResult<String> {
    let mut f = File::open(path)?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 64 * 1024];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(hex::encode(hasher.finalize()))
}
