plugins { id("com.android.application") }
val webDir = providers.gradleProperty("wasmWebDir").orElse("../build-wasm/web")
android {
    namespace = "org.bricks.admin"
    compileSdk = 36
    ndkVersion = "29.0.13113456"
    useLibrary("android.test.runner")
    useLibrary("android.test.base")
    defaultConfig {
        applicationId = "org.bricks.admin"
        ndk { abiFilters += listOf("arm64-v8a", "x86_64") }
        minSdk = 26
        targetSdk = 36
        versionCode = 15
        versionName = "0.18.0"
        testInstrumentationRunner = "android.test.InstrumentationTestRunner"
        externalNativeBuild { cmake { cppFlags += "-std=c++20" } }
    }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.31.6" } }
    sourceSets.getByName("main").assets.srcDir(rootProject.file(webDir.get()))
}
tasks.register("checkWebAssets") {
    doLast { require(rootProject.file(webDir.get() + "/core.wasm").isFile) { "Build the Wasm web directory first and pass -PwasmWebDir=/absolute/path/web" } }
}
tasks.named("preBuild") { dependsOn("checkWebAssets") }
