# LamFlow Android SDK (Prefab AAR + Kotlin)

First-class Android packaging for LamFlow shipping **Kotlin bindings (`dev.lamflow.*`)**, **26 bundled C++ kernels**, and **Prefab C/C++ native headers & `liblamflow.so`** in a single `arm64-v8a` AAR (`io.github.lamflow:lamflow-android`, minSdk 24, 16 KB page-aligned for Android 15+ Play compliance).

## Highlights

- **1-line Gradle dependency** — brings both the Kotlin API (`LamFlow`, `Graph`, `Packet`, `Input`, `Poller`, `BufferData`) and Prefab C/C++ integration (`find_package(lamflow-android REQUIRED CONFIG)`).
- **STL-agnostic Prefab (`stl: "none"`)** — `liblamflow.so` links a private static `libc++` hidden behind a linker version script (`lamflow_exports.map`) and exports strictly pure-C ABI symbols (`lamflow_*`), so downstream apps can link `lamflow-android::lamflow` with **`c++_shared`**, **`c++_static`**, or pure C without ABI/STL conflicts.
- **Single process-wide registry** — Kotlin `Graph` and custom C++ Prefab kernels share the same `liblamflow.so` kernel/type registry in-process.
- **Android 15+ 16 KB page-size compliant** — both `liblamflow.so` and `liblamflow_jni.so` are linked with `-Wl,-z,max-page-size=16384` (`PT_LOAD` alignment `0x4000`).
- **Bundled ProGuard / R8 consumer rules** — preserves JNI entry points and `Observer` callbacks automatically.

## Quick Start

### 1. Add the Maven repository & dependency

Download and unpack `lamflow-android-<tag>-maven.zip` from [GitHub Releases](https://github.com/lamflow/lamflow/releases) (or build locally below), then point Gradle at the repository:

```kotlin
// settings.gradle.kts
dependencyResolutionManagement {
    repositories {
        maven { url = uri("file:///path/to/maven-repo") }
        google()
        mavenCentral()
    }
}
```

```kotlin
// app/build.gradle.kts
android {
    buildFeatures {
        prefab = true
    }
    packaging {
        jniLibs {
            // Avoid duplicate-packaging warnings when Prefab and AAR jni/ both carry liblamflow.so
            pickFirsts += "**/liblamflow.so"
        }
    }
}

dependencies {
    implementation("io.github.lamflow:lamflow-android:0.12.0")
}
```

### 2. Run a graph from Kotlin

```kotlin
import dev.lamflow.Graph
import dev.lamflow.LamFlow
import dev.lamflow.Packet

LamFlow.installPlatformLogSink()

val yaml = """
    input_ports: ["x"]
    output_ports: ["y"]
    nodes:
      - name: "scale"
        kernel: "ScaleKernel"
        input_ports: ["x"]
        output_ports: ["y"]
        options: { factor: 3 }
""".trimIndent()

Graph.fromYaml(yaml).use { graph ->
    graph.addPoller("y").use { poller ->
        graph.start()
        graph.input("x").use { input ->
            input.send(Packet.fromLong(7L, timestamp = 1L))
            // Zero-downtime live option update (merge-patch, replace, or scheduled effectiveTs)
            graph.updateNodeOptions("scale", """{"factor": 5}""")
            input.send(Packet.fromLong(7L, timestamp = 2L))
            input.closeInput() // signal EOF on stream (close() only frees the handle)
        }
        while (true) {
            val pkt = poller.next() ?: break
            pkt.use { println("output = ${it.asLong()}") }
        }
        println("active scale options = ${graph.nodeOptions("scale")}")
        graph.waitDone()
    }
}

// Dynamically verify & load a packaged Plugin ABI v3 library (supports both
// extractNativeLibs=true and 16 KB uncompressed APK / split-APK installs):
// val pluginPath = LamFlow.resolvePluginPath(applicationInfo, "my_plugin")
// val info = LamFlow.verifyPlugin(pluginPath)
// LamFlow.loadPlugin(pluginPath)
```

### 3. Add a custom C++ kernel via Prefab (optional)

```cmake
# app/src/main/cpp/CMakeLists.txt
cmake_minimum_required(VERSION 3.22.1)
project(my_kernels LANGUAGES CXX)

find_package(lamflow-android REQUIRED CONFIG)

add_library(my_kernels SHARED my_kernel.cc)
target_compile_features(my_kernels PRIVATE cxx_std_17)
target_link_libraries(my_kernels PRIVATE lamflow-android::lamflow)
```

Include `"lamflow/flow.hpp"`, register your kernel with `LAMFLOW_REGISTER_KERNEL(MyKernel)`, and call `System.loadLibrary("my_kernels")` (or build a Plugin ABI v3 DSO with `"lamflow/plugin.hpp"` and call `LamFlow.loadPlugin(path)`) — the kernel is immediately usable from YAML graphs executed via `dev.lamflow.Graph`.

See [`smoke-app/`](smoke-app) for a complete end-to-end consumer app verified on physical `arm64-v8a` hardware with both `ANDROID_STL=c++_shared` and `ANDROID_STL=c++_static`.

## Building Locally

```bash
# Prerequisites: JDK 17, Android SDK (API 35) + NDK r27, Rust aarch64-linux-android target
rustup target add aarch64-linux-android

# Build Prefab AAR + local Maven repo + verify ELF/Prefab/16KB invariants
./scripts/build_android_aar.sh

# Or reuse an already-installed static android-arm64 SDK
./scripts/build_android_aar.sh --sdk-dir /path/to/lamflow-v0.12.0-android-arm64

# Verify the 1-line Prefab consumer smoke app with both STL modes
cd lamflow/android/smoke-app
../gradlew :app:assembleDebug -PsmokeStl=c++_shared --no-daemon
../gradlew :app:assembleDebug -PsmokeStl=c++_static --no-daemon
```
