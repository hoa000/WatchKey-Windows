import java.util.Properties

plugins {
    alias(libs.plugins.android.application)
}

val localProps = Properties().apply {
    val f = rootProject.file("local.properties")
    if (f.exists()) f.inputStream().use { load(it) }
}

android {
    namespace = "com.watchkey.app"
    compileSdk {
        version = release(37)
    }

    defaultConfig {
        applicationId = "com.watchkey.app"
        // heytap-widget-v7.0.18.aar 的 AndroidManifest.xml 要求 minSdk 24。
        minSdk = 24
        targetSdk = 37
        versionCode = 1
        versionName = "1.0"

        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
    }

    signingConfigs {
        create("release") {
            val sf = localProps.getProperty("watchkey.release.storeFile")
            if (!sf.isNullOrBlank()) {
                storeFile = rootProject.file(sf)
                storePassword = localProps.getProperty("watchkey.release.storePassword")
                keyAlias = localProps.getProperty("watchkey.release.keyAlias")
                keyPassword = localProps.getProperty("watchkey.release.keyPassword")
            }
        }
    }

    buildTypes {
        release {
            val sf = localProps.getProperty("watchkey.release.storeFile")
            if (!sf.isNullOrBlank()) {
                signingConfig = signingConfigs.getByName("release")
            }
            optimization {
                enable = true
                packageScope = setOf("androidx.**", "kotlin.**")
            }
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
    }
}

dependencies {
    implementation(project(":watchkey-core"))
    // OPPO 公共控件库。请将 AAR 放在 app-watch-oppo/libs/ 目录。
    implementation(files("libs/heytap-widget-v7.0.18.aar"))
    implementation("androidx.constraintlayout:constraintlayout:2.2.1")
    implementation(libs.androidx.activity.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.androidx.constraintlayout)
    implementation(libs.androidx.core.ktx)
    implementation(libs.material)

    testImplementation(libs.junit)
    androidTestImplementation(libs.androidx.espresso.core)
    androidTestImplementation(libs.androidx.junit)
}
