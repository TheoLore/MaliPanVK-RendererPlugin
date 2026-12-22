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

android {
    namespace = "io.github.theolore.malipanvk"
    compileSdk = 34
    ndkVersion = "27.0.12077973"

    defaultConfig {
        applicationId = "io.github.theolore.malipanvk"
        minSdk = 31
        targetSdk = 34
        versionCode = 3
        versionName = "1.0.2"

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

dependencies {
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.androidx.coordinatorlayout)
    implementation(libs.material)
}
