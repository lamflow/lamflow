use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{Read, Write};
use std::net::TcpListener;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::thread;

use flate2::write::GzEncoder;
use flate2::Compression;
use serde_json::json;
use sha2::{Digest, Sha256};

static NEXT_ID: AtomicU64 = AtomicU64::new(0);

fn temp_dir(prefix: &str) -> PathBuf {
    let nonce = std::process::id() as u64 * 1_000_003 + NEXT_ID.fetch_add(1, Ordering::Relaxed);
    let dir = std::env::temp_dir().join(format!("lamflow-{prefix}-{nonce}"));
    fs::create_dir_all(&dir).unwrap();
    dir
}

#[cfg(unix)]
fn host_target() -> String {
    match (std::env::consts::OS, std::env::consts::ARCH) {
        ("linux", "x86_64") => "linux-x86_64".to_string(),
        ("linux", "aarch64") => "linux-aarch64".to_string(),
        ("macos", "aarch64") => "macos-arm64".to_string(),
        ("macos", "x86_64") => "macos-x86_64".to_string(),
        ("windows", "x86_64") => "windows-x86_64".to_string(),
        ("windows", "aarch64") => "windows-arm64".to_string(),
        (os, arch) => format!("{os}-{arch}"),
    }
}

fn sha256_file(path: &Path) -> String {
    let bytes = fs::read(path).unwrap();
    let digest = Sha256::digest(&bytes);
    let mut out = String::with_capacity(64);
    for b in digest {
        out.push_str(&format!("{b:02x}"));
    }
    out
}

#[cfg(unix)]
fn compile_c_plugin(dir: &Path, lib_name: &str, kernel_name: &str, plugin_abi: u32) -> PathBuf {
    let src_path = dir.join(format!("{lib_name}.c"));
    let out_path = dir.join(lib_name);
    let source = format!(
        "#include \"lamflow/flow.h\"\n\
         #include \"lamflow/plugin.h\"\n\
         static LamFlowStatus process(void *self, LamFlowContext *ctx) {{ (void)self; (void)ctx; return LAMFLOW_OK; }}\n\
         static LamFlowKernelVTable vtable = {{ NULL, NULL, NULL, NULL, process, NULL, NULL, NULL }};\n\
         uint32_t lamflow_kernel_plugin_abi_version(void) {{ return {plugin_abi}u; }}\n\
         uint32_t lamflow_kernel_plugin_core_abi_version(void) {{ return LAMFLOW_ABI_VERSION; }}\n\
         LamFlowStatus lamflow_kernel_plugin_register(const LamFlowKernelPluginApi *api) {{\n\
           if (api == NULL || api->struct_size < sizeof(*api)) return LAMFLOW_ERR_ABI;\n\
           return api->register_kernel(\"{kernel_name}\", &vtable, NULL, LAMFLOW_KERNEL_LANGUAGE_C);\n\
         }}\n"
    );
    fs::write(&src_path, source).unwrap();
    let include = Path::new(env!("CARGO_MANIFEST_DIR")).join("../include");
    let status = Command::new(std::env::var_os("CC").unwrap_or_else(|| "cc".into()))
        .arg("-shared")
        .arg("-fPIC")
        .arg("-std=c11")
        .arg(&src_path)
        .arg(format!("-I{}", include.display()))
        .arg("-o")
        .arg(&out_path)
        .status()
        .expect("system C compiler required");
    assert!(status.success(), "failed compiling test plugin C DSO");
    out_path
}

#[cfg(unix)]
fn build_tar_gz_bundle(
    out_path: &Path,
    stem: &str,
    manifest: &serde_json::Value,
    files: &[(&str, &[u8])],
) {
    let file = File::create(out_path).unwrap();
    let enc = GzEncoder::new(file, Compression::default());
    let mut builder = tar::Builder::new(enc);

    let manifest_bytes = serde_json::to_vec_pretty(manifest).unwrap();
    let mut header = tar::Header::new_gnu();
    header.set_size(manifest_bytes.len() as u64);
    header.set_mode(0o644);
    header.set_cksum();
    builder
        .append_data(
            &mut header,
            format!("{stem}/plugin.json"),
            &manifest_bytes[..],
        )
        .unwrap();

    for (rel, data) in files {
        let mut h = tar::Header::new_gnu();
        h.set_size(data.len() as u64);
        h.set_mode(0o755);
        h.set_cksum();
        builder
            .append_data(&mut h, format!("{stem}/{rel}"), *data)
            .unwrap();
    }
    builder.into_inner().unwrap().finish().unwrap();
}

fn build_zip_bundle(
    out_path: &Path,
    stem: &str,
    manifest: &serde_json::Value,
    files: &[(&str, &[u8])],
) {
    let file = File::create(out_path).unwrap();
    let mut writer = zip::ZipWriter::new(file);
    let options = zip::write::SimpleFileOptions::default()
        .compression_method(zip::CompressionMethod::Deflated);

    let manifest_bytes = serde_json::to_vec_pretty(manifest).unwrap();
    writer
        .start_file(format!("{stem}/plugin.json"), options)
        .unwrap();
    writer.write_all(&manifest_bytes).unwrap();

    for (rel, data) in files {
        writer.start_file(format!("{stem}/{rel}"), options).unwrap();
        writer.write_all(data).unwrap();
    }
    writer.finish().unwrap();
}

#[cfg(unix)]
#[test]
fn plugin_cli_full_lifecycle_search_install_discover_verify_remove() {
    let work = temp_dir("plugin-cli-e2e");
    let home = work.join("plugin-home");
    let build_dir = work.join("build");
    fs::create_dir_all(&build_dir).unwrap();

    let target = host_target();
    let lib_name = if cfg!(target_os = "macos") {
        "liblamflow_demo.dylib"
    } else {
        "liblamflow_demo.so"
    };
    let good_dso = compile_c_plugin(&build_dir, lib_name, "DemoInstalledKernel", 3);
    let good_bytes = fs::read(&good_dso).unwrap();

    let stem = format!("demo-plugin-v1.0.0-{target}");
    let archive_name = format!("{stem}.tar.gz");
    let archive_path = work.join(&archive_name);
    let manifest = json!({
        "schema_version": 1,
        "name": "demo-plugin",
        "version": "1.0.0",
        "tag": "v1.0.0",
        "target": target,
        "kind": "shared_plugin",
        "core_abi": 6,
        "plugin_abi": 3,
        "entrypoint": lib_name,
        "kernels": ["DemoInstalledKernel"],
        "license": "Apache-2.0",
        "description": "End-to-end test plugin"
    });
    build_tar_gz_bundle(&archive_path, &stem, &manifest, &[(lib_name, &good_bytes)]);
    let archive_sha = sha256_file(&archive_path);
    let archive_bytes = fs::read(&archive_path).unwrap();

    let bad_lib = if cfg!(target_os = "macos") {
        "liblamflow_bad.dylib"
    } else {
        "liblamflow_bad.so"
    };
    let bad_dso = compile_c_plugin(&build_dir, bad_lib, "BadAbiKernel", 2);
    let bad_bytes = fs::read(&bad_dso).unwrap();
    let bad_archive_path = work.join("bad-plugin-v1.0.0.tar.gz");
    let bad_manifest = json!({
        "schema_version": 1,
        "name": "bad-plugin",
        "version": "1.0.0",
        "tag": "v1.0.0",
        "target": target,
        "kind": "shared_plugin",
        "core_abi": 6,
        "plugin_abi": 3,
        "entrypoint": bad_lib,
        "kernels": ["BadAbiKernel"]
    });
    build_tar_gz_bundle(
        &bad_archive_path,
        "bad-plugin-v1.0.0",
        &bad_manifest,
        &[(bad_lib, &bad_bytes)],
    );
    let bad_sha = sha256_file(&bad_archive_path);
    let bad_archive_bytes = fs::read(&bad_archive_path).unwrap();

    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let base_url = format!("http://{addr}");
    let catalog = json!({
        "schema_version": 1,
        "core_abi": 6,
        "plugin_abi": 3,
        "plugins": [
            {
                "name": "demo-plugin",
                "repo": "lamflow/demo-plugin",
                "description": "Demo vision inference plugin",
                "license": "Apache-2.0",
                "latest": "v1.0.0",
                "kernels": ["DemoInstalledKernel"],
                "releases": {
                    "v1.0.0": {
                        "core_abi": 6,
                        "plugin_abi": 3,
                        "targets": {
                            &target: {
                                "kind": "shared_plugin",
                                "url": format!("{base_url}/archives/good.tar.gz"),
                                "sha256": archive_sha
                            }
                        }
                    }
                }
            },
            {
                "name": "tampered-plugin",
                "repo": "lamflow/demo-plugin",
                "description": "Plugin with wrong digest",
                "latest": "v1.0.0",
                "kernels": ["TamperedKernel"],
                "releases": {
                    "v1.0.0": {
                        "core_abi": 6,
                        "plugin_abi": 3,
                        "targets": {
                            &target: {
                                "kind": "shared_plugin",
                                "url": format!("{base_url}/archives/good.tar.gz"),
                                "sha256": "0000000000000000000000000000000000000000000000000000000000000000"
                            }
                        }
                    }
                }
            },
            {
                "name": "bad-plugin",
                "repo": "lamflow/bad-plugin",
                "description": "Plugin with ABI v2 DSO",
                "latest": "v1.0.0",
                "kernels": ["BadAbiKernel"],
                "releases": {
                    "v1.0.0": {
                        "core_abi": 6,
                        "plugin_abi": 3,
                        "targets": {
                            &target: {
                                "kind": "shared_plugin",
                                "url": format!("{base_url}/archives/bad.tar.gz"),
                                "sha256": bad_sha
                            }
                        }
                    }
                }
            }
        ]
    });

    let mut routes: BTreeMap<String, Vec<u8>> = BTreeMap::new();
    routes.insert(
        "/plugins.json".to_string(),
        serde_json::to_vec(&catalog).unwrap(),
    );
    routes.insert("/archives/good.tar.gz".to_string(), archive_bytes.clone());
    routes.insert("/archives/bad.tar.gz".to_string(), bad_archive_bytes);
    routes.insert(
        format!("/lamflow/demo-plugin/releases/download/v1.0.0/{archive_name}"),
        archive_bytes,
    );
    routes.insert(
        "/lamflow/demo-plugin/releases/download/v1.0.0/SHA256SUMS.txt".to_string(),
        format!("{archive_sha}  {archive_name}\n").into_bytes(),
    );

    listener.set_nonblocking(true).unwrap();
    let stop = Arc::new(AtomicBool::new(false));
    let stop_flag = Arc::clone(&stop);
    let handle = thread::spawn(move || {
        while !stop_flag.load(Ordering::Relaxed) {
            match listener.accept() {
                Ok((mut stream, _)) => {
                    let _ = stream.set_nonblocking(false);
                    let mut req = [0u8; 4096];
                    let n = stream.read(&mut req).unwrap_or(0);
                    let text = String::from_utf8_lossy(&req[..n]);
                    let path = text
                        .lines()
                        .next()
                        .and_then(|line| line.split_whitespace().nth(1))
                        .unwrap_or("/")
                        .to_string();
                    if let Some(body) = routes.get(&path) {
                        let header = format!(
                            "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            body.len()
                        );
                        let _ = stream.write_all(header.as_bytes());
                        let _ = stream.write_all(body);
                    } else {
                        let header = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nnot found";
                        let _ = stream.write_all(header.as_bytes());
                    }
                    let _ = stream.flush();
                }
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                    thread::sleep(std::time::Duration::from_millis(5));
                }
                Err(_) => break,
            }
        }
    });

    let registry_url = format!("{base_url}/plugins.json");
    let exe = env!("CARGO_BIN_EXE_lamflow");

    // 1. Search catalog
    let out = Command::new(exe)
        .args([
            "plugin",
            "search",
            "vision",
            "--registry",
            &registry_url,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], true);
    assert_eq!(val["plugins"].as_array().unwrap().len(), 1);
    assert_eq!(val["plugins"][0]["name"], "demo-plugin");
    assert_eq!(val["plugins"][0]["host_supported"], true);

    // 2. Tampered SHA-256 fails closed
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "tampered-plugin",
            "--registry",
            &registry_url,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(!out.status.success());
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], false);
    assert!(val["error"].as_str().unwrap().contains("SHA-256 mismatch"));

    // 3. Incompatible ABI v2 DSO fails closed via isolated ABI probe
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "bad-plugin",
            "--registry",
            &registry_url,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(!out.status.success());
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], false);
    assert!(val["error"].as_str().unwrap().contains("ABI"));

    // 4. Install valid plugin from registry
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "demo-plugin",
            "--registry",
            &registry_url,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], true);
    assert_eq!(val["plugin"]["name"], "demo-plugin");
    assert_eq!(val["plugin"]["sha256"], archive_sha);

    // 5. Duplicate install without --force fails; with --force succeeds
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "demo-plugin",
            "--registry",
            &registry_url,
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(!out.status.success());
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "demo-plugin",
            "--registry",
            &registry_url,
            "--force",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");

    // 6. lamflow kernels auto-discovers plugin from LAMFLOW_PLUGIN_HOME alone
    let out = Command::new(exe)
        .args(["kernels", "--json", "--contracts"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .env_remove("LAMFLOW_KERNEL_PATH")
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(val["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .any(|k| k["name"] == "DemoInstalledKernel"));

    // 7. list & verify
    let out = Command::new(exe)
        .args(["plugin", "list", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["plugins"].as_array().unwrap().len(), 1);
    assert_eq!(val["plugins"][0]["present"], true);

    let out = Command::new(exe)
        .args(["plugin", "verify", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], true);

    // 8. Remove plugin -> kernels no longer sees it
    let out = Command::new(exe)
        .args(["plugin", "remove", "demo-plugin", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let out = Command::new(exe)
        .args(["kernels", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .env_remove("LAMFLOW_KERNEL_PATH")
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(!val["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .any(|k| k["name"] == "DemoInstalledKernel"));

    // 9. Direct github:owner/repo@tag install via SHA256SUMS.txt
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "github:lamflow/demo-plugin@v1.0.0",
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .env("LAMFLOW_GITHUB_BASE_URL", &base_url)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["plugin"]["source"], "github:lamflow/demo-plugin@v1.0.0");

    stop.store(true, Ordering::Relaxed);
    let _ = handle.join();
    let _ = fs::remove_dir_all(&work);
}

#[test]
fn plugin_cli_installs_and_verifies_local_zip_static_bundle() {
    let work = temp_dir("plugin-cli-zip");
    let home = work.join("plugin-home");
    let zip_path = work.join("demo-zip-static.zip");
    let zip_manifest = json!({
        "schema_version": 1,
        "name": "demo-zip-static",
        "version": "0.1.0",
        "tag": "v0.1.0",
        "target": "android-arm64",
        "kind": "static_lib",
        "core_abi": 6,
        "plugin_abi": 3,
        "kernels": ["StaticDemoKernel"]
    });
    build_zip_bundle(
        &zip_path,
        "demo-zip-v0.1.0",
        &zip_manifest,
        &[("lib/libdemo.a", b"!<arch>\n")],
    );
    let zip_sha = sha256_file(&zip_path);
    let exe = env!("CARGO_BIN_EXE_lamflow");

    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            zip_path.to_str().unwrap(),
            "--sha256",
            &zip_sha,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["plugin"]["name"], "demo-zip-static");
    assert_eq!(val["plugin"]["kind"], "static_lib");

    let out = Command::new(exe)
        .args(["plugin", "verify", "demo-zip-static", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], true);

    let out = Command::new(exe)
        .args(["plugin", "remove", "demo-zip-static", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let _ = fs::remove_dir_all(&work);
}

#[cfg(unix)]
fn compile_c_plugin_with_probes(
    dir: &Path,
    lib_name: &str,
    kernel_name: &str,
    min_runtime: Option<&str>,
    required_mask: Option<u64>,
    required_names: Option<&str>,
) -> PathBuf {
    let src_path = dir.join(format!("{lib_name}.c"));
    let out_path = dir.join(lib_name);
    let mut extra = String::new();
    if let Some(ver) = min_runtime {
        extra.push_str(&format!(
            "const char* lamflow_kernel_plugin_min_runtime_version(void) {{ return \"{ver}\"; }}\n"
        ));
    }
    if let Some(mask) = required_mask {
        extra.push_str(&format!(
            "uint64_t lamflow_kernel_plugin_required_features(void) {{ return {mask}ULL; }}\n"
        ));
    }
    if let Some(names) = required_names {
        extra.push_str(&format!(
            "const char* lamflow_kernel_plugin_required_feature_names(void) {{ return \"{names}\"; }}\n"
        ));
    }
    let source = format!(
        "#include \"lamflow/flow.h\"\n\
         #include \"lamflow/plugin.h\"\n\
         static LamFlowStatus process(void *self, LamFlowContext *ctx) {{ (void)self; (void)ctx; return LAMFLOW_OK; }}\n\
         static LamFlowKernelVTable vtable = {{ NULL, NULL, NULL, NULL, process, NULL, NULL, NULL }};\n\
         uint32_t lamflow_kernel_plugin_abi_version(void) {{ return LAMFLOW_KERNEL_PLUGIN_ABI_VERSION; }}\n\
         uint32_t lamflow_kernel_plugin_core_abi_version(void) {{ return LAMFLOW_ABI_VERSION; }}\n\
         {extra}\
         LamFlowStatus lamflow_kernel_plugin_register(const LamFlowKernelPluginApi *api) {{\n\
           if (api == NULL || api->struct_size < sizeof(*api)) return LAMFLOW_ERR_ABI;\n\
           return api->register_kernel(\"{kernel_name}\", &vtable, NULL, LAMFLOW_KERNEL_LANGUAGE_C);\n\
         }}\n"
    );
    fs::write(&src_path, source).unwrap();
    let include = Path::new(env!("CARGO_MANIFEST_DIR")).join("../include");
    let status = Command::new(std::env::var_os("CC").unwrap_or_else(|| "cc".into()))
        .arg("-shared")
        .arg("-fPIC")
        .arg("-std=c11")
        .arg(&src_path)
        .arg(format!("-I{}", include.display()))
        .arg("-o")
        .arg(&out_path)
        .status()
        .expect("system C compiler required");
    assert!(status.success(), "failed compiling test plugin C DSO");
    out_path
}

#[test]
fn plugin_cli_verify_manifest_enforces_runtime_and_required_features() {
    let work = temp_dir("plugin-manifest-verify");
    let exe = env!("CARGO_BIN_EXE_lamflow");

    let ok_yaml = work.join("ok-plugin.yaml");
    fs::write(
        &ok_yaml,
        concat!(
            "schema_version: 1\n",
            "name: compat-ok\n",
            "version: 0.9.0\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.7.0\"\n",
            "  required_features:\n",
            "    - kernel_hooks\n",
            "    - gpu_buffer_v1\n",
            "  optional_features:\n",
            "    - future_unimplemented_opt\n",
        ),
    )
    .unwrap();
    let out = Command::new(exe)
        .args([
            "plugin",
            "verify",
            "--manifest",
            ok_yaml.to_str().unwrap(),
            "--json",
        ])
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], true);
    assert_eq!(val["report"]["min_lamflow_version"], "0.7.0");
    assert_eq!(
        val["report"]["missing_optional_features"],
        json!(["future_unimplemented_opt"])
    );

    let newer_yaml = work.join("newer-plugin.yaml");
    fs::write(
        &newer_yaml,
        concat!(
            "schema_version: 1\n",
            "name: future-plugin\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"99.0.0\"\n",
        ),
    )
    .unwrap();
    let out = Command::new(exe)
        .args([
            "plugin",
            "verify",
            "--manifest",
            newer_yaml.to_str().unwrap(),
            "--json",
        ])
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "expected failure for min_lamflow_version 99.0.0"
    );
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], false);
    assert!(val["error"].as_str().unwrap().contains("99.0.0"));

    let missing_feat_yaml = work.join("missing-feat.yaml");
    fs::write(
        &missing_feat_yaml,
        concat!(
            "schema_version: 1\n",
            "name: needs-magic\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
            "  min_lamflow_version: \"0.5.0\"\n",
            "  required_features:\n",
            "    - warp_drive_v9\n",
        ),
    )
    .unwrap();
    let out = Command::new(exe)
        .args([
            "plugin",
            "verify",
            "--manifest",
            missing_feat_yaml.to_str().unwrap(),
            "--json",
        ])
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "expected failure for missing required feature"
    );
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["ok"], false);
    assert!(val["error"].as_str().unwrap().contains("warp_drive_v9"));

    let legacy_yaml = work.join("legacy.yaml");
    fs::write(
        &legacy_yaml,
        concat!(
            "schema_version: 1\n",
            "name: legacy-plugin\n",
            "abi:\n",
            "  core_abi_version: 6\n",
            "  plugin_abi_version: 3\n",
        ),
    )
    .unwrap();
    let out = Command::new(exe)
        .args([
            "plugin",
            "verify",
            "--manifest",
            legacy_yaml.to_str().unwrap(),
            "--json",
        ])
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["report"]["warnings"].as_array().unwrap().len(), 1);

    let _ = fs::remove_dir_all(&work);
}

#[cfg(unix)]
#[test]
fn plugin_cli_install_enforces_manifest_and_binary_runtime_compat_probes() {
    let work = temp_dir("plugin-cli-compat");
    let home = work.join("plugin-home");
    let build_dir = work.join("build");
    fs::create_dir_all(&build_dir).unwrap();
    let target = host_target();
    let lib_ext = if cfg!(target_os = "macos") {
        "dylib"
    } else {
        "so"
    };
    let exe = env!("CARGO_BIN_EXE_lamflow");

    let ok_lib = format!("libcompat_ok.{lib_ext}");
    let ok_dso = compile_c_plugin_with_probes(
        &build_dir,
        &ok_lib,
        "CompatCliKernel",
        Some("0.5.0"),
        Some(1u64 << 0),
        Some("kernel_hooks"),
    );
    let ok_bytes = fs::read(&ok_dso).unwrap();
    let ok_yaml = concat!(
        "schema_version: 1\n",
        "name: compat-ok-pkg\n",
        "version: 1.0.0\n",
        "abi:\n",
        "  core_abi_version: 6\n",
        "  plugin_abi_version: 3\n",
        "  min_lamflow_version: \"0.5.0\"\n",
        "  required_features:\n",
        "    - kernel_hooks\n",
        "  optional_features:\n",
        "    - hypothetical_future_opt\n",
    );
    let ok_archive = work.join("compat-ok.tar.gz");
    build_tar_gz_bundle(
        &ok_archive,
        "compat-ok-pkg-v1.0.0",
        &json!({
            "schema_version": 1,
            "name": "compat-ok-pkg",
            "version": "1.0.0",
            "tag": "v1.0.0",
            "target": target,
            "kind": "shared_plugin",
            "core_abi": 6,
            "plugin_abi": 3,
            "entrypoint": ok_lib,
            "kernels": ["CompatCliKernel"]
        }),
        &[(&ok_lib, &ok_bytes), ("plugin.yaml", ok_yaml.as_bytes())],
    );
    let out = Command::new(exe)
        .args(["plugin", "install", ok_archive.to_str().unwrap(), "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(val["plugin"]["min_lamflow_version"], "0.5.0");
    assert_eq!(val["plugin"]["required_features"], json!(["kernel_hooks"]));

    let bad_yaml = concat!(
        "schema_version: 1\n",
        "name: too-new-pkg\n",
        "abi:\n",
        "  core_abi_version: 6\n",
        "  plugin_abi_version: 3\n",
        "  min_lamflow_version: \"99.0.0\"\n",
    );
    let bad_yaml_archive = work.join("too-new-yaml.tar.gz");
    build_tar_gz_bundle(
        &bad_yaml_archive,
        "too-new-pkg-v1.0.0",
        &json!({
            "schema_version": 1,
            "name": "too-new-pkg",
            "version": "1.0.0",
            "tag": "v1.0.0",
            "target": target,
            "kind": "shared_plugin",
            "core_abi": 6,
            "plugin_abi": 3,
            "entrypoint": ok_lib,
            "kernels": ["CompatCliKernel"]
        }),
        &[(&ok_lib, &ok_bytes), ("plugin.yaml", bad_yaml.as_bytes())],
    );
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            bad_yaml_archive.to_str().unwrap(),
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "bundle with min_lamflow_version 99.0.0 must be rejected"
    );
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(val["error"].as_str().unwrap().contains("99.0.0"));

    let bad_bin_lib = format!("libcompat_bad_feat.{lib_ext}");
    let bad_bin_dso = compile_c_plugin_with_probes(
        &build_dir,
        &bad_bin_lib,
        "BadFeatKernel",
        Some("0.5.0"),
        Some(1u64 << 61),
        None,
    );
    let bad_bin_bytes = fs::read(&bad_bin_dso).unwrap();
    let bad_bin_archive = work.join("bad-bin-feat.tar.gz");
    build_tar_gz_bundle(
        &bad_bin_archive,
        "bad-bin-feat-v1.0.0",
        &json!({
            "schema_version": 1,
            "name": "bad-bin-feat",
            "version": "1.0.0",
            "tag": "v1.0.0",
            "target": target,
            "kind": "shared_plugin",
            "core_abi": 6,
            "plugin_abi": 3,
            "entrypoint": bad_bin_lib,
            "kernels": ["BadFeatKernel"]
        }),
        &[(&bad_bin_lib, &bad_bin_bytes)],
    );
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            bad_bin_archive.to_str().unwrap(),
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "DSO requiring unknown bit 61 must fail install probe"
    );
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(val["error"]
        .as_str()
        .unwrap()
        .contains("unknown_feature_bit_61"));

    let bad_dir = work.join("bad-kernel-dir");
    fs::create_dir_all(&bad_dir).unwrap();
    fs::copy(&bad_bin_dso, bad_dir.join(&bad_bin_lib)).unwrap();
    let out = Command::new(exe)
        .args(["kernels", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", work.join("empty-home"))
        .env("LAMFLOW_KERNEL_PATH", &bad_dir)
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "direct LAMFLOW_KERNEL_PATH load must reject bad DSO"
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stderr.contains("unknown_feature_bit_61"), "stderr={stderr}");

    // Case E: Catalog release metadata (plugins.json) rejects incompatible min_lamflow_version
    // and unavailable required_features BEFORE downloading any archive.
    let catalog_path = work.join("compat-catalog.json");
    fs::write(
        &catalog_path,
        serde_json::to_vec_pretty(&json!({
            "schema_version": 1,
            "core_abi": 6,
            "plugin_abi": 3,
            "plugins": [
                {
                    "name": "future-runtime-cat",
                    "repo": "lamflow/future-runtime-cat",
                    "latest": "v1.0.0",
                    "releases": {
                        "v1.0.0": {
                            "core_abi": 6,
                            "plugin_abi": 3,
                            "min_lamflow_version": "99.0.0",
                            "targets": {
                                &target: {
                                    "kind": "shared_plugin",
                                    "url": "http://127.0.0.1:1/never-fetched.tar.gz",
                                    "sha256": "0000000000000000000000000000000000000000000000000000000000000000"
                                }
                            }
                        }
                    }
                },
                {
                    "name": "missing-feat-cat",
                    "repo": "lamflow/missing-feat-cat",
                    "latest": "v1.0.0",
                    "releases": {
                        "v1.0.0": {
                            "core_abi": 6,
                            "plugin_abi": 3,
                            "min_lamflow_version": "0.5.0",
                            "required_features": ["nonexistent_catalog_feature"],
                            "targets": {
                                &target: {
                                    "kind": "shared_plugin",
                                    "url": "http://127.0.0.1:1/never-fetched.tar.gz",
                                    "sha256": "0000000000000000000000000000000000000000000000000000000000000000"
                                }
                            }
                        }
                    }
                }
            ]
        }))
        .unwrap(),
    )
    .unwrap();
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "future-runtime-cat",
            "--registry",
            catalog_path.to_str().unwrap(),
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(!out.status.success());
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(val["error"].as_str().unwrap().contains("99.0.0"));

    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "missing-feat-cat",
            "--registry",
            catalog_path.to_str().unwrap(),
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(!out.status.success());
    let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(val["error"]
        .as_str()
        .unwrap()
        .contains("nonexistent_catalog_feature"));

    // Case F: Real C++17 plugin built with LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT_EX loads
    // end-to-end into the real `lamflow` CLI binary and registers its kernel.
    let cxx = std::env::var_os("CXX").unwrap_or_else(|| "c++".into());
    if Command::new(&cxx).arg("--version").output().is_ok() {
        let cpp_dir = work.join("cpp-compat-plugin");
        fs::create_dir_all(&cpp_dir).unwrap();
        let cpp_src = cpp_dir.join("cpp_compat.cc");
        let cpp_so = cpp_dir.join(format!("libcpp_compat.{lib_ext}"));
        fs::write(
            &cpp_src,
            concat!(
                "#include \"lamflow/plugin.hpp\"\n",
                "class CppCompatCliKernel : public lamflow::Kernel {\n",
                " public:\n",
                "  lamflow::Status Process(lamflow::Context&) override { return lamflow::Status::Ok(); }\n",
                "};\n",
                "LAMFLOW_REGISTER_KERNEL(CppCompatCliKernel);\n",
                "LAMFLOW_DEFINE_KERNEL_PLUGIN_COMPAT_EX(\"0.8.0\", LAMFLOW_HOST_FEATURE_KERNEL_HOOKS | LAMFLOW_HOST_FEATURE_GPU_BUFFER_V1, \"kernel_hooks,gpu_buffer_v1\");\n",
            ),
        )
        .unwrap();
        let include = Path::new(env!("CARGO_MANIFEST_DIR")).join("../include");
        let mut cmd = Command::new(&cxx);
        cmd.arg("-shared")
            .arg("-fPIC")
            .arg("-std=c++17")
            .arg(&cpp_src)
            .arg(format!("-I{}", include.display()))
            .arg("-o")
            .arg(&cpp_so);
        if cfg!(target_os = "macos") {
            cmd.args(["-undefined", "dynamic_lookup"]);
        }
        assert!(
            cmd.status().unwrap().success(),
            "C++17 compat plugin compile failed"
        );
        let out = Command::new(exe)
            .args(["kernels", "--json"])
            .env("LAMFLOW_PLUGIN_HOME", work.join("empty-home"))
            .env("LAMFLOW_KERNEL_PATH", &cpp_dir)
            .output()
            .unwrap();
        assert!(out.status.success(), "{out:?}");
        let val: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
        assert!(
            val["kernels"]
                .as_array()
                .unwrap()
                .iter()
                .any(|k| k["name"] == "CppCompatCliKernel"),
            "kernels={val}"
        );
    }

    // Case G: Strict SemVer 2.0.0 rejection in `lamflow plugin verify --manifest`
    for bad_ver in [
        "v0.7.0",
        "V0.7.0",
        " 0.7.0",
        "0.7.0 ",
        "01.2.3",
        "0.7.0-01",
        "0.7.0+a..b",
        "0.7.0+.1",
        "0.7.0-alpha..1",
        "",
    ] {
        let bad_yaml = work.join("strict-semver-bad.yaml");
        fs::write(
            &bad_yaml,
            format!(
                "schema_version: 1\nname: bad-semver\nversion: 1.0.0\nabi:\n  core: 6\n  plugin: 3\n  min_lamflow_version: \"{bad_ver}\"\n"
            ),
        )
        .unwrap();
        let out = Command::new(exe)
            .args([
                "plugin",
                "verify",
                "--manifest",
                bad_yaml.to_str().unwrap(),
                "--json",
            ])
            .env("LAMFLOW_PLUGIN_HOME", &home)
            .output()
            .unwrap();
        assert!(
            !out.status.success(),
            "expected strict SemVer rejection for {bad_ver:?}, stdout={}",
            String::from_utf8_lossy(&out.stdout)
        );
    }

    let _ = fs::remove_dir_all(&work);
}
#[cfg(unix)]
#[test]
fn plugin_cli_upgrade_rollback_and_doctor_lifecycle() {
    let work = temp_dir("plugin-cli-lifecycle-v2");
    let home = work.join("plugin-home");
    let build_dir = work.join("build");
    fs::create_dir_all(build_dir.join("v1")).unwrap();
    fs::create_dir_all(build_dir.join("v2")).unwrap();
    fs::create_dir_all(build_dir.join("v3")).unwrap();
    let target = host_target();
    let lib_ext = if cfg!(target_os = "macos") {
        "dylib"
    } else {
        "so"
    };
    let exe = env!("CARGO_BIN_EXE_lamflow");

    let lib_name = format!("liblifecycle_demo.{lib_ext}");
    let dso_v1 = compile_c_plugin_with_probes(
        &build_dir.join("v1"),
        &lib_name,
        "LifecycleV1Kernel",
        Some("0.5.0"),
        Some(1u64 << 0),
        Some("kernel_hooks"),
    );
    let dso_v2 = compile_c_plugin_with_probes(
        &build_dir.join("v2"),
        &lib_name,
        "LifecycleV2Kernel",
        Some("0.5.0"),
        Some((1u64 << 0) | (1u64 << 1)),
        Some("kernel_hooks,gpu_buffer_v1"),
    );
    let dso_v3_future = compile_c_plugin_with_probes(
        &build_dir.join("v3"),
        &lib_name,
        "LifecycleV3Kernel",
        Some("99.0.0"),
        None,
        None,
    );

    let archive_v1 = work.join("lifecycle-demo-v1.0.0.tar.gz");
    build_tar_gz_bundle(
        &archive_v1,
        "lifecycle-demo-v1.0.0",
        &json!({
            "schema_version": 1,
            "name": "lifecycle-demo",
            "version": "1.0.0",
            "tag": "v1.0.0",
            "target": target,
            "kind": "shared_plugin",
            "core_abi": 6,
            "plugin_abi": 3,
            "min_lamflow_version": "0.5.0",
            "required_features": ["kernel_hooks"],
            "entrypoint": lib_name,
            "kernels": ["LifecycleV1Kernel"]
        }),
        &[(lib_name.as_str(), fs::read(&dso_v1).unwrap().as_slice())],
    );
    let sha_v1 = sha256_file(&archive_v1);

    let archive_v2 = work.join("lifecycle-demo-v2.0.0.tar.gz");
    build_tar_gz_bundle(
        &archive_v2,
        "lifecycle-demo-v2.0.0",
        &json!({
            "schema_version": 1,
            "name": "lifecycle-demo",
            "version": "2.0.0",
            "tag": "v2.0.0",
            "target": target,
            "kind": "shared_plugin",
            "core_abi": 6,
            "plugin_abi": 3,
            "min_lamflow_version": "0.5.0",
            "required_features": ["kernel_hooks", "gpu_buffer_v1"],
            "entrypoint": lib_name,
            "kernels": ["LifecycleV2Kernel"]
        }),
        &[(lib_name.as_str(), fs::read(&dso_v2).unwrap().as_slice())],
    );
    let sha_v2 = sha256_file(&archive_v2);

    let archive_v3 = work.join("lifecycle-demo-v3.0.0.tar.gz");
    build_tar_gz_bundle(
        &archive_v3,
        "lifecycle-demo-v3.0.0",
        &json!({
            "schema_version": 1,
            "name": "lifecycle-demo",
            "version": "3.0.0",
            "tag": "v3.0.0",
            "target": target,
            "kind": "shared_plugin",
            "core_abi": 6,
            "plugin_abi": 3,
            "min_lamflow_version": "99.0.0",
            "entrypoint": lib_name,
            "kernels": ["LifecycleV3Kernel"]
        }),
        &[(
            lib_name.as_str(),
            fs::read(&dso_v3_future).unwrap().as_slice(),
        )],
    );
    let sha_v3 = sha256_file(&archive_v3);

    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let base_url = format!("http://{addr}");
    let make_catalog = |tag: &str, url_path: &str, sha: &str, min_ver: &str, req_feats: &[&str]| {
        json!({
            "schema_version": 1,
            "core_abi": 6,
            "plugin_abi": 3,
            "plugins": [{
                "name": "lifecycle-demo",
                "repo": "lamflow/lifecycle-demo",
                "description": "Lifecycle test plugin",
                "license": "Apache-2.0",
                "latest": tag,
                "kernels": ["LifecycleV1Kernel"],
                "releases": {
                    tag: {
                        "core_abi": 6,
                        "plugin_abi": 3,
                        "min_lamflow_version": min_ver,
                        "required_features": req_feats,
                        "targets": {
                            &target: {
                                "kind": "shared_plugin",
                                "url": format!("{base_url}{url_path}"),
                                "sha256": sha
                            }
                        }
                    }
                }
            }]
        })
    };

    let mut routes: BTreeMap<String, Vec<u8>> = BTreeMap::new();
    routes.insert(
        "/catalog-v1.json".to_string(),
        serde_json::to_vec(&make_catalog(
            "v1.0.0",
            "/archives/v1.tar.gz",
            &sha_v1,
            "0.5.0",
            &["kernel_hooks"],
        ))
        .unwrap(),
    );
    routes.insert(
        "/catalog-v2.json".to_string(),
        serde_json::to_vec(&make_catalog(
            "v2.0.0",
            "/archives/v2.tar.gz",
            &sha_v2,
            "0.5.0",
            &["kernel_hooks", "gpu_buffer_v1"],
        ))
        .unwrap(),
    );
    routes.insert(
        "/catalog-v3.json".to_string(),
        serde_json::to_vec(&make_catalog(
            "v3.0.0",
            "/archives/v3.tar.gz",
            &sha_v3,
            "99.0.0",
            &[],
        ))
        .unwrap(),
    );
    routes.insert(
        "/archives/v1.tar.gz".to_string(),
        fs::read(&archive_v1).unwrap(),
    );
    routes.insert(
        "/archives/v2.tar.gz".to_string(),
        fs::read(&archive_v2).unwrap(),
    );
    routes.insert(
        "/archives/v3.tar.gz".to_string(),
        fs::read(&archive_v3).unwrap(),
    );

    listener.set_nonblocking(true).unwrap();
    let stop = Arc::new(AtomicBool::new(false));
    let stop_flag = Arc::clone(&stop);
    let handle = thread::spawn(move || {
        while !stop_flag.load(Ordering::Relaxed) {
            match listener.accept() {
                Ok((mut stream, _)) => {
                    let _ = stream.set_nonblocking(false);
                    let mut req = [0u8; 4096];
                    let n = stream.read(&mut req).unwrap_or(0);
                    let text = String::from_utf8_lossy(&req[..n]);
                    let path = text
                        .lines()
                        .next()
                        .and_then(|line| line.split_whitespace().nth(1))
                        .unwrap_or("/")
                        .to_string();
                    if let Some(body) = routes.get(&path) {
                        let header = format!(
                            "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                            body.len()
                        );
                        let _ = stream.write_all(header.as_bytes());
                        let _ = stream.write_all(body);
                    } else {
                        let header = "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nnot found";
                        let _ = stream.write_all(header.as_bytes());
                    }
                    let _ = stream.flush();
                }
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                    thread::sleep(std::time::Duration::from_millis(5));
                }
                Err(_) => break,
            }
        }
    });

    let cat_v1 = format!("{base_url}/catalog-v1.json");
    let cat_v2 = format!("{base_url}/catalog-v2.json");
    let cat_v3 = format!("{base_url}/catalog-v3.json");

    // 1. Install v1.0.0 and verify rich C-ABI compat metadata in verify --json.
    let out = Command::new(exe)
        .args([
            "plugin",
            "install",
            "lifecycle-demo",
            "--registry",
            &cat_v1,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");

    let out = Command::new(exe)
        .args(["plugin", "verify", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let verify_v1: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(verify_v1["ok"], true);
    assert_eq!(
        verify_v1["results"][0]["compat"]["min_runtime_version"],
        "0.5.0"
    );
    assert_eq!(
        verify_v1["results"][0]["compat"]["required_feature_names"],
        json!(["kernel_hooks"])
    );
    assert_eq!(verify_v1["results"][0]["warnings"], json!([]));

    // 2. Point catalog to v2.0.0; verify --dry-run plans upgrade without modifying install.
    let out = Command::new(exe)
        .args([
            "plugin",
            "upgrade",
            "--all",
            "--dry-run",
            "--registry",
            &cat_v2,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let dry: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(dry["ok"], true);
    assert_eq!(dry["dry_run"], true);
    assert_eq!(dry["results"][0]["status"], "would_upgrade");
    assert_eq!(dry["results"][0]["from_tag"], "v1.0.0");
    assert_eq!(dry["results"][0]["to_tag"], "v2.0.0");

    // 3. Perform real upgrade to v2.0.0; verify rollback snapshot retained and v2 kernel live.
    let out = Command::new(exe)
        .args([
            "plugin",
            "upgrade",
            "lifecycle-demo",
            "--registry",
            &cat_v2,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let up: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(up["ok"], true);
    assert_eq!(up["results"][0]["status"], "upgraded");
    assert_eq!(up["results"][0]["from_tag"], "v1.0.0");
    assert_eq!(up["results"][0]["to_tag"], "v2.0.0");
    assert_eq!(up["results"][0]["rollback_tag"], "v1.0.0");

    let out = Command::new(exe)
        .args(["kernels", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let kernels_v2: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(kernels_v2["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .any(|k| k["name"] == "LifecycleV2Kernel"));
    assert!(!kernels_v2["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .any(|k| k["name"] == "LifecycleV1Kernel"));

    // 4. Re-running upgrade when already at v2.0.0 reports up_to_date.
    let out = Command::new(exe)
        .args([
            "plugin",
            "upgrade",
            "--all",
            "--registry",
            &cat_v2,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let noop: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(noop["ok"], true);
    assert_eq!(noop["results"][0]["status"], "up_to_date");

    // 5. Incompatible v3.0.0 upgrade fails cleanly without clobbering v2.0.0 or rollback v1.0.0.
    let out = Command::new(exe)
        .args([
            "plugin",
            "upgrade",
            "lifecycle-demo",
            "--registry",
            &cat_v3,
            "--json",
        ])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "expected incompatible v3.0.0 upgrade rejection"
    );
    let bad_up: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(bad_up["ok"], false);
    assert!(bad_up["results"][0]["error"]
        .as_str()
        .unwrap()
        .contains("99.0.0"));

    // 6. Offline rollback switches back to v1.0.0 and retains v2.0.0 as next rollback target.
    let out = Command::new(exe)
        .args(["plugin", "rollback", "lifecycle-demo", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let rb: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(rb["ok"], true);
    assert_eq!(rb["from_tag"], "v2.0.0");
    assert_eq!(rb["to_tag"], "v1.0.0");
    assert_eq!(rb["rollback_tag"], "v2.0.0");

    let out = Command::new(exe)
        .args(["kernels", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let kernels_rb: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert!(kernels_rb["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .any(|k| k["name"] == "LifecycleV1Kernel"));
    assert!(!kernels_rb["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .any(|k| k["name"] == "LifecycleV2Kernel"));

    // Second rollback swaps back to v2.0.0.
    let out = Command::new(exe)
        .args(["plugin", "rollback", "lifecycle-demo", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let rb2: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(rb2["to_tag"], "v2.0.0");
    assert_eq!(rb2["rollback_tag"], "v1.0.0");

    // 7. plugin doctor --json clean check with installed plugin + unmanaged compat plugin.
    let unmanaged_dir = work.join("unmanaged-ok");
    fs::create_dir_all(&unmanaged_dir).unwrap();
    let unmanaged_build = build_dir.join("unmanaged-ok");
    fs::create_dir_all(&unmanaged_build).unwrap();
    let unmanaged_ok_name = format!("libunmanaged_ok.{lib_ext}");
    let built_unmanaged_ok = compile_c_plugin_with_probes(
        &unmanaged_build,
        &unmanaged_ok_name,
        "UnmanagedDoctorKernel",
        Some("0.5.0"),
        Some(1u64 << 0),
        Some("kernel_hooks"),
    );
    fs::copy(&built_unmanaged_ok, unmanaged_dir.join(&unmanaged_ok_name)).unwrap();
    let out = Command::new(exe)
        .args(["plugin", "doctor", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .env("LAMFLOW_KERNEL_PATH", &unmanaged_dir)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let doc_ok: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(doc_ok["ok"], true);
    assert_eq!(doc_ok["host"]["core_abi"], 6);
    assert_eq!(doc_ok["host"]["plugin_abi"], 3);
    assert_eq!(doc_ok["installed"][0]["ok"], true);
    assert_eq!(doc_ok["installed"][0]["rollback_ready"], true);
    assert_eq!(doc_ok["installed"][0]["rollback_tag"], "v1.0.0");
    assert_eq!(
        doc_ok["installed"][0]["compat"]["required_feature_names"],
        json!(["kernel_hooks", "gpu_buffer_v1"])
    );
    assert_eq!(doc_ok["unmanaged"].as_array().unwrap().len(), 1);
    assert_eq!(doc_ok["unmanaged"][0]["ok"], true);
    assert_eq!(
        doc_ok["unmanaged"][0]["compat"]["min_runtime_version"],
        "0.5.0"
    );

    // 8. plugin doctor --json detects orphan dir, duplicate basename, legacy warning, and incompatible DSO error.
    let orphan_dir = home.join("lifecycle-demo/v0.0.1-orphan");
    fs::create_dir_all(&orphan_dir).unwrap();
    let dup_dir = work.join("unmanaged-bad");
    fs::create_dir_all(&dup_dir).unwrap();
    let dup_build = build_dir.join("unmanaged-bad");
    fs::create_dir_all(&dup_build).unwrap();
    let built_dup = compile_c_plugin_with_probes(
        &dup_build,
        &unmanaged_ok_name,
        "LegacyDupKernel",
        None,
        None,
        None,
    );
    fs::copy(&built_dup, dup_dir.join(&unmanaged_ok_name)).unwrap();
    let future_name = format!("libunmanaged_future.{lib_ext}");
    let built_future = compile_c_plugin_with_probes(
        &dup_build,
        &future_name,
        "FutureFailKernel",
        Some("99.0.0"),
        None,
        None,
    );
    fs::copy(&built_future, dup_dir.join(&future_name)).unwrap();
    let path_list = format!("{}:{}", unmanaged_dir.display(), dup_dir.display());
    let out = Command::new(exe)
        .args(["plugin", "doctor", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .env("LAMFLOW_KERNEL_PATH", &path_list)
        .output()
        .unwrap();
    assert!(
        !out.status.success(),
        "expected doctor failure on incompatible unmanaged DSO"
    );
    let doc_bad: serde_json::Value = serde_json::from_slice(&out.stdout).unwrap();
    assert_eq!(doc_bad["ok"], false);
    assert!(!doc_bad["errors"].as_array().unwrap().is_empty());
    assert!(doc_bad["warnings"].as_array().unwrap().len() >= 2);
    assert_eq!(doc_bad["orphans"].as_array().unwrap().len(), 1);
    assert!(
        doc_bad["warnings"]
            .as_array()
            .unwrap()
            .iter()
            .any(|w| w.as_str().unwrap().contains("orphan")),
        "doc_bad={doc_bad}"
    );
    assert!(
        doc_bad["warnings"]
            .as_array()
            .unwrap()
            .iter()
            .any(|w| w.as_str().unwrap().contains("duplicate plugin filename")),
        "doc_bad={doc_bad}"
    );

    // 9. remove deletes both active v2.0.0 and retained rollback v1.0.0 directories.
    let active_dir = home.join("lifecycle-demo/v2.0.0");
    let prev_dir = home.join("lifecycle-demo/v1.0.0");
    assert!(active_dir.exists() && prev_dir.exists());
    let out = Command::new(exe)
        .args(["plugin", "remove", "lifecycle-demo", "--json"])
        .env("LAMFLOW_PLUGIN_HOME", &home)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    assert!(!active_dir.exists(), "active dir should be deleted");
    assert!(
        !prev_dir.exists(),
        "retained rollback dir should be deleted"
    );

    stop.store(true, Ordering::Relaxed);
    let _ = handle.join();
    let _ = fs::remove_dir_all(&work);
}
