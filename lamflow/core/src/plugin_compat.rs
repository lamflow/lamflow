//! Machine-readable plugin compatibility contract, SemVer evaluation, host capability
//! bitmask/names, and `plugin.yaml` manifest validation.
//!
//! Enforced vs. informational metadata boundary:
//! - **Enforced** by `lamflow` installer/verifier and runtime loader:
//!   - `schema_version` (must be `1`)
//!   - `abi.core_abi_version` (must equal `ABI_VERSION`)
//!   - `abi.plugin_abi_version` (must equal `PLUGIN_ABI_VERSION`)
//!   - `abi.min_lamflow_version` (alias `abi.min_runtime_version`, compared via SemVer against
//!     the host Runtime version)
//!   - `abi.required_features` (every listed host capability must be supported by this host)
//! - **Informational** (validated structurally when present, never causes load/install rejection):
//!   - `abi.optional_features`
//!   - `platforms`, `sdk_provenance`, `dependencies`, `upstream`, `kernels`

use std::cmp::Ordering;
use std::collections::BTreeSet;
use std::fmt;

use serde::{Deserialize, Serialize};

use crate::ffi::ABI_VERSION;
use crate::plugin_host::PLUGIN_ABI_VERSION;

/// Current canonical `plugin.yaml` manifest schema version.
pub const PLUGIN_MANIFEST_SCHEMA_VERSION: u32 = 1;

/// Host Runtime SemVer string (sourced from `lamflow` crate package version).
pub const HOST_RUNTIME_VERSION: &str = env!("CARGO_PKG_VERSION");

/// Host capability bitmask constants (mirrored verbatim in `include/lamflow/plugin.h`).
/// Bit assignments are strictly additive and never reused.
pub const HOST_FEATURE_KERNEL_HOOKS: u64 = 1 << 0;
pub const HOST_FEATURE_STREAMING_CONTINUE: u64 = 1 << 1;
pub const HOST_FEATURE_GPU_BUFFER_V1: u64 = 1 << 2;
pub const HOST_FEATURE_STICKY_INPUTS: u64 = 1 << 3;
pub const HOST_FEATURE_DEADLINE_BATCHING: u64 = 1 << 4;
pub const HOST_FEATURE_LIVE_OPTIONS: u64 = 1 << 5;
pub const HOST_FEATURE_GRAPH_RESET: u64 = 1 << 6;
pub const HOST_FEATURE_CONDITIONAL_ROUTING: u64 = 1 << 7;
pub const HOST_FEATURE_BACK_EDGES: u64 = 1 << 8;
pub const HOST_FEATURE_CUSTOM_TYPE_REGISTRY: u64 = 1 << 9;

/// Metadata descriptor for a canonical LamFlow host capability.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HostFeature {
    pub bit: u64,
    pub name: &'static str,
    pub introduced_in: &'static str,
    pub summary: &'static str,
}

/// Complete table of host features supported by this Runtime build.
pub const HOST_FEATURES: &[HostFeature] = &[
    HostFeature {
        bit: HOST_FEATURE_KERNEL_HOOKS,
        name: "kernel_hooks",
        introduced_in: "0.8.0",
        summary: "LamFlowKernelHooks additive registration (on_options_updated)",
    },
    HostFeature {
        bit: HOST_FEATURE_STREAMING_CONTINUE,
        name: "streaming_continue",
        introduced_in: "0.7.0",
        summary: "Cooperative streaming continuation (lamflow_ctx_request_continue)",
    },
    HostFeature {
        bit: HOST_FEATURE_GPU_BUFFER_V1,
        name: "gpu_buffer_v1",
        introduced_in: "0.8.0",
        summary: "Cross-plugin zero-copy LamFlowGpuBuffer ABI v1",
    },
    HostFeature {
        bit: HOST_FEATURE_STICKY_INPUTS,
        name: "sticky_inputs",
        introduced_in: "0.7.0",
        summary: "Sticky input port retention across multi-input invocations",
    },
    HostFeature {
        bit: HOST_FEATURE_DEADLINE_BATCHING,
        name: "deadline_batching",
        introduced_in: "0.7.0",
        summary: "Deadline-bounded batch input policy",
    },
    HostFeature {
        bit: HOST_FEATURE_LIVE_OPTIONS,
        name: "live_options",
        introduced_in: "0.8.0",
        summary: "Zero-downtime runtime node options control plane",
    },
    HostFeature {
        bit: HOST_FEATURE_GRAPH_RESET,
        name: "graph_reset",
        introduced_in: "0.5.1",
        summary: "Warm Graph::reset() retaining initialized kernel state/weights",
    },
    HostFeature {
        bit: HOST_FEATURE_CONDITIONAL_ROUTING,
        name: "conditional_routing",
        introduced_in: "0.5.0",
        summary: "Native metadata-driven type: route branching nodes",
    },
    HostFeature {
        bit: HOST_FEATURE_BACK_EDGES,
        name: "back_edges",
        introduced_in: "0.5.0",
        summary: "Native cyclic feedback edges (back_edges)",
    },
    HostFeature {
        bit: HOST_FEATURE_CUSTOM_TYPE_REGISTRY,
        name: "custom_type_registry",
        introduced_in: "0.5.0",
        summary: "Out-of-tree custom packet type registration",
    },
];

/// Bitmask of all host capabilities supported by this Runtime build.
pub const HOST_SUPPORTED_FEATURE_MASK: u64 = HOST_FEATURE_KERNEL_HOOKS
    | HOST_FEATURE_STREAMING_CONTINUE
    | HOST_FEATURE_GPU_BUFFER_V1
    | HOST_FEATURE_STICKY_INPUTS
    | HOST_FEATURE_DEADLINE_BATCHING
    | HOST_FEATURE_LIVE_OPTIONS
    | HOST_FEATURE_GRAPH_RESET
    | HOST_FEATURE_CONDITIONAL_ROUTING
    | HOST_FEATURE_BACK_EDGES
    | HOST_FEATURE_CUSTOM_TYPE_REGISTRY;

/// Return the host Runtime SemVer string (e.g. `"0.10.0"`).
pub const fn host_runtime_version() -> &'static str {
    HOST_RUNTIME_VERSION
}

/// Return the bitmask of host capabilities supported by this Runtime build.
pub const fn host_feature_mask() -> u64 {
    HOST_SUPPORTED_FEATURE_MASK
}

/// Return the full table of host capabilities supported by this Runtime build.
pub const fn host_supported_features() -> &'static [HostFeature] {
    HOST_FEATURES
}

/// Return the canonical list of supported host feature names.
pub fn host_supported_feature_names() -> Vec<&'static str> {
    HOST_FEATURES.iter().map(|f| f.name).collect()
}

/// Look up a canonical host feature descriptor by name.
pub fn find_host_feature_by_name(name: &str) -> Option<&'static HostFeature> {
    let trimmed = name.trim();
    HOST_FEATURES.iter().find(|f| f.name == trimmed)
}

/// Return true if this host supports the given canonical feature name.
pub fn host_supports_feature_name(name: &str) -> bool {
    find_host_feature_by_name(name)
        .map(|f| (HOST_SUPPORTED_FEATURE_MASK & f.bit) != 0)
        .unwrap_or(false)
}

/// Decode a host feature bitmask into human-readable names (plus hex tokens for unknown bits).
pub fn describe_feature_mask(mask: u64) -> Vec<String> {
    let mut names = Vec::new();
    let mut remaining = mask;
    for feat in HOST_FEATURES {
        if (remaining & feat.bit) != 0 {
            names.push(feat.name.to_string());
            remaining &= !feat.bit;
        }
    }
    if remaining != 0 {
        for bit_idx in 0..64u32 {
            let bit = 1u64 << bit_idx;
            if (remaining & bit) != 0 {
                names.push(format!("unknown_feature_bit_{bit_idx} ({bit:#x})"));
            }
        }
    }
    names
}

// ---------------------------------------------------------------- SemVer

/// Strict SemVer 2.0.0 tuple (ignoring optional `+build` metadata in precedence).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SemVer {
    pub major: u64,
    pub minor: u64,
    pub patch: u64,
    pub pre: Option<String>,
}

impl fmt::Display for SemVer {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}.{}.{}", self.major, self.minor, self.patch)?;
        if let Some(pre) = &self.pre {
            write!(f, "-{pre}")?;
        }
        Ok(())
    }
}

fn is_numeric_ident(s: &str) -> bool {
    !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit())
}

fn compare_pre_identifiers(a: &str, b: &str) -> Ordering {
    let mut a_it = a.split('.');
    let mut b_it = b.split('.');
    loop {
        match (a_it.next(), b_it.next()) {
            (None, None) => return Ordering::Equal,
            (None, Some(_)) => return Ordering::Less,
            (Some(_), None) => return Ordering::Greater,
            (Some(ai), Some(bi)) => {
                if ai == bi {
                    continue;
                }
                // SemVer 2.0.0 §11.4: numeric identifiers compare numerically
                // (arbitrary precision, no u64 overflow fallback) and always have
                // lower precedence than alphanumeric identifiers.
                match (is_numeric_ident(ai), is_numeric_ident(bi)) {
                    (true, true) => {
                        let an = ai.trim_start_matches('0');
                        let bn = bi.trim_start_matches('0');
                        let ord = an.len().cmp(&bn.len()).then_with(|| an.cmp(bn));
                        if ord != Ordering::Equal {
                            return ord;
                        }
                    }
                    (true, false) => return Ordering::Less,
                    (false, true) => return Ordering::Greater,
                    (false, false) => return ai.cmp(bi),
                }
            }
        }
    }
}

impl Ord for SemVer {
    fn cmp(&self, other: &Self) -> Ordering {
        (self.major, self.minor, self.patch)
            .cmp(&(other.major, other.minor, other.patch))
            .then_with(|| match (&self.pre, &other.pre) {
                (None, None) => Ordering::Equal,
                (Some(_), None) => Ordering::Less,
                (None, Some(_)) => Ordering::Greater,
                (Some(a), Some(b)) => compare_pre_identifiers(a, b),
            })
    }
}

impl PartialOrd for SemVer {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}

/// Parse a strict SemVer 2.0.0 string (e.g. `"0.8.0"`, `"0.10.0-rc.1"`, `"1.0.0+build.1"`).
///
/// Enforces the full SemVer 2.0.0 grammar:
/// - No leading `v`/`V` prefix and no leading/trailing whitespace.
/// - Exactly three dot-separated numeric core components (`MAJOR.MINOR.PATCH`) with no leading zeroes.
/// - Optional `-pre` with non-empty dot-separated `[0-9A-Za-z-]+` identifiers; numeric pre-release
///   identifiers must not contain leading zeroes.
/// - Optional `+build` with non-empty dot-separated `[0-9A-Za-z-]+` identifiers (ignored in precedence).
pub fn parse_semver(raw: &str) -> std::result::Result<SemVer, String> {
    if raw.is_empty() {
        return Err("version string must not be empty".to_string());
    }
    if raw.bytes().any(|b| b.is_ascii_whitespace()) {
        return Err(format!(
            "invalid SemVer 2.0.0 `{raw}` (whitespace is not permitted)"
        ));
    }
    let without_build = match raw.split_once('+') {
        Some((head, build)) => {
            if build.is_empty()
                || build.split('.').any(|seg| {
                    seg.is_empty() || !seg.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
                })
            {
                return Err(format!(
                    "invalid SemVer 2.0.0 build metadata in version `{raw}`"
                ));
            }
            head
        }
        None => raw,
    };
    let (core, pre) = match without_build.split_once('-') {
        Some((c, p)) => {
            if p.is_empty() {
                return Err(format!(
                    "invalid SemVer 2.0.0 pre-release identifier in version `{raw}`"
                ));
            }
            for seg in p.split('.') {
                if seg.is_empty() || !seg.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') {
                    return Err(format!(
                        "invalid SemVer 2.0.0 pre-release identifier `{seg}` in version `{raw}`"
                    ));
                }
                if is_numeric_ident(seg) && seg.len() > 1 && seg.starts_with('0') {
                    return Err(format!(
                        "invalid SemVer 2.0.0 numeric pre-release identifier `{seg}` with leading zero in version `{raw}`"
                    ));
                }
            }
            (c, Some(p.to_string()))
        }
        None => (without_build, None),
    };
    let mut parts = core.split('.');
    let Some(maj_s) = parts.next() else {
        return Err(format!(
            "invalid SemVer 2.0.0 `{raw}` (expected MAJOR.MINOR.PATCH)"
        ));
    };
    let Some(min_s) = parts.next() else {
        return Err(format!(
            "invalid SemVer 2.0.0 `{raw}` (expected MAJOR.MINOR.PATCH)"
        ));
    };
    let Some(pat_s) = parts.next() else {
        return Err(format!(
            "invalid SemVer 2.0.0 `{raw}` (expected MAJOR.MINOR.PATCH)"
        ));
    };
    if parts.next().is_some() {
        return Err(format!(
            "invalid SemVer 2.0.0 `{raw}` (expected exactly three numeric components)"
        ));
    }
    let parse_part = |s: &str| -> std::result::Result<u64, String> {
        if s.is_empty() || !s.bytes().all(|b| b.is_ascii_digit()) {
            return Err(format!(
                "invalid SemVer 2.0.0 numeric component `{s}` in version `{raw}`"
            ));
        }
        if s.len() > 1 && s.starts_with('0') {
            return Err(format!(
                "invalid SemVer 2.0.0 numeric component `{s}` with leading zero in version `{raw}`"
            ));
        }
        s.parse::<u64>()
            .map_err(|_| format!("numeric overflow in version `{raw}`"))
    };
    Ok(SemVer {
        major: parse_part(maj_s)?,
        minor: parse_part(min_s)?,
        patch: parse_part(pat_s)?,
        pre,
    })
}

/// Verify that `host_runtime >= min_runtime` using SemVer ordering.
pub fn check_min_runtime_version(
    subject: &str,
    min_runtime: &str,
    host_runtime: &str,
) -> std::result::Result<(), String> {
    let min_v = parse_semver(min_runtime).map_err(|err| {
        format!("{subject} declares invalid minimum Runtime version `{min_runtime}`: {err}")
    })?;
    let host_v = parse_semver(host_runtime).map_err(|err| {
        format!("host Runtime version `{host_runtime}` is not valid SemVer: {err}")
    })?;
    if host_v < min_v {
        return Err(format!(
            "{subject} requires minimum LamFlow Runtime {min_v}, but host Runtime is {host_v}"
        ));
    }
    Ok(())
}

/// Verify that every required feature bit in `required_mask` is set in `host_mask`.
pub fn check_required_feature_mask(
    subject: &str,
    required_mask: u64,
    host_mask: u64,
    host_runtime: &str,
) -> std::result::Result<(), String> {
    let missing = required_mask & !host_mask;
    if missing != 0 {
        let missing_names = describe_feature_mask(missing);
        return Err(format!(
            "{subject} requires unavailable host feature(s) [{}] (required mask {required_mask:#x}, host Runtime {host_runtime} supports mask {host_mask:#x})",
            missing_names.join(", ")
        ));
    }
    Ok(())
}

/// Verify that every feature name in `required` is supported by `host_mask`.
pub fn check_required_feature_names(
    subject: &str,
    required: &[String],
    host_mask: u64,
    host_runtime: &str,
) -> std::result::Result<(), String> {
    let mut missing = Vec::new();
    for raw in required {
        let name = raw.trim();
        if name.is_empty() {
            return Err(format!(
                "{subject} declares an empty feature name in required_features"
            ));
        }
        let supported = find_host_feature_by_name(name)
            .map(|f| (host_mask & f.bit) != 0)
            .unwrap_or(false);
        if !supported {
            missing.push(name.to_string());
        }
    }
    if !missing.is_empty() {
        let supported_list: Vec<&str> = HOST_FEATURES
            .iter()
            .filter(|f| (host_mask & f.bit) != 0)
            .map(|f| f.name)
            .collect();
        return Err(format!(
            "{subject} requires unavailable host feature(s) [{}] (host Runtime {host_runtime} supports: [{}])",
            missing.join(", "),
            supported_list.join(", ")
        ));
    }
    Ok(())
}

/// Parse a comma-separated C feature-name list (e.g. `"kernel_hooks,gpu_buffer_v1"`).
pub fn parse_feature_name_csv(raw: &str) -> Vec<String> {
    raw.split(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(ToOwned::to_owned)
        .collect()
}

// ---------------------------------------------------------------- plugin.yaml manifest

/// Canonical `plugin.yaml` compatibility declaration (schema_version = 1).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PluginManifest {
    pub schema_version: u32,
    pub name: String,
    #[serde(default)]
    pub version: Option<String>,
    #[serde(default)]
    pub license: Option<String>,
    #[serde(default)]
    pub repository: Option<String>,
    #[serde(default)]
    pub description: Option<String>,
    pub abi: PluginAbiDeclaration,
    #[serde(default)]
    pub library_target: Option<String>,
    #[serde(default)]
    pub static_library_target: Option<String>,
    /// Informational platform support claims (`declared` | `built` | `runtime_tested`).
    #[serde(default)]
    pub platforms: Vec<PluginPlatformClaim>,
    /// Informational SDK provenance used to build the plugin artifact.
    #[serde(default)]
    pub sdk_provenance: Option<PluginSdkProvenance>,
    /// Informational external runtime library dependency declarations.
    #[serde(default)]
    pub dependencies: Vec<PluginDependency>,
}

/// Compatibility requirements under `abi:` in `plugin.yaml`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PluginAbiDeclaration {
    /// Enforced: required Core ABI version (currently 6).
    pub core_abi_version: u32,
    /// Enforced: required Plugin ABI version (currently 3).
    pub plugin_abi_version: u32,
    /// Enforced when present: minimum supported LamFlow Runtime SemVer (canonical field).
    #[serde(default)]
    pub min_lamflow_version: Option<String>,
    /// Enforced alias for `min_lamflow_version`. If both are specified they must agree.
    #[serde(default)]
    pub min_runtime_version: Option<String>,
    /// Enforced: host features required for correct operation.
    #[serde(default)]
    pub required_features: Vec<String>,
    /// Informational: host features used opportunistically when present (never causes rejection).
    #[serde(default)]
    pub optional_features: Vec<String>,
}

/// Informational platform qualification claim in `plugin.yaml`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PluginPlatformClaim {
    pub target: String,
    #[serde(default)]
    pub status: Option<String>,
    #[serde(default)]
    pub toolchain: Option<String>,
}

/// Informational SDK build provenance in `plugin.yaml`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PluginSdkProvenance {
    #[serde(default)]
    pub sdk_version: Option<String>,
    #[serde(default)]
    pub sdk_artifact: Option<String>,
    #[serde(default)]
    pub source_commit: Option<String>,
}

/// Informational external runtime library dependency in `plugin.yaml`.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PluginDependency {
    pub name: String,
    #[serde(default)]
    pub version_range: Option<String>,
    #[serde(default)]
    pub abi: Option<String>,
}

/// Outcome of validating a `plugin.yaml` against a host Runtime.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct PluginManifestValidation {
    pub plugin_name: String,
    pub schema_version: u32,
    pub core_abi_version: u32,
    pub plugin_abi_version: u32,
    pub min_lamflow_version: Option<String>,
    pub required_features: Vec<String>,
    pub optional_features: Vec<String>,
    pub missing_optional_features: Vec<String>,
    /// Non-fatal migration/informational notices (e.g. omitted `min_lamflow_version`).
    pub warnings: Vec<String>,
}

impl PluginAbiDeclaration {
    /// Resolve the canonical minimum Runtime version, rejecting contradictory aliases.
    pub fn resolved_min_runtime(&self, subject: &str) -> std::result::Result<Option<&str>, String> {
        match (
            self.min_lamflow_version.as_deref(),
            self.min_runtime_version.as_deref(),
        ) {
            (Some(a), Some(b)) => {
                let va = parse_semver(a).map_err(|e| {
                    format!("{subject} has invalid abi.min_lamflow_version `{a}`: {e}")
                })?;
                let vb = parse_semver(b).map_err(|e| {
                    format!("{subject} has invalid abi.min_runtime_version `{b}`: {e}")
                })?;
                if va != vb {
                    return Err(format!(
                        "{subject} declares conflicting abi.min_lamflow_version (`{a}`) and abi.min_runtime_version (`{b}`)"
                    ));
                }
                Ok(Some(a))
            }
            (Some(a), None) => Ok(Some(a)),
            (None, Some(b)) => Ok(Some(b)),
            (None, None) => Ok(None),
        }
    }
}

/// Parse a `plugin.yaml` string into a typed [`PluginManifest`].
pub fn parse_plugin_yaml(yaml: &str) -> std::result::Result<PluginManifest, String> {
    serde_yaml::from_str::<PluginManifest>(yaml)
        .map_err(|err| format!("failed to parse plugin.yaml: {err}"))
}

/// Validate a parsed [`PluginManifest`] against the current host Runtime.
pub fn validate_plugin_manifest(
    manifest: &PluginManifest,
) -> std::result::Result<PluginManifestValidation, String> {
    validate_plugin_manifest_for_host(
        manifest,
        ABI_VERSION,
        PLUGIN_ABI_VERSION,
        HOST_RUNTIME_VERSION,
        HOST_SUPPORTED_FEATURE_MASK,
    )
}

/// Validate a parsed [`PluginManifest`] against explicit host parameters (enables deterministic
/// minimum-Runtime and missing-feature unit tests).
pub fn validate_plugin_manifest_for_host(
    manifest: &PluginManifest,
    host_core_abi: u32,
    host_plugin_abi: u32,
    host_runtime: &str,
    host_feature_mask: u64,
) -> std::result::Result<PluginManifestValidation, String> {
    if manifest.schema_version != PLUGIN_MANIFEST_SCHEMA_VERSION {
        return Err(format!(
            "unsupported plugin.yaml schema_version {} (expected {PLUGIN_MANIFEST_SCHEMA_VERSION})",
            manifest.schema_version
        ));
    }
    let name = manifest.name.trim();
    if name.is_empty() {
        return Err("plugin.yaml field `name` must not be empty".to_string());
    }
    let subject = format!("plugin `{name}`");

    if manifest.abi.core_abi_version != host_core_abi {
        return Err(format!(
            "{subject} targets Core ABI {}, incompatible with host Core ABI {host_core_abi}",
            manifest.abi.core_abi_version
        ));
    }
    if manifest.abi.plugin_abi_version != host_plugin_abi {
        return Err(format!(
            "{subject} targets Plugin ABI {}, incompatible with host Plugin ABI {host_plugin_abi}",
            manifest.abi.plugin_abi_version
        ));
    }

    let mut warnings = Vec::new();
    let min_runtime = manifest.abi.resolved_min_runtime(&subject)?;
    match min_runtime {
        Some(min_ver) => {
            check_min_runtime_version(&subject, min_ver, host_runtime)?;
        }
        None => {
            warnings.push(format!(
                "{subject} omits abi.min_lamflow_version; Runtime version compatibility is unverified (legacy migration policy)"
            ));
        }
    }

    let mut seen_req = BTreeSet::new();
    let mut normalized_req = Vec::new();
    for feat in &manifest.abi.required_features {
        let trimmed = feat.trim();
        if trimmed.is_empty() {
            return Err(format!(
                "{subject} declares an empty entry in abi.required_features"
            ));
        }
        if seen_req.insert(trimmed.to_string()) {
            normalized_req.push(trimmed.to_string());
        }
    }
    check_required_feature_names(&subject, &normalized_req, host_feature_mask, host_runtime)?;

    let mut normalized_opt = Vec::new();
    let mut missing_opt = Vec::new();
    let mut seen_opt = BTreeSet::new();
    for feat in &manifest.abi.optional_features {
        let trimmed = feat.trim();
        if trimmed.is_empty() {
            continue;
        }
        if seen_opt.insert(trimmed.to_string()) {
            normalized_opt.push(trimmed.to_string());
            let supported = find_host_feature_by_name(trimmed)
                .map(|f| (host_feature_mask & f.bit) != 0)
                .unwrap_or(false);
            if !supported {
                missing_opt.push(trimmed.to_string());
            }
        }
    }

    for p in &manifest.platforms {
        if let Some(status) = p.status.as_deref() {
            if !matches!(status, "declared" | "built" | "runtime_tested") {
                return Err(format!(
                    "{subject} platform `{}` has invalid status `{status}` (expected declared, built, or runtime_tested)",
                    p.target
                ));
            }
        }
    }

    Ok(PluginManifestValidation {
        plugin_name: name.to_string(),
        schema_version: manifest.schema_version,
        core_abi_version: manifest.abi.core_abi_version,
        plugin_abi_version: manifest.abi.plugin_abi_version,
        min_lamflow_version: min_runtime.map(ToOwned::to_owned),
        required_features: normalized_req,
        optional_features: normalized_opt,
        missing_optional_features: missing_opt,
        warnings,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn semver_2_0_0_strict_parsing_and_precedence() {
        // Core & SemVer 2.0.0 §11 precedence chain
        let ordered = [
            "0.5.0",
            "0.5.1",
            "0.9.9",
            "0.10.0-alpha.2",
            "0.10.0-alpha.10",
            "0.10.0-rc.1",
            "0.10.0",
            "1.0.0-alpha",
            "1.0.0-alpha.1",
            "1.0.0-alpha.beta",
            "1.0.0-beta",
            "1.0.0-beta.2",
            "1.0.0-beta.11",
            "1.0.0-rc.1",
            "1.0.0",
        ];
        for win in ordered.windows(2) {
            let a = parse_semver(win[0]).unwrap();
            let b = parse_semver(win[1]).unwrap();
            assert!(a < b, "expected {} < {}", win[0], win[1]);
        }

        // Build metadata is ignored for precedence; leading zeros allowed in build metadata
        assert_eq!(
            parse_semver("0.10.0").unwrap(),
            parse_semver("0.10.0+build.001").unwrap()
        );
        assert_eq!(
            parse_semver("1.0.0-alpha.0+001").unwrap(),
            parse_semver("1.0.0-alpha.0+20130313144700").unwrap()
        );

        // Alphanumeric pre-release identifiers may start with 0 (SemVer 2.0.0 §9)
        assert!(parse_semver("1.0.0-01a").is_ok());
        assert!(parse_semver("1.0.0-0-1").is_ok());
        assert!(parse_semver("1.0.0-0").unwrap() < parse_semver("1.0.0-01a").unwrap());

        // Numeric pre-release comparison handles arbitrarily large integers without u64 overflow
        assert!(
            parse_semver("1.0.0-99999999999999999999").unwrap()
                < parse_semver("1.0.0-100000000000000000000").unwrap()
        );

        // Strict rejections per SemVer 2.0.0 BNF
        let invalid = [
            "",
            " ",
            " 0.10.0",
            "0.10.0 ",
            "v0.10.0",
            "V0.10.0",
            "+1.0.0",
            "0.10",
            "0.10.0.1",
            "abc.1.0",
            "01.2.3",
            "1.02.3",
            "1.2.03",
            "00.0.0",
            "0.10.0-",
            "0.10.0-01",
            "0.10.0-00",
            "0.10.0-alpha.01",
            "0.10.0-alpha..1",
            "0.10.0-.alpha",
            "0.10.0-alpha.",
            "0.10.0+",
            "0.10.0+a..b",
            "0.10.0+.1",
            "0.10.0+1.",
            "0.10.0+a+b",
            "0.10.0+bad_char",
        ];
        for bad in invalid {
            assert!(
                parse_semver(bad).is_err(),
                "expected strict SemVer 2.0.0 rejection for {bad:?}"
            );
        }
    }

    #[test]
    fn rejects_newer_min_runtime_and_allows_absent_optional_features() {
        let yaml = concat!(
            "schema_version: 1\n",
            "name: future-plugin\n",
            "version: 1.0.0\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.11.0\"\n",
            "  required_features:\n",
            "    - kernel_hooks\n",
            "  optional_features:\n",
            "    - future_optional_cap\n",
        );
        let manifest = parse_plugin_yaml(yaml).unwrap();
        let err = validate_plugin_manifest_for_host(
            &manifest,
            6,
            3,
            "0.10.0",
            HOST_SUPPORTED_FEATURE_MASK,
        )
        .unwrap_err();
        assert!(
            err.contains("0.11.0") && err.contains("0.10.0"),
            "err={err}"
        );

        let ok = validate_plugin_manifest_for_host(
            &manifest,
            6,
            3,
            "0.11.0",
            HOST_SUPPORTED_FEATURE_MASK,
        )
        .unwrap();
        assert_eq!(ok.missing_optional_features, vec!["future_optional_cap"]);
        assert!(ok.warnings.is_empty());
    }

    #[test]
    fn rejects_missing_required_feature_with_actionable_names() {
        let yaml = concat!(
            "schema_version: 1\n",
            "name: hooks-plugin\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.8.0\"\n",
            "  required_features:\n",
            "    - kernel_hooks\n",
            "    - gpu_buffer_v1\n",
        );
        let manifest = parse_plugin_yaml(yaml).unwrap();
        let err =
            validate_plugin_manifest_for_host(&manifest, 6, 3, "0.10.0", HOST_FEATURE_KERNEL_HOOKS)
                .unwrap_err();
        assert!(err.contains("gpu_buffer_v1"), "err={err}");
        assert!(
            !err.contains("unavailable host feature(s) [kernel_hooks"),
            "err={err}"
        );
    }

    #[test]
    fn legacy_manifest_without_min_runtime_emits_explicit_warning() {
        let yaml = concat!(
            "schema_version: 1\n",
            "name: legacy-plugin\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
        );
        let manifest = parse_plugin_yaml(yaml).unwrap();
        let report = validate_plugin_manifest(&manifest).unwrap();
        assert_eq!(report.min_lamflow_version, None);
        assert!(report
            .warnings
            .iter()
            .any(|w| w.contains("omits abi.min_lamflow_version")));
    }

    #[test]
    fn validates_official_plugin_yaml_with_platforms_provenance_and_deps() {
        let yaml = concat!(
            "schema_version: 1\n",
            "name: lamflow-onnx\n",
            "version: 0.9.0\n",
            "license: Apache-2.0\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.5.1\"\n",
            "  required_features:\n",
            "    - gpu_buffer_v1\n",
            "  optional_features:\n",
            "    - kernel_hooks\n",
            "    - nonexistent_future_opt\n",
            "platforms:\n",
            "  - target: linux-x86_64\n",
            "    status: runtime_tested\n",
            "    toolchain: gcc-12\n",
            "sdk_provenance:\n",
            "  sdk_version: \"0.10.0\"\n",
            "dependencies:\n",
            "  - name: onnxruntime\n",
            "    version_range: \">=1.18,<2.0\"\n",
        );
        let manifest = parse_plugin_yaml(yaml).unwrap();
        let report = validate_plugin_manifest(&manifest).unwrap();
        assert_eq!(report.plugin_name, "lamflow-onnx");
        assert_eq!(report.min_lamflow_version.as_deref(), Some("0.5.1"));
        assert_eq!(report.required_features, vec!["gpu_buffer_v1"]);
        assert_eq!(
            report.missing_optional_features,
            vec!["nonexistent_future_opt"]
        );
        assert!(report.warnings.is_empty());
    }

    #[test]
    fn rejects_conflicting_min_runtime_aliases_and_bad_platform_status() {
        let conflict = concat!(
            "schema_version: 1\n",
            "name: conflict-plugin\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.7.0\"\n",
            "  min_runtime_version: \"0.8.0\"\n",
        );
        let err = validate_plugin_manifest(&parse_plugin_yaml(conflict).unwrap()).unwrap_err();
        assert!(err.contains("conflicting"), "err={err}");

        let bad_status = concat!(
            "schema_version: 1\n",
            "name: bad-plat\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.7.0\"\n",
            "platforms:\n",
            "  - target: linux-x86_64\n",
            "    status: magic\n",
        );
        let err = validate_plugin_manifest(&parse_plugin_yaml(bad_status).unwrap()).unwrap_err();
        assert!(err.contains("invalid status"), "err={err}");
    }

    #[test]
    fn feature_mask_diagnostics_decode_known_and_unknown_bits() {
        let missing = HOST_FEATURE_GPU_BUFFER_V1 | (1u64 << 61);
        let err = check_required_feature_mask("plugin test.so", missing, 0, "0.10.0").unwrap_err();
        assert!(err.contains("gpu_buffer_v1"), "err={err}");
        assert!(err.contains("unknown_feature_bit_61"), "err={err}");
    }
}
