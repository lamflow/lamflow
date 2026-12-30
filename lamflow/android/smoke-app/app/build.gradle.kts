plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

fun resolveLamflowVersion(): String {
    providers.gradleProperty("lamflowVersion").orNull?.let { if (it.isNotBlank()) return it.trim() }
    val rootCmake = rootProject.projectDir.resolve("../../../CMakeLists.txt")
    if (rootCmake.isFile) {
        val match = Regex("""project\s*\(\s*lamflow\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+(?:[-+][A-Za-z0-9.]+)?)""")
            .find(rootCmake.readText())
        if (match != null) return match.groupValues[1]
    }
    return "0.12.0"
}

val lamflowVersion = resolveLamflowVersion()
val smokeStl = providers.gradleProperty("smokeStl").orElse("c++_shared").get()
val configuredNdkVersion = providers.gradleProperty("lamflowNdkVersion").orNull

android {
    namespace = "dev.lamflow.smoke"
    compileSdk = 35
    if (!configuredNdkVersion.isNullOrBlank()) {
        ndkVersion = configuredNdkVersion
    }

    defaultConfig {
        applicationId = "dev.lamflow.smoke"
        minSdk = 24
        targetSdk = 35
        versionCode = 1
        versionName = "1.0"

        ndk {
            abiFilters += listOf("arm64-v8a")
        }
        externalNativeBuild {
            cmake {
                arguments += listOf("-DANDROID_STL=$smokeStl")
            }
        }
    }

    buildFeatures {
        prefab = true
    }

    packaging {
        jniLibs {
            pickFirsts += "**/liblamflow.so"
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}

dependencies {
    // 1-line LamFlow dependency (brings Kotlin dev.lamflow.* + Prefab C++ headers & liblamflow.so)
    implementation("io.github.lamflow:lamflow-android:$lamflowVersion")
}
