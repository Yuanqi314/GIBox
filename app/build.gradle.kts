import org.gradle.process.ExecOperations
import javax.inject.Inject

// AGP 9 compiles Kotlin itself (built-in Kotlin); only the Compose compiler plugin is applied.
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

abstract class PackageGimiLibraries @Inject constructor(private val processes: ExecOperations) : DefaultTask() {
    @get:InputFile abstract val script: RegularFileProperty
    @get:InputFile abstract val textBackend: RegularFileProperty
    @get:InputFile abstract val publicShaderAliases: RegularFileProperty
    @get:InputFile abstract val publicTextureAliases: RegularFileProperty
    @get:InputDirectory abstract val upstream: DirectoryProperty
    @get:Input abstract val glslang: Property<String>
    @get:Input abstract val spirvVal: Property<String>
    @get:OutputDirectory abstract val outputDirectory: DirectoryProperty

    @TaskAction fun pack() {
        processes.exec {
            commandLine("python3", script.get().asFile.absolutePath, "--output", outputDirectory.get().asFile.absolutePath)
            environment("GIBOX_GLSLANG", glslang.get())
            environment("GIBOX_SPIRV_VAL", spirvVal.get())
        }
    }
}

val packageGimiLibraries = tasks.register<PackageGimiLibraries>("packageGimiLibraries") {
    script.set(rootProject.layout.projectDirectory.file("tools/package_gimi_libraries.py"))
    textBackend.set(rootProject.layout.projectDirectory.file("tools/shaders/gimi_text.hlsl"))
    publicShaderAliases.set(rootProject.layout.projectDirectory.file("tools/public_shader_aliases.json"))
    publicTextureAliases.set(rootProject.layout.projectDirectory.file("tools/public_texture_aliases.json"))
    upstream.set(rootProject.layout.projectDirectory.dir("third_party/gimi-libraries"))
    glslang.set(providers.environmentVariable("GIBOX_GLSLANG").orElse(""))
    spirvVal.set(providers.environmentVariable("GIBOX_SPIRV_VAL").orElse(""))
    outputDirectory.set(layout.buildDirectory.dir("generated/gimiAssets"))
}

android {
    namespace = "com.gibox.tool"
    // COUI-Kit and Compose use the current Android SDK.
    compileSdk {
        version = release(37) { minorApiLevel = 1 }
    }
    ndkVersion = "27.2.12479018"

    defaultConfig {
        applicationId = "com.gibox.tool"
        minSdk = 31
        targetSdk = 34
        versionCode = 156
        versionName = "1.5.0"
        ndk { abiFilters += "arm64-v8a" }
        externalNativeBuild {
            cmake {
                targets += listOf("gibox", "gibox_shader")
                arguments += "-DANDROID_STL=c++_static"
                cppFlags += "-std=c++17"
            }
        }
    }
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.31.6"
        }
    }
    buildFeatures { compose = true }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    packaging {
        // The game process loads libgibox.so straight out of the module APK (Entry), so keep it a plain zip entry.
        jniLibs { useLegacyPackaging = true }
        resources { excludes += "/META-INF/{AL2.0,LGPL2.1}" }
    }
    // Release signing comes from the environment (CI: GitHub Secrets); without it the release APK is unsigned.
    val keystoreFile = System.getenv("KEYSTORE_FILE")?.let { file(it) }?.takeIf { it.exists() }
    signingConfigs {
        if (keystoreFile != null) {
            create("release") {
                storeFile = keystoreFile
                storePassword = System.getenv("KEYSTORE_PASSWORD")
                keyAlias = System.getenv("KEY_ALIAS")
                keyPassword = System.getenv("KEY_PASSWORD")
            }
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
            if (keystoreFile != null) signingConfig = signingConfigs.getByName("release")
        }
        // An installable release-mode build for testing the libraries' ART profiles without release keys.
        create("profiled") {
            initWith(getByName("release"))
            signingConfig = signingConfigs.getByName("debug")
            matchingFallbacks += "release"
        }
    }
}

androidComponents.onVariants { variant ->
    variant.sources.assets?.addGeneratedSourceDirectory(packageGimiLibraries, PackageGimiLibraries::outputDirectory)
}

dependencies {
    compileOnly("de.robv.android.xposed:api:82")
    // Modern Xposed API (ModernEntry, META-INF/xposed) and its service (the LSPosed scope in the app). Apache-2.0.
    compileOnly("io.github.libxposed:api:102.0.0")
    implementation("io.github.libxposed:service:102.0.0")
    val couiVersion = "0.0.1-alpha11"
    implementation("io.github.itoseo:coui:$couiVersion")
    implementation("io.github.itoseo:coui-icons:$couiVersion")
    implementation("androidx.activity:activity-compose:1.13.0")
}
