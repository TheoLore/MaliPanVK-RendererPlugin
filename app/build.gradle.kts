import org.gradle.api.GradleException
import java.util.Properties

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.jetbrains.kotlin.android)
}

// PANVK_SHIM_DIAG: 0 = clean release shim, 1 = diagnostic shim (TRACE/PROF/stderr).
// Override from the command line with: ./gradlew assembleRelease -PpanvkShimDiag=1
val panvkShimDiag: String = (project.findProperty("panvkShimDiag") as String?)
    ?.trim()
    ?.takeIf { it == "0" || it == "1" }
    ?: "0"

// Release signing is configured through an untracked keystore.properties file
// (see keystore.properties.example and README.md). Without it, the release
// build is left unsigned; debug builds are unaffected.
val keystorePropertiesFile = rootProject.file("keystore.properties")
val keystoreProperties = Properties().apply {
    if (keystorePropertiesFile.exists()) {
        keystorePropertiesFile.inputStream().use { load(it) }
    }
}
val hasReleaseKeystore = keystorePropertiesFile.exists() &&
    listOf("storeFile", "storePassword", "keyAlias", "keyPassword").all {
        !keystoreProperties.getProperty(it).isNullOrBlank()
    }

// libvulkan_panfrost.so is built from the vendored mali-panvk sources in
// third_party/mali-panvk. The output is added to the main jniLibs source set
// and merged into the APK alongside the CMake-built shim libraries.
val panvkGeneratedDir = layout.buildDirectory.dir("panvk/generated")

android {
    namespace = "io.github.theolore.malipanvk"
    compileSdk = 34
    ndkVersion = "29.0.14206865"

    defaultConfig {
        applicationId = "io.github.theolore.malipanvk"
        minSdk = 31
        targetSdk = 34
        versionCode = 4
        versionName = "1.1.0"

        // Mali-only, 64-bit ARM devices.
        ndk {
            abiFilters += "arm64-v8a"
        }

        // CopperLauncher V1 renderer plugin metadata (read from AndroidManifest).
        resValue("string", "app_name", "Mali PanVK Renderer")
        manifestPlaceholders["des"] = "Mali PanVK (Vulkan)"
        manifestPlaceholders["renderer"] = "panvk-panfrost:libGLMojo.so:libEGL.so"
        manifestPlaceholders["boatEnv"] = "DLOPEN=libvulkan.so"
        manifestPlaceholders["pojavEnv"] = "DLOPEN=libvulkan.so"
        manifestPlaceholders["minMCVer"] = "26.2"
        manifestPlaceholders["maxMCVer"] = ""

        externalNativeBuild {
            cmake {
                arguments += "-DPANVK_SHIM_DIAG=$panvkShimDiag"
            }
        }
    }

    sourceSets {
        getByName("main") {
            jniLibs.srcDir(panvkGeneratedDir)
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    signingConfigs {
        if (hasReleaseKeystore) {
            create("release") {
                storeFile = rootProject.file(keystoreProperties.getProperty("storeFile"))
                storePassword = keystoreProperties.getProperty("storePassword")
                keyAlias = keystoreProperties.getProperty("keyAlias")
                keyPassword = keystoreProperties.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        debug {
            isMinifyEnabled = false
        }
        release {
            isMinifyEnabled = false
            isShrinkResources = false
            if (hasReleaseKeystore) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
    }

    // Copper resolves plugin libraries through nativeLibraryDir, so native
    // libraries must be extracted from the APK (keep legacy packaging and
    // android:extractNativeLibs="true" in the manifest).
    packaging {
        jniLibs {
            useLegacyPackaging = true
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

// Registered after the android block so android.ndkDirectory resolves the
// configured NDK version (r29) rather than AGP's default.
val buildPanVK = tasks.register<Exec>("buildPanVK") {
    group = "build"
    description = "Builds libvulkan_panfrost.so from vendored mali-panvk sources"

    val script = rootProject.file("scripts/build_panvk.sh")
    val sourceDir = rootProject.file("third_party/mali-panvk")
    val output = panvkGeneratedDir.get().file("arm64-v8a/libvulkan_panfrost.so").asFile
    val ndkDir = android.ndkDirectory

    commandLine("bash", script.absolutePath, ndkDir.absolutePath, output.absolutePath)

    inputs.file(script)
    inputs.dir(sourceDir.resolve("src"))
    inputs.dir(sourceDir.resolve("include"))
    inputs.dir(sourceDir.resolve("android"))
    inputs.dir(sourceDir.resolve("subprojects/packagefiles"))
    inputs.files(
        sourceDir.resolve("build.sh"),
        sourceDir.resolve("meson.build"),
        sourceDir.resolve("meson.options"),
        sourceDir.resolve("VERSION"),
        sourceDir.resolve("subprojects/libdrm.wrap"),
        sourceDir.resolve("subprojects/expat.wrap"),
        sourceDir.resolve("subprojects/zlib.wrap")
    )
    outputs.file(output)

    doFirst {
        if (!ndkDir.isDirectory) {
            throw GradleException(
                "Android NDK not found at ${ndkDir.path}. Install the configured NDK via sdkmanager."
            )
        }
        output.parentFile.mkdirs()
    }
}

tasks.matching {
    it.name == "preBuild" ||
        (it.name.startsWith("merge") && it.name.endsWith("JniLibFolders"))
}.configureEach {
    dependsOn(buildPanVK)
}

dependencies {
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.material)
}
