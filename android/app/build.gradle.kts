plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "com.webkitbrowser.android"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.webkitbrowser.android"
        // wpeview 0.3.3 requires API 31 or newer (its AAR manifest declares minSdkVersion 31).
        minSdk = 31
        targetSdk = 35
        versionCode = 1
        versionName = "1.0.0"

        // WPEView 0.3.3 ships native libraries for arm64-v8a and x86_64 only.
        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
    }

    buildTypes {
        release {
            // Release-only builds (CI and releases): not debuggable, so ART can optimize fully.
            // Signed with the debug keystore so the APK installs without a private release key.
            isDebuggable = false
            isJniDebuggable = false
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("debug")
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    packaging {
        // The WPE AAR stores its native libraries compressed in assets as well as jniLibs;
        // legacy packaging keeps the extracted layout WPEApplication expects.
        jniLibs {
            useLegacyPackaging = true
        }
    }
}

dependencies {
    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.appcompat:appcompat:1.7.0")
    implementation("com.google.android.material:material:1.12.0")
    implementation("androidx.recyclerview:recyclerview:1.3.2")
    implementation("androidx.constraintlayout:constraintlayout:2.1.4")

    // WPE WebKit for Android (Igalia wpe-android). Not Chromium / Android System WebView.
    implementation("org.wpewebkit.wpeview:wpeview:0.3.3")
}
