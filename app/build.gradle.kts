import java.util.Properties   // for keystore.properties below (in a Gradle script the bare word "java" means Gradle's Java plugin)

plugins {
    alias(libs.plugins.android.application)
}

// macOS port, the version step: the version and the build number come from version.properties
// at the top of the repo - the one place they are written, read by both apps and the engine.
// (providers.fileContents: Gradle notices when the file changes, so a bump is never missed.)
val hidefVersion = Properties().apply {
    load(providers.fileContents(rootProject.layout.projectDirectory.file("version.properties")).asText.get().reader())
}

// 14b: the UPLOAD KEY (the key every build sent to Google Play is signed with).
// The key file and its passwords are NOT in this repository. They are described by a small
// file "keystore.properties" in the project's root folder, which git ignores:
//     storeFile=C:/Users/you/keys/hidefradio-upload.jks      (forward slashes, also on Windows)
//     storePassword=...
//     keyAlias=upload
//     keyPassword=...
// Without that file everything still builds; the release build is then just not signed
// (debug builds never need it). Anyone building from source makes their own key.
val keystoreProperties = Properties()
val keystorePropertiesFile = rootProject.file("keystore.properties")
if (keystorePropertiesFile.exists()) {
    keystorePropertiesFile.inputStream().use { keystoreProperties.load(it) }
}
val haveUploadKey = listOf("storeFile", "storePassword", "keyAlias", "keyPassword")
    .all { !keystoreProperties.getProperty(it).isNullOrBlank() }

android {
    namespace = "io.github.derek20la.hidefradio"
    ndkVersion = "30.0.16248370"
    compileSdk {
        version = release(37)
    }

    defaultConfig {
        applicationId = "io.github.derek20la.hidefradio"
        minSdk = 26
        targetSdk = 37
        // versionCode = the BUILD NUMBER: goes up by one with every step that changes the app,
        // and must go up with every upload to Google Play. versionName is what people see.
        // Settings > About shows both: "Version 1.0-beta1 (build 1)".
        // macOS port: both come from version.properties (above); tools/bump.sh raises BUILD.
        versionCode = hidefVersion.getProperty("BUILD").trim().toInt()
        versionName = hidefVersion.getProperty("VERSION").trim()

        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"

        // Build native (C/C++) code only for 64-bit ARM phones for now.
        // To add 32-bit ARM later: listOf("arm64-v8a", "armeabi-v7a")
        ndk {
            abiFilters += listOf("arm64-v8a")
        }
    }

    signingConfigs {
        create("release") {
            if (haveUploadKey) {
                storeFile = file(keystoreProperties.getProperty("storeFile"))
                storePassword = keystoreProperties.getProperty("storePassword")
                keyAlias = keystoreProperties.getProperty("keyAlias")
                keyPassword = keystoreProperties.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        // The build Android Studio puts on the phone while developing. It is a SEPARATE app
        // ("HiDef Radio dev", id ...hidefradio.debug), so it can sit next to the version from
        // Google Play, which is signed with another key and could not be installed over it.
        getByName("debug") {
            applicationIdSuffix = ".debug"
            versionNameSuffix = "-dev"
            // 1.5.2: the R8 test - `gradlew assembleDebug -PhidefR8` gives the one dev app the release
            // build's R8 and keep rules, so every feature can be tried minified on the phone first.
            if (project.hasProperty("hidefR8")) {
                optimization {
                    enable = true
                    keepRules {
                        files.add(file("proguard-rules.pro"))
                    }
                }
            }
        }
        release {
            // 1.5.2 (Google Play's DEX rule, enforced from Feb 15, 2027: > 10 MB of DEX needs >= 25 %
            // optimised / shrunk / obfuscated; ours is ~11.5 MB): R8 on for the release build only.
            // The native code never calls back into Kotlin (no FindClass / GetMethodID in jni.cpp);
            // it only exposes RadioEngine's `external fun`s, which proguard-rules.pro keeps by name.
            // The mapping file goes into the bundle for the Play Console's crash reports.
            optimization {
                enable = true
                keepRules {
                    files.add(file("proguard-rules.pro"))
                }
            }
            if (haveUploadKey) signingConfig = signingConfigs.getByName("release")
            // Function names of the C/C++ code go into the bundle, so a crash report in the
            // Play Console shows where in nrsc5 / native-lib it happened.
            ndk {
                debugSymbolLevel = "SYMBOL_TABLE"
            }
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
    buildFeatures {
        viewBinding = true
    }
}

dependencies {
    implementation(libs.androidx.appcompat)
    implementation(libs.androidx.constraintlayout)
    implementation(libs.androidx.core.ktx)
    implementation(libs.material)
    implementation(libs.androidx.preference.ktx)   // 9e step 2: the settings screen
    testImplementation(libs.junit)
    androidTestImplementation(libs.androidx.espresso.core)
    androidTestImplementation(libs.androidx.junit)
}
