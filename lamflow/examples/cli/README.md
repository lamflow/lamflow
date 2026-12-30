# CLI example

This graph reads one `i64` per line, multiplies each value by three with the
bundled C++ `ScaleKernel`, and writes one `i64` per line.

Build a CLI that includes the bundled C++ kernels:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DLAMFLOW_BUILD_CLI=ON -DLAMFLOW_BUILD_TESTS=OFF
cmake --build build --target lamflow_cli
```

Run the example from the repository root:

```sh
./lamflow/cli/target/release/lamflow \
  run lamflow/examples/cli/task.yaml --json
```

The generated `lamflow/examples/cli/output.txt` contains:

```text
3
6
9
12
```

`FileSource` and `FileSink` are CLI-only Rust kernels. Their `path` option is
resolved relative to the task file, so the command works from any current
directory. Engine and kernel logs are written to stderr; `--json` keeps stdout
machine-readable.
