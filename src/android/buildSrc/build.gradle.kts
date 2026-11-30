// buildSrc: ProtoGen (suyu IPC code generator) + the generateIpcApi task
// type, compiled into the buildscript classpath of the Android app module.
plugins {
    `kotlin-dsl`
}

repositories {
    maven("https://maven.aliyun.com/repository/central")
    mavenCentral()
}

dependencies {
    // Full (non-lite) protobuf-java: parses the protoc-produced descriptor
    // set. Buildscript-side only; it must be >= the protobuf version AGP
    // (com.android.application) is compiled against, otherwise its
    // GradleBuildProfile class fails to link against this jar. The app's
    // own protoc/protobuf-javalite versions in app/build.gradle.kts are
    // independent of this.
    implementation("com.google.protobuf:protobuf-java:3.25.3")
}
