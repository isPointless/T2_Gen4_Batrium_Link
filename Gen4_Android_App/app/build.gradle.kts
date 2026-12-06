import java.util.Properties

/*
 * Gen4 Boat Monitor: the boat display on an Android tablet.
 *
 * The UI is a web page (../web) in a full-screen WebView; Bluetooth LE is native
 * (BleBridge.kt), because Android's WebView has no Web Bluetooth. The protocol client
 * is the project's tested JavaScript client, shared/clients/js/gen4link.js, and the
 * fault texts come from shared/components/gen4core/gen4_faults_table.c: both are
 * turned into assets at build time by tools/build_web.py (task generateWebAssets), the
 * same script that builds the website version, so there is one source.
 */
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}


/* one version for app and firmware: ../VERSION, e.g. 1.2.3 -> versionCode 10203 */
val appVersion = rootProject.projectDir.resolve("../VERSION").readText().trim()
val appVersionCode = appVersion.split(".").map { it.toInt() }.let { (a, b, c) -> a * 10000 + b * 100 + c }

/* release signing key: ../private/android/keystore.properties (not in git; storeFile
 * relative to it). Every version must be signed with the same key, or Android refuses
 * the update. Without it, release builds are signed with the debug key. */
val keystoreDir = rootProject.projectDir.resolve("../private/android")
val keystoreProps = Properties().apply {
    val f = keystoreDir.resolve("keystore.properties")
    if (f.exists()) f.inputStream().use { load(it) }
}

android {
    namespace = "app.gen4boat.monitor"
    compileSdk = 35

    defaultConfig {
        applicationId = "app.gen4boat.monitor"
        minSdk = 26
        targetSdk = 35
        versionCode = appVersionCode
        versionName = appVersion
        /* 64-bit ARM only (the Tab Active3 and any recent tablet): MapLibre's native code for
         * every other processor would make the app (and each update download) 2.5 x larger */
        ndk { abiFilters += listOf("arm64-v8a") }
    }

    signingConfigs {
        if (keystoreProps.getProperty("storeFile") != null) create("release") {
            storeFile = keystoreDir.resolve(keystoreProps.getProperty("storeFile"))
            storePassword = keystoreProps.getProperty("storePassword")
            keyAlias = keystoreProps.getProperty("keyAlias")
            keyPassword = keystoreProps.getProperty("keyPassword")
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }

    sourceSets["main"].assets.srcDirs(layout.buildDirectory.dir("generated/webassets"))
}

val repoDir = rootProject.projectDir.resolve("..")

/* web/ + gen4link.js (exports stripped: a classic script) + faults.js -> assets/www */
val generateWebAssets by tasks.registering(Exec::class) {
    val out = layout.buildDirectory.dir("generated/webassets/www")
    inputs.dir(rootProject.projectDir.resolve("web"))
    inputs.file(repoDir.resolve("shared/clients/js/gen4link.js"))
    inputs.file(repoDir.resolve("shared/components/gen4core/gen4_faults_table.c"))
    inputs.file(repoDir.resolve("tools/build_web.py"))
    outputs.dir(out)
    commandLine("python3", "-I", repoDir.resolve("tools/build_web.py").path, "--android", out.get().asFile.path)
}
tasks.named("preBuild") { dependsOn(generateWebAssets) }

dependencies {
    /* the map screen: MapLibre Native (offline vector map from a PMTiles file) */
    implementation("org.maplibre.gl:android-sdk:13.8.0")
}
