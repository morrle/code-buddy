use std::path::Path;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=../.git/HEAD");
    println!("cargo:rerun-if-changed=../VERSION");

    // Single source of truth: repository root `VERSION` file (falls back to
    // CARGO_PKG_VERSION when built outside the full repository tree).
    let pkg_version = std::env::var("CARGO_PKG_VERSION").unwrap_or_else(|_| "0.0.0".to_string());
    let version_path = Path::new("../VERSION");
    let app_version = std::fs::read_to_string(version_path)
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| pkg_version.clone());

    if version_path.exists() && app_version != pkg_version {
        println!(
            "cargo:warning=Root VERSION ({app_version}) differs from cli/Cargo.toml ({pkg_version}); run `python3 scripts/release.py sync` to synchronize."
        );
    }
    println!("cargo:rustc-env=CB_APP_VERSION={app_version}");

    let git_hash = Command::new("git")
        .args(["rev-parse", "--short", "HEAD"])
        .output()
        .ok()
        .filter(|o| o.status.success())
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "unknown".to_string());

    println!("cargo:rustc-env=CB_GIT_HASH={git_hash}");

    let target = std::env::var("TARGET").unwrap_or_else(|_| "unknown".to_string());
    println!("cargo:rustc-env=CB_BUILD_TARGET={target}");
}
