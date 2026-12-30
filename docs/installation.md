# Installing LamFlow

LamFlow ships prebuilt binaries across Python, native CLI & C/C++ SDK, Rust, Android, and Apple platforms — no local C++ or Rust compilation required.

## 1. Python (`lamflow`)

```bash
pip install lamflow
```

Prebuilt wheels cover Python 3.8–3.12 on Linux `x86_64` / `aarch64`, macOS `arm64` (Python 3.9–3.12), and Windows `x64`. FFmpeg media kernels load your system FFmpeg 7.x libraries dynamically without bundling LGPL/GPL binaries inside the wheel.

## 2. One-Line Native CLI & C/C++ SDK Installer

### Linux (`x86_64`, `aarch64`) & macOS (`arm64`)

```bash
curl -fsSL https://lamflow.github.io/lamflow/install.sh | sh
```

Optional flags (pass via `sh -s -- ...` or environment variables):

```bash
# Install with FFmpeg media plugins into a custom prefix
curl -fsSL https://lamflow.github.io/lamflow/install.sh | sh -s -- --with-ffmpeg --prefix "$HOME/.lamflow"

# Pin a specific release tag
curl -fsSL https://lamflow.github.io/lamflow/install.sh | sh -s -- --version v0.12.0
```

### Windows (`x64`)

```powershell
irm https://lamflow.github.io/lamflow/install.ps1 | iex
```

With options:

```powershell
& ([scriptblock]::Create((irm https://lamflow.github.io/lamflow/install.ps1))) -Version v0.12.0 -WithFfmpeg -AddToPath
```

Both installers verify the downloaded archive against the release's `SHA256SUMS.txt` before extraction and install a self-contained SDK usable directly with CMake (`-DCMAKE_PREFIX_PATH=$HOME/.lamflow`).

## 3. Homebrew (macOS `arm64` & Linux)

Install from the official [`lamflow/homebrew-tap`](https://github.com/lamflow/homebrew-tap) repository (supports macOS `arm64`, Linux `x86_64`, and Linux `aarch64`):

```bash
brew tap lamflow/tap
brew install lamflow
# Or with FFmpeg media kernel plugins (VideoDecode / AudioDecode / MediaCapture):
brew install lamflow-ffmpeg
```

CMake consumers can point directly at the Homebrew-installed C/C++ SDK:

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH="$(brew --prefix lamflow)/libexec"
```

See [`packaging/homebrew/README.md`](../packaging/homebrew/README.md) for maintainer formula regeneration.

## 4. Rust Engine Crate

```bash
cargo add lamflow
```

## 5. Android SDK (Prefab AAR / Maven Central)

Download and unpack `lamflow-android-v0.12.0-maven.zip` from GitHub Releases and point Gradle at that local Maven repository (or use Maven Central once version `0.12.0` is published):

```kotlin
// app/build.gradle.kts
android {
    buildFeatures {
        prefab = true
    }
}

dependencies {
    implementation("io.github.lamflow:lamflow-android:0.12.0")
}
```

Native C/C++ code can immediately `find_package(lamflow-android REQUIRED CONFIG)` and link `lamflow-android::lamflow` under either `c++_shared` or `c++_static` (the Prefab module exports pure Core ABI v6 C symbols with `"stl": "none"` and 16 KB page alignment). See [lamflow/android/README.md](../lamflow/android/README.md).

## 6. Apple SDK (`CLamFlow.xcframework` / SwiftPM)

Add the official [`lamflow/lamflow-apple`](https://github.com/lamflow/lamflow-apple) SwiftPM package directly in `Package.swift` or Xcode (**File → Add Package Dependencies…**):

```swift
// Package.swift
dependencies: [
    .package(url: "https://github.com/lamflow/lamflow-apple.git", from: "0.12.0"),
]
```

It bundles the idiomatic Swift wrapper (`import LamFlow`) and fetches the SHA-256 verified `CLamFlow.xcframework` (`ios-arm64`, `ios-arm64-simulator`, `macos-arm64`, plus `PrivacyInfo.xcprivacy` and C/C++ headers) from [GitHub Releases](https://github.com/lamflow/lamflow/releases).

See [`lamflow/apple/README.md`](../lamflow/apple/README.md) for Swift usage examples, direct `.binaryTarget` integration, and local macOS XCFramework builds.

## 7. Out-of-Tree AI & Media Plugins

All 5 official companion plugins publish relocatable, SHA-256 verified archives for `linux-x86_64`, `linux-aarch64`, `macos-arm64`, and `windows-x86_64` (plus `android-arm64` static SDKs for NCNN and Llama). Once the CLI is installed:

```bash
lamflow plugin search
lamflow plugin install lamflow-onnx
lamflow plugin install lamflow-ncnn
lamflow plugin install lamflow-whisper
lamflow plugin install lamflow-llama
lamflow plugin install lamflow-tts
```

## Maintainer Distribution Automation

- **Homebrew tap update**: `python3 scripts/generate_homebrew_formula.py --version vX.Y.Z --checksums SHA256SUMS.txt --out Formula/lamflow.rb`
- **Maven Central upload**: build signed artifacts via `ORG_GRADLE_PROJECT_signingInMemoryKey=... ./scripts/build_android_aar.sh --version X.Y.Z` then upload via `./scripts/publish_maven_central.sh dist/android/lamflow-android-vX.Y.Z-maven.zip`
- **SwiftPM package sync**: `./scripts/sync_swiftpm_package.sh --version vX.Y.Z --checksums-file SHA256SUMS.txt --out-dir /path/to/lamflow-apple`
