plugins {
    alias(libs.plugins.android.application)
}

android {
    namespace = "com.watchkey.wear"
    compileSdk {
        version = release(37)
    }

    defaultConfig {
        applicationId = "com.watchkey.wear"
        minSdk = 26
        targetSdk = 37
        versionCode = 1
        versionName = "1.0"
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
    }
}

dependencies {
    implementation(project(":watchkey-core"))
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.material)
}
