use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpStream;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use serde_json::{json, Value};

fn cli_bin() -> &'static str {
    env!("CARGO_BIN_EXE_lamflow")
}

struct StudioServer {
    child: Child,
    port: u16,
    token: String,
    work_dir: std::path::PathBuf,
}

impl StudioServer {
    fn spawn(token: &str) -> Self {
        let stamp = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let work_dir = std::env::temp_dir().join(format!("lamflow-studio-test-{stamp}"));
        let mut child = Command::new(cli_bin())
            .args([
                "studio",
                "--host",
                "127.0.0.1",
                "--port",
                "0",
                "--token",
                token,
                "--work-dir",
            ])
            .arg(&work_dir)
            .arg("--json")
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .expect("failed to spawn lamflow studio");

        let stdout = child.stdout.take().expect("missing stdout");
        let mut reader = BufReader::new(stdout);
        let mut first_line = String::new();
        reader
            .read_line(&mut first_line)
            .expect("failed to read startup JSON line");
        let info: Value = serde_json::from_str(first_line.trim())
            .unwrap_or_else(|e| panic!("invalid startup JSON `{first_line}`: {e}"));
        assert_eq!(info["ok"], true);
        let port = info["port"].as_u64().expect("missing port") as u16;
        assert!(port > 0);

        Self {
            child,
            port,
            token: token.to_string(),
            work_dir,
        }
    }

    fn request(
        &self,
        method: &str,
        path: &str,
        headers: &[(&str, &str)],
        body: &[u8],
    ) -> (u16, String, Vec<u8>) {
        let mut stream = TcpStream::connect(("127.0.0.1", self.port)).expect("connect failed");
        stream
            .set_read_timeout(Some(Duration::from_secs(10)))
            .unwrap();
        let mut req = format!(
            "{method} {path} HTTP/1.1\r\nHost: 127.0.0.1:{}\r\nConnection: close\r\n",
            self.port
        );
        for (k, v) in headers {
            req.push_str(&format!("{k}: {v}\r\n"));
        }
        if !body.is_empty() {
            req.push_str(&format!("Content-Length: {}\r\n", body.len()));
        }
        req.push_str("\r\n");
        stream.write_all(req.as_bytes()).unwrap();
        if !body.is_empty() {
            stream.write_all(body).unwrap();
        }
        stream.flush().unwrap();

        let mut raw = Vec::new();
        stream.read_to_end(&mut raw).unwrap();
        let split = raw
            .windows(4)
            .position(|w| w == b"\r\n\r\n")
            .expect("missing HTTP header separator");
        let head = String::from_utf8_lossy(&raw[..split]).into_owned();
        let body_bytes = raw[split + 4..].to_vec();
        let status = head
            .lines()
            .next()
            .and_then(|l| l.split_whitespace().nth(1))
            .and_then(|s| s.parse::<u16>().ok())
            .expect("missing HTTP status");
        (status, head, body_bytes)
    }
}

impl Drop for StudioServer {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        let _ = std::fs::remove_dir_all(&self.work_dir);
    }
}

#[test]
fn studio_help_and_cors_auth_guardrails() {
    let out = Command::new(cli_bin())
        .args(["studio", "--help"])
        .output()
        .expect("run studio --help");
    assert!(out.status.success());
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("lamflow studio"));

    let server = StudioServer::spawn("secret-token-xyz");

    // Public health probe works without token
    let (status, headers, body) = server.request(
        "GET",
        "/v1/health",
        &[("Origin", "https://lamflow.github.io")],
        &[],
    );
    assert_eq!(status, 200);
    assert!(headers.contains("Access-Control-Allow-Origin: https://lamflow.github.io"));
    assert!(
        headers.contains("X-LamFlow-Protocol-Version: 1.2.0"),
        "missing protocol version header:\n{headers}"
    );
    let health: Value = serde_json::from_slice(&body).unwrap();
    assert_eq!(health["ok"], true);
    assert_eq!(health["service"], "lamflow-studio");
    assert_eq!(health["protocol_version"], 1);
    assert_eq!(health["min_protocol_version"], 1);
    assert_eq!(health["max_protocol_version"], 1);
    assert_eq!(health["protocol_semver"], "1.2.0");
    assert_eq!(health["core_abi_version"], lamflow::ffi::ABI_VERSION);
    assert_eq!(health["plugin_abi_version"], lamflow::PLUGIN_ABI_VERSION);
    assert_eq!(health["auth_required"], true);
    let features: Vec<&str> = health["protocol_features"]
        .as_array()
        .unwrap()
        .iter()
        .filter_map(Value::as_str)
        .collect();
    assert!(features.contains(&"kernel_contracts"));
    assert!(features.contains(&"sse_last_event_id"));
    assert!(features.contains(&"job_metrics"));
    assert!(features.contains(&"check_config_dot"));
    assert!(features.contains(&"multi_upload"));

    // Preflight includes Chrome PNA header and v1.1 headers
    let (status, headers, _) = server.request(
        "OPTIONS",
        "/v1/capabilities",
        &[
            ("Origin", "https://lamflow.github.io"),
            ("Access-Control-Request-Private-Network", "true"),
        ],
        &[],
    );
    assert_eq!(status, 204);
    assert!(headers.contains("Access-Control-Allow-Private-Network: true"));
    assert!(headers.contains("Last-Event-ID"));
    assert!(headers.contains("X-LamFlow-Client-Protocol"));

    // Disallowed origin rejected
    let (status, _, _) = server.request(
        "GET",
        "/v1/health",
        &[("Origin", "https://evil.example")],
        &[],
    );
    assert_eq!(status, 403);

    // Protected route rejects missing/wrong token
    let (status, _, _) = server.request("GET", "/v1/capabilities", &[], &[]);
    assert_eq!(status, 401);

    let auth = format!("Bearer {}", server.token);
    let (status, _, body) = server.request(
        "GET",
        "/v1/capabilities",
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    let caps: Value = serde_json::from_slice(&body).unwrap();
    assert_eq!(caps["ok"], true);
    let names: Vec<&str> = caps["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .filter_map(|k| k["name"].as_str())
        .collect();
    assert!(names.contains(&"FileSource"));
    assert!(names.contains(&"FileSink"));
    assert_eq!(caps["protocol_semver"], "1.2.0");
    assert_eq!(caps["min_protocol_version"], 1);
    assert_eq!(caps["max_protocol_version"], 1);
    assert_eq!(caps["core_abi_version"], lamflow::ffi::ABI_VERSION);
    assert_eq!(caps["plugin_abi_version"], lamflow::PLUGIN_ABI_VERSION);
    assert!(caps["host_features"]
        .as_array()
        .is_some_and(|a| !a.is_empty()));
    assert!(caps["plugins"].is_array());
    assert_eq!(caps["sandbox"]["allow_host_paths"], false);
    let file_src = caps["kernels"]
        .as_array()
        .unwrap()
        .iter()
        .find(|k| k["name"] == "FileSource")
        .unwrap();
    assert!(
        file_src["contract"].is_object(),
        "expected static kernel contract on /v1/capabilities: {file_src}"
    );
    assert!(file_src["contract"]["status"].is_string());

    // Dedicated /v1/kernels endpoint supports ?contracts=0 lightweight mode
    let (status, _, body) = server.request(
        "GET",
        "/v1/kernels?contracts=0",
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    let light_kernels: Value = serde_json::from_slice(&body).unwrap();
    assert_eq!(light_kernels["ok"], true);
    assert_eq!(light_kernels["contracts_included"], false);
    assert!(light_kernels["kernels"][0].get("contract").is_none());

    // Dedicated /v1/plugins endpoint
    let (status, _, body) = server.request(
        "GET",
        "/v1/plugins",
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    let plugins_resp: Value = serde_json::from_slice(&body).unwrap();
    assert_eq!(plugins_resp["ok"], true);
    assert!(plugins_resp["plugins"].is_array());
}

#[test]
fn studio_sandbox_upload_job_sse_and_range_output() {
    let server = StudioServer::spawn("run-token-42");
    let auth = format!("Bearer {}", server.token);

    // Reject unsafe host path in sandboxed mode
    let unsafe_job = json!({
        "pipeline": "evil",
        "yaml": "nodes:\n  - name: src\n    kernel: FileSource\n    output_ports: [v]\n    options:\n      path: /etc/passwd\n",
    })
    .to_string();
    let (status, _, _) = server.request(
        "POST",
        "/v1/jobs",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        unsafe_job.as_bytes(),
    );
    assert_eq!(status, 400);

    // Upload input file
    let sample_input = b"11\n22\n33\n";
    let (status, _, body) = server.request(
        "POST",
        "/v1/uploads",
        &[
            ("Authorization", auth.as_str()),
            ("X-File-Name", "numbers.txt"),
            ("Content-Type", "text/plain"),
        ],
        sample_input,
    );
    assert_eq!(status, 201);
    let uploaded: Value = serde_json::from_slice(&body).unwrap();
    let upload_id = uploaded["upload_id"].as_str().unwrap().to_string();
    assert_eq!(uploaded["bytes"], sample_input.len());

    // Submit real FileSource -> FileSink graph job
    let graph_yaml = [
        "stats: full",
        "nodes:",
        "  - name: src",
        "    kernel: FileSource",
        "    output_ports: [values]",
        "    options:",
        "      path: ${input}",
        "  - name: sink",
        "    kernel: FileSink",
        "    input_ports: [values]",
        "    options:",
        "      path: ${output}",
    ]
    .join("\n");

    // Validate graph via /v1/check-config with include_dot=true
    let check_req = json!({
        "yaml": graph_yaml,
        "params": { "input": "numbers.txt", "output": "copied.txt" },
        "include_dot": true,
    })
    .to_string();
    let (status, _, body) = server.request(
        "POST",
        "/v1/check-config",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        check_req.as_bytes(),
    );
    assert_eq!(status, 200);
    let check_json: Value = serde_json::from_slice(&body).unwrap();
    assert_eq!(check_json["ok"], true);
    assert_eq!(check_json["sandbox"]["ok"], true);
    assert!(
        check_json["dot"]
            .as_str()
            .is_some_and(|d| d.contains("digraph")),
        "expected validated DOT in check-config response: {check_json}"
    );

    // check-config flags host paths in sandbox metadata without failing syntax check
    let sandbox_check_req = json!({
        "yaml": "nodes:\n  - name: src\n    kernel: FileSource\n    output_ports: [values]\n    options:\n      path: /etc/passwd\n",
    })
    .to_string();
    let (status, _, body) = server.request(
        "POST",
        "/v1/check-config",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        sandbox_check_req.as_bytes(),
    );
    assert_eq!(status, 200);
    let sandbox_check_json: Value = serde_json::from_slice(&body).unwrap();
    assert_eq!(sandbox_check_json["sandbox"]["allow_host_paths"], false);
    assert_eq!(sandbox_check_json["sandbox"]["ok"], false);
    assert!(sandbox_check_json["sandbox"]["error"].as_str().is_some());

    let job_req = json!({
        "pipeline": "test-copy",
        "upload_id": upload_id,
        "output_name": "copied.txt",
        "yaml": graph_yaml,
    })
    .to_string();

    let (status, _, body) = server.request(
        "POST",
        "/v1/jobs",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        job_req.as_bytes(),
    );
    assert_eq!(status, 202);
    let created: Value = serde_json::from_slice(&body).unwrap();
    let job_id = created["job_id"].as_str().unwrap().to_string();

    // Stream SSE until terminal event closes connection
    let sse_path = format!("/v1/jobs/{job_id}/events?token={}", server.token);
    let (status, headers, sse_body) = server.request("GET", &sse_path, &[], &[]);
    assert_eq!(status, 200);
    assert!(headers.contains("text/event-stream"));
    let sse_text = String::from_utf8_lossy(&sse_body);
    assert!(
        sse_text.contains("event: done"),
        "unexpected SSE:\n{sse_text}"
    );

    // Full output fetch
    let output_path = format!("/v1/jobs/{job_id}/output");
    let (status, _, out_bytes) = server.request(
        "GET",
        &output_path,
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    assert_eq!(out_bytes, sample_input);

    // Byte-range fetch (used by browser <video> seeking)
    let (status, headers, partial_bytes) = server.request(
        "GET",
        &output_path,
        &[("Authorization", auth.as_str()), ("Range", "bytes=0-2")],
        &[],
    );
    assert_eq!(status, 206);
    assert!(headers.contains("Content-Range: bytes 0-2/9"));
    assert_eq!(partial_bytes, b"11\n");

    // Trace and diag-dot artifacts exist
    let (status, _, trace_bytes) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/trace"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    assert!(!trace_bytes.is_empty());

    let (status, _, dot_bytes) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/diag-dot"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    assert!(String::from_utf8_lossy(&dot_bytes).contains("digraph"));

    // Prometheus metrics & reproducible YAML artifacts exist
    let (status, _, job_body) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    let job_json: Value = serde_json::from_slice(&job_body).unwrap();
    assert_eq!(job_json["artifacts"]["metrics_available"], true);
    assert_eq!(job_json["artifacts"]["yaml_available"], true);

    let (status, headers, metrics_bytes) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/metrics"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    assert!(headers.contains("text/plain; version=0.0.4"));
    let metrics_text = String::from_utf8_lossy(&metrics_bytes);
    assert!(
        metrics_text.contains("lamflow_"),
        "unexpected Prometheus metrics:\n{metrics_text}"
    );

    let (status, _, yaml_bytes) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/yaml"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    assert_eq!(String::from_utf8_lossy(&yaml_bytes), graph_yaml);

    // SSE Last-Event-ID resume skips already-delivered events
    let event_ids: Vec<u64> = sse_text
        .lines()
        .filter_map(|line| line.strip_prefix("id: "))
        .filter_map(|v| v.trim().parse::<u64>().ok())
        .collect();
    assert!(
        event_ids.len() >= 2,
        "expected multiple SSE events: {sse_text}"
    );
    let resume_from = event_ids[0];
    let last_id = *event_ids.last().unwrap();
    let (status, _, resumed_body) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/events"),
        &[
            ("Authorization", auth.as_str()),
            ("Last-Event-ID", &resume_from.to_string()),
        ],
        &[],
    );
    assert_eq!(status, 200);
    let resumed_text = String::from_utf8_lossy(&resumed_body);
    assert!(!resumed_text.contains(&format!("id: {resume_from}\n")));
    assert!(resumed_text.contains(&format!("id: {last_id}\n")));

    // Query parameter ?after_event_id=<last_id> replays zero events on a terminal job
    let (status, _, empty_resume) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/events?after_event_id={last_id}"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    assert!(
        empty_resume.is_empty(),
        "expected empty replay after last event id, got: {}",
        String::from_utf8_lossy(&empty_resume)
    );

    // DELETE /v1/uploads/:id removes staged upload and returns 404 on second delete
    let (status, _, del_body) = server.request(
        "DELETE",
        &format!("/v1/uploads/{upload_id}"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 200);
    let del_json: Value = serde_json::from_slice(&del_body).unwrap();
    assert_eq!(del_json["ok"], true);
    assert_eq!(del_json["deleted"], true);

    let (status, _, _) = server.request(
        "DELETE",
        &format!("/v1/uploads/{upload_id}"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(status, 404);
}

#[test]
fn studio_plugins_inventory_and_protocol_schema_valid() {
    // 1. Validate docs/studio-protocol.schema.json is well-formed JSON with expected defs
    let schema_path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../docs/studio-protocol.schema.json");
    let schema_raw = std::fs::read_to_string(&schema_path)
        .unwrap_or_else(|e| panic!("failed to read {}: {e}", schema_path.display()));
    let schema: Value = serde_json::from_str(&schema_raw).expect("valid protocol schema JSON");
    assert_eq!(
        schema["$schema"],
        "https://json-schema.org/draft/2020-12/schema"
    );
    for def in [
        "healthResponse",
        "capabilitiesResponse",
        "kernelEntry",
        "pluginEntry",
        "uploadResponse",
        "jobResponse",
        "errorResponse",
    ] {
        assert!(
            schema["$defs"][def].is_object(),
            "missing schema $defs.{def}"
        );
    }

    // 2. Spawn lamflow studio with a synthetic LAMFLOW_PLUGIN_HOME containing one compatible
    //    and one incompatible installed plugin, and verify /v1/plugins omits host paths.
    let stamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    let plugin_home = std::env::temp_dir().join(format!("lamflow-studio-plugin-home-{stamp}"));
    let fake_dir = plugin_home.join("plugins/lamflow-demo/v0.1.0");
    std::fs::create_dir_all(&fake_dir).unwrap();
    std::fs::write(fake_dir.join("plugin.json"), "{}").unwrap();

    let target = match (std::env::consts::OS, std::env::consts::ARCH) {
        ("linux", "x86_64") => "linux-x86_64".to_string(),
        ("linux", "aarch64") => "linux-aarch64".to_string(),
        ("macos", "aarch64") => "macos-arm64".to_string(),
        ("macos", "x86_64") => "macos-x86_64".to_string(),
        ("windows", "x86_64") => "windows-x86_64".to_string(),
        ("windows", "aarch64") => "windows-arm64".to_string(),
        (os, arch) => format!("{os}-{arch}"),
    };
    let installed_manifest = json!({
        "schema_version": 1,
        "plugins": {
            "lamflow-demo": {
                "name": "lamflow-demo",
                "version": "0.1.0",
                "tag": "v0.1.0",
                "target": target,
                "kind": "header_only",
                "core_abi": lamflow::ffi::ABI_VERSION,
                "plugin_abi": lamflow::PLUGIN_ABI_VERSION,
                "min_lamflow_version": "0.1.0",
                "required_features": ["kernel_hooks"],
                "optional_features": [],
                "entrypoint": null,
                "kernels": ["DemoNode"],
                "source": "local",
                "sha256": "0000000000000000000000000000000000000000000000000000000000000000",
                "install_dir": "plugins/lamflow-demo/v0.1.0"
            },
            "lamflow-future": {
                "name": "lamflow-future",
                "version": "9.0.0",
                "tag": "v9.0.0",
                "target": target,
                "kind": "header_only",
                "core_abi": lamflow::ffi::ABI_VERSION,
                "plugin_abi": lamflow::PLUGIN_ABI_VERSION,
                "min_lamflow_version": "99.0.0",
                "required_features": [],
                "optional_features": [],
                "entrypoint": null,
                "kernels": ["FutureNode"],
                "source": "local",
                "sha256": "0000000000000000000000000000000000000000000000000000000000000000",
                "install_dir": "plugins/lamflow-demo/v0.1.0"
            }
        }
    });
    std::fs::write(
        plugin_home.join("installed.json"),
        serde_json::to_string_pretty(&installed_manifest).unwrap(),
    )
    .unwrap();

    let work_dir = std::env::temp_dir().join(format!("lamflow-studio-plugin-work-{stamp}"));
    let mut child = Command::new(cli_bin())
        .args([
            "studio",
            "--host",
            "127.0.0.1",
            "--port",
            "0",
            "--token",
            "plugin-tok",
            "--work-dir",
        ])
        .arg(&work_dir)
        .arg("--json")
        .env("LAMFLOW_PLUGIN_HOME", &plugin_home)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("spawn lamflow studio with LAMFLOW_PLUGIN_HOME");

    let mut reader = BufReader::new(child.stdout.take().unwrap());
    let mut line = String::new();
    reader.read_line(&mut line).unwrap();
    let info: Value = serde_json::from_str(line.trim()).unwrap();
    assert_eq!(info["protocol_semver"], "1.2.0");
    let port = info["port"].as_u64().unwrap() as u16;
    let server = StudioServer {
        child,
        port,
        token: "plugin-tok".into(),
        work_dir,
    };

    let (status, _, body) = server.request(
        "GET",
        "/v1/plugins",
        &[("Authorization", "Bearer plugin-tok")],
        &[],
    );
    assert_eq!(status, 200);
    let body_str = String::from_utf8_lossy(&body);
    assert!(
        !body_str.contains(plugin_home.to_str().unwrap()),
        "plugin inventory must not expose host filesystem paths: {body_str}"
    );
    let resp: Value = serde_json::from_slice(&body).unwrap();
    let plugins = resp["plugins"].as_array().unwrap();
    assert_eq!(plugins.len(), 2);

    let demo = plugins
        .iter()
        .find(|p| p["name"] == "lamflow-demo")
        .unwrap();
    assert_eq!(demo["compatible"], true);
    assert_eq!(demo["present"], true);
    assert!(demo["compatibility_error"].is_null());
    assert!(demo.get("install_dir").is_none());

    let future = plugins
        .iter()
        .find(|p| p["name"] == "lamflow-future")
        .unwrap();
    assert_eq!(future["compatible"], false);
    assert!(future["compatibility_error"]
        .as_str()
        .is_some_and(|e| e.contains("99.0.0")));

    drop(server);
    let _ = std::fs::remove_dir_all(&plugin_home);
}

#[test]
fn studio_multi_upload_job_and_sandbox_isolation() {
    let server = StudioServer::spawn("multi-tok-99");
    let auth = format!("Bearer {}", server.token);

    let (st1, _, b1) = server.request(
        "POST",
        "/v1/uploads?filename=a.txt",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "text/plain"),
        ],
        b"10\n20\n",
    );
    assert_eq!(st1, 201);
    let u1: Value = serde_json::from_slice(&b1).unwrap();
    let up1 = u1["upload_id"].as_str().unwrap().to_string();

    let (st2, _, b2) = server.request(
        "POST",
        "/v1/uploads?filename=a.txt",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "text/plain"),
        ],
        b"30\n40\n",
    );
    assert_eq!(st2, 201);
    let u2: Value = serde_json::from_slice(&b2).unwrap();
    let up2 = u2["upload_id"].as_str().unwrap().to_string();

    // Reject reserved key `output` in uploads map
    let bad_uploads = json!({
        "pipeline": "bad-multi",
        "yaml": "nodes:\n  - name: s\n    kernel: FileSource\n    output_ports: [v]\n    options: { path: ${input} }\n",
        "uploads": { "output": up1 },
    })
    .to_string();
    let (bad_st, _, _) = server.request(
        "POST",
        "/v1/jobs",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        bad_uploads.as_bytes(),
    );
    assert_eq!(bad_st, 400);

    // Valid dual-upload job (even with identical filenames `a.txt`)
    let dual_yaml = r#"nodes:
  - name: src1
    kernel: FileSource
    output_ports: [a]
    options:
      path: ${input}
  - name: src2
    kernel: FileSource
    output_ports: [b]
    options:
      path: ${extra_input}
  - name: sink
    kernel: FileSink
    input_ports: [b]
    options:
      path: ${output}
"#;
    let create_body = json!({
        "pipeline": "multi-upload-test",
        "yaml": dual_yaml,
        "uploads": {
            "input": up1,
            "extra_input": up2,
        },
        "params": {
            "extra_input": "/etc/passwd",
        },
        "output_name": "out.txt",
    })
    .to_string();
    let (create_st, _, create_resp_bytes) = server.request(
        "POST",
        "/v1/jobs",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        create_body.as_bytes(),
    );
    assert_eq!(
        create_st,
        202,
        "body: {}",
        String::from_utf8_lossy(&create_resp_bytes)
    );
    let created: Value = serde_json::from_slice(&create_resp_bytes).unwrap();
    let job_id = created["job_id"].as_str().unwrap();

    // Poll until job completes
    let mut final_status = String::new();
    for _ in 0..80 {
        let (st, _, b) = server.request(
            "GET",
            &format!("/v1/jobs/{job_id}"),
            &[("Authorization", auth.as_str())],
            &[],
        );
        assert_eq!(st, 200);
        let j: Value = serde_json::from_slice(&b).unwrap();
        final_status = j["status"].as_str().unwrap_or("").to_string();
        if final_status == "completed" || final_status == "failed" {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    assert_eq!(final_status, "completed");

    let (out_st, _, out_bytes) = server.request(
        "GET",
        &format!("/v1/jobs/{job_id}/output"),
        &[("Authorization", auth.as_str())],
        &[],
    );
    assert_eq!(out_st, 200);
    let out_text = String::from_utf8_lossy(&out_bytes);
    assert!(
        out_text.contains("30") && out_text.contains("40"),
        "unexpected output: {out_text}"
    );
    assert!(
        !out_text.contains("root:"),
        "sandbox allowed host path override!"
    );

    // Attempting to bind a path placeholder via params WITHOUT uploads must fail
    let inject_body = json!({
        "pipeline": "inject-test",
        "yaml": dual_yaml,
        "upload_id": up1,
        "params": {
            "extra_input": "/etc/passwd",
        },
        "output_name": "out2.txt",
    })
    .to_string();
    let (inj_st, _, inj_bytes) = server.request(
        "POST",
        "/v1/jobs",
        &[
            ("Authorization", auth.as_str()),
            ("Content-Type", "application/json"),
        ],
        inject_body.as_bytes(),
    );
    assert_eq!(inj_st, 202);
    let inj: Value = serde_json::from_slice(&inj_bytes).unwrap();
    let inj_id = inj["job_id"].as_str().unwrap();
    let mut inj_status = String::new();
    for _ in 0..80 {
        let (_, _, b) = server.request(
            "GET",
            &format!("/v1/jobs/{inj_id}"),
            &[("Authorization", auth.as_str())],
            &[],
        );
        let j: Value = serde_json::from_slice(&b).unwrap();
        inj_status = j["status"].as_str().unwrap_or("").to_string();
        if inj_status == "completed" || inj_status == "failed" {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    assert_eq!(
        inj_status, "failed",
        "sandboxed path placeholder must not accept host path from params"
    );
}
