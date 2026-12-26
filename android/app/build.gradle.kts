plugins { id("com.android.application") }

android {
    namespace = "com.sottr.android"
    compileSdk = 35
    ndkVersion = "27.3.13750724"
    buildToolsVersion = "35.0.0"
    defaultConfig {
        applicationId = System.getenv("SOTTR_APP_ID")?.takeIf { it.isNotBlank() } ?: "com.sekiro.android"
        minSdk = 29
        targetSdk = 35
        // CI sets SOTTR_VERSION_CODE=1000+run_number so every build is a
        // strictly newer versionCode and installs as an in-place update
        // (same stable signing key) without wiping imported game data.
        versionCode = System.getenv("SOTTR_VERSION_CODE")?.toIntOrNull() ?: 19
        versionName = "1.2.0"
        ndk { abiFilters += "arm64-v8a" }
    }
    buildFeatures { buildConfig = true }
    packaging {
        jniLibs {
            useLegacyPackaging = false
            /* Preserve patchelf-patched .dynstr PT_LOAD alignment on prebuilt Turnip;
             * AGP's llvm-strip shifts .dynstr offset and breaks dlopen on Android 15/16. */
            keepDebugSymbols += "**/libvulkan_turnip.so"
        }
        resources {
            excludes += setOf(
                "META-INF/LICENSE*",
                "META-INF/NOTICE*",
                "META-INF/DEPENDENCIES"
            )
        }
    }
    androidResources {
        noCompress += "bin"
    }
    val ks = System.getenv("SOTTR_KEYSTORE")
    signingConfigs {
        if (ks != null) create("own") {
            storeType = System.getenv("SOTTR_KEYSTORE_TYPE") ?: "PKCS12"
            storeFile = file(ks)
            storePassword = System.getenv("SOTTR_KEYSTORE_PASSWORD")
            keyAlias = System.getenv("SOTTR_KEY_ALIAS")
            keyPassword = System.getenv("SOTTR_KEY_PASSWORD")
        }
    }
    buildTypes {
        getByName("debug") { isDebuggable = true }
        getByName("release") {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName(if (ks != null) "own" else "debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation("org.apache.commons:commons-compress:1.27.1")
    implementation("org.tukaani:xz:1.10")
    implementation("io.github.realburst:arcana:1.0.8")
}
