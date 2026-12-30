import groovy.json.JsonOutput
import groovy.json.JsonSlurper
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream

plugins {
    id("com.android.library")
    id("org.jetbrains.kotlin.android")
    id("maven-publish")
    id("signing")
}

// Resolve LamFlow version from root CMakeLists.txt unless overridden via -PlamflowVersion=...
fun resolveLamflowVersion(): String {
    providers.gradleProperty("lamflowVersion").orNull?.let { if (it.isNotBlank()) return it.trim() }
    val rootCmake = rootProject.projectDir.resolve("../../CMakeLists.txt")
    if (rootCmake.isFile) {
        val match = Regex("""project\s*\(\s*lamflow\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+(?:[-+][A-Za-z0-9.]+)?)""")
            .find(rootCmake.readText())
        if (match != null) return match.groupValues[1]
    }
    return "0.12.0"
}

val lamflowVersion: String = resolveLamflowVersion()
val lamflowGroup: String = providers.gradleProperty("lamflowGroup").orNull ?: "io.github.lamflow"
val lamflowAndroidSdkDir: String = providers.gradleProperty("lamflowAndroidSdkDir").orNull
    ?: System.getenv("LAMFLOW_ANDROID_SDK_DIR")
    ?: rootProject.projectDir.resolve(".sdk/android-arm64").absolutePath
val lamflowNdkVersion: String? = providers.gradleProperty("lamflowNdkVersion").orNull
val prefabHeadersDir: File = File(lamflowAndroidSdkDir, "include")

android {
    namespace = "dev.lamflow"
    compileSdk = 35
    if (!lamflowNdkVersion.isNullOrBlank()) {
        ndkVersion = lamflowNdkVersion
    }

    defaultConfig {
        minSdk = 24
        consumerProguardFiles("consumer-rules.pro")

        ndk {
            abiFilters += "arm64-v8a"
        }

        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DANDROID_STL=c++_static",
                    "-DANDROID_CPP_FEATURES=rtti exceptions",
                    "-DLAMFLOW_ANDROID_SDK_DIR=${File(lamflowAndroidSdkDir).absolutePath}",
                )
                targets += listOf("lamflow", "lamflow_jni")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    buildFeatures {
        prefabPublishing = true
    }

    prefab {
        create("lamflow") {
            headers = prefabHeadersDir.absolutePath
            libraryName = "liblamflow"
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

    publishing {
        singleVariant("release") {
            withSourcesJar()
            withJavadocJar()
        }
    }
}

// liblamflow.so links a private static libc++ hidden by `lamflow_exports.map` (`local: *;`) and
// exports strictly pure-C ABI symbols (`lamflow_*`). Setting `"stl": "none"` in Prefab's
// abi.json (per the Prefab C-API shared-library specification) lets downstream Android apps
// link `lamflow-android::lamflow` regardless of whether they use `c++_static`, `c++_shared`, or `none`.
@Suppress("UNCHECKED_CAST")
fun rewritePrefabStlToNone(aarFile: File) {
    if (!aarFile.isFile) return
    val tmp = File(aarFile.parentFile, "${aarFile.name}.tmp")
    ZipFile(aarFile).use { zip ->
        ZipOutputStream(tmp.outputStream().buffered()).use { out ->
            val entries = zip.entries()
            while (entries.hasMoreElements()) {
                val entry = entries.nextElement()
                val newEntry = ZipEntry(entry.name)
                if (entry.time != -1L) newEntry.time = entry.time
                out.putNextEntry(newEntry)
                if (!entry.isDirectory) {
                    if (entry.name.startsWith("prefab/modules/lamflow/libs/") && entry.name.endsWith("/abi.json")) {
                        val parsed = JsonSlurper().parseText(zip.getInputStream(entry).reader().readText())
                            as MutableMap<String, Any?>
                        parsed["stl"] = "none"
                        val updated = JsonOutput.prettyPrint(JsonOutput.toJson(parsed)) + "\n"
                        out.write(updated.toByteArray(Charsets.UTF_8))
                    } else {
                        zip.getInputStream(entry).use { it.copyTo(out) }
                    }
                }
                out.closeEntry()
            }
        }
    }
    if (!tmp.renameTo(aarFile)) {
        tmp.copyTo(aarFile, overwrite = true)
        tmp.delete()
    }
}

tasks.configureEach {
    if (name == "bundleReleaseAar" || name == "bundleDebugAar") {
        doLast {
            outputs.files.filter { it.extension == "aar" }.forEach { aar ->
                rewritePrefabStlToNone(aar)
            }
        }
    }
}

afterEvaluate {
    publishing {
        publications {
            create<MavenPublication>("release") {
                groupId = lamflowGroup
                artifactId = "lamflow-android"
                version = lamflowVersion
                from(components["release"])

                pom {
                    name.set("LamFlow Android SDK")
                    description.set("Dataflow-graph compute engine for Android: Prefab C/C++ headers, arm64-v8a native engine with bundled kernels, and Kotlin graph wrapper.")
                    url.set("https://github.com/lamflow/lamflow")
                    licenses {
                        license {
                            name.set("Apache-2.0")
                            url.set("https://www.apache.org/licenses/LICENSE-2.0.txt")
                        }
                    }
                    developers {
                        developer {
                            id.set("lamflow")
                            name.set("LamFlow Maintainers")
                            url.set("https://github.com/lamflow")
                        }
                    }
                    scm {
                        url.set("https://github.com/lamflow/lamflow")
                        connection.set("scm:git:https://github.com/lamflow/lamflow.git")
                        developerConnection.set("scm:git:ssh://git@github.com:lamflow/lamflow.git")
                    }
                }
            }
        }
        repositories {
            maven {
                name = "localStaging"
                url = uri(layout.buildDirectory.dir("maven-repo"))
            }
        }
    }

    val signingKey = providers.gradleProperty("signingInMemoryKey").orNull
        ?: System.getenv("SIGNING_KEY")
    val signingPassword = providers.gradleProperty("signingInMemoryKeyPassword").orNull
        ?: System.getenv("SIGNING_PASSWORD")
    val signingKeyId = providers.gradleProperty("signingInMemoryKeyId").orNull
        ?: System.getenv("SIGNING_KEY_ID")
    if (!signingKey.isNullOrBlank()) {
        signing {
            if (!signingKeyId.isNullOrBlank()) {
                useInMemoryPgpKeys(signingKeyId, signingKey, signingPassword ?: "")
            } else {
                useInMemoryPgpKeys(signingKey, signingPassword ?: "")
            }
            sign(publishing.publications["release"])
        }
    }
}
