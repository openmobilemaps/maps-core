import org.gradle.internal.extensions.core.extra
import org.jetbrains.kotlin.gradle.dsl.JvmTarget
import java.util.Properties

plugins {
	alias(libs.plugins.kotlin.multiplatform)
	alias(libs.plugins.android.multiplatform.library)
	alias(libs.plugins.kotlin.parcelize)
	alias(libs.plugins.vanniktech.publish)
}

fun moduleProperty(name: String): Provider<String> =
	providers.gradleProperty(name).orElse(
		providers.provider {
			val file = layout.projectDirectory.file("gradle.properties").asFile
			if (!file.isFile) null
			else Properties().run {
				file.inputStream().use(::load)
				getProperty(name)
			}
		}
	)

group = moduleProperty("GROUP").get()
version = moduleProperty("VERSION_NAME").getOrElse("unspecified")

val disableIosTargetsDuringIdeSync =
	providers.gradleProperty("kmp.disableIosTargetsDuringIdeSync")
		.map(String::toBoolean)
		.getOrElse(false)
val isIdeSync = System.getProperty("idea.sync.active")?.toBoolean() == true
val enableIosTargets = providers.gradleProperty("kmp.enableIosTargets")
	.map(String::toBoolean)
	.getOrElse(!(disableIosTargetsDuringIdeSync && isIdeSync))

val useRemoteSwiftPackages = providers.gradleProperty("useRemoteSwiftPackages")
	.map(String::toBoolean)
	.getOrElse(false)

val iosBinaryPackage = providers.gradleProperty("omm.ios.binaryPackage")
	.map { rootProject.layout.projectDirectory.dir(it) }
	.orNull
val iosBinaryVersion = providers.gradleProperty("omm.ios.binaryVersion").orNull

publishing {
	repositories {
		maven {
			val ubiqueMavenUrl: String by extra
			val ubiqueMavenUser: String by extra
			val ubiqueMavenPass: String by extra

			name = "UbiqueMaven"
			url = uri(ubiqueMavenUrl)
			credentials {
				username = ubiqueMavenUser
				password = ubiqueMavenPass
			}
			authentication {
				create<BasicAuthentication>("basic")
				create<DigestAuthentication>("digest")
			}
		}
	}
}

mavenPublishing {
	publishToMavenCentral(true)
	signAllPublications()
}

kotlin {
	compilerOptions {
		freeCompilerArgs.add("-Xexpect-actual-classes")
		optIn.add("kotlin.experimental.ExperimentalObjCName")
		optIn.add("kotlinx.cinterop.ExperimentalForeignApi")
	}

	android {
		namespace = "io.openmobilemaps.mapscore.kmp"
		compileSdk = libs.versions.android.compileSdk.get().toInt()
		minSdk = libs.versions.android.minSdk.get().toInt()

		withJava()

		compilerOptions {
			jvmTarget.set(JvmTarget.JVM_21)
		}
	}

	@OptIn(org.jetbrains.kotlin.gradle.ExperimentalWasmDsl::class)
	wasmJs {
		browser()
		nodejs()
	}

	js {
		browser()
		nodejs()
	}

	if (enableIosTargets) {
		iosArm64()
		iosSimulatorArm64()
	}

	applyDefaultHierarchyTemplate()

	sourceSets {
		all {
			languageSettings.optIn("kotlin.experimental.ExperimentalObjCName")
			languageSettings.optIn("kotlinx.cinterop.ExperimentalForeignApi")
		}

		commonMain {
			kotlin.srcDir("bridging/kmp/commonMain/kotlin")
			kotlin.srcDir("kmp/commonMain/kotlin")

			dependencies {
				implementation(libs.kotlinx.coroutines)
				implementation(libs.kotlinx.serialization)
				implementation(libs.ktor.client.core)
			}
		}

		val mobileMain by creating {
			dependsOn(commonMain.get())
			kotlin.srcDir("kmp/mobileMain/kotlin")
		}

		wasmJsMain {
			kotlin.srcDir("bridging/kmp/wasmJsMain/kotlin")
			kotlin.srcDir("kmp/wasmJsMain/kotlin")
		}
		wasmJsTest {
			kotlin.srcDir("kmp/wasmJsTest/kotlin")
			dependencies { implementation(kotlin("test")) }
		}

		jsMain {
			kotlin.srcDir("bridging/kmp/jsMain/kotlin")
			kotlin.srcDir("kmp/jsMain/kotlin")
		}
		jsTest {
			kotlin.srcDir("kmp/jsTest/kotlin")
			dependencies { implementation(kotlin("test")) }
		}

		androidMain {
			dependsOn(mobileMain)
			kotlin.srcDir("bridging/kmp/androidMain/kotlin")
			kotlin.srcDir("kmp/androidMain/kotlin")

			dependencies {
				api(projects.mapscore)
			}
		}

		if (enableIosTargets) {
			iosMain {
				dependsOn(mobileMain)
				kotlin.srcDir("bridging/kmp/iosMain/kotlin")
				kotlin.srcDir("kmp/iosMain/kotlin")
			}
		}
	}

	if (enableIosTargets) {
		swiftPMDependencies {
			discoverClangModulesImplicitly.set(false)

			if (iosBinaryPackage != null) {
				localSwiftPackage(
					directory = iosBinaryPackage,
					products = listOf("MapCore", "MapCoreSharedModule", "DjinniSupport"),
					importedClangModules = listOf("MapCore", "MapCoreSharedModule", "DjinniSupport"),
				)
			} else if (iosBinaryVersion != null) {
				swiftPackage(
					url = url("ssh://git@github.com/UbiqueInnovation/openmobilemaps-ios-binary.git"),
					version = exact(iosBinaryVersion),
					products = listOf(product("MapCore"), product("MapCoreSharedModule"), product("DjinniSupport")),
					importedClangModules = listOf("MapCore", "MapCoreSharedModule", "DjinniSupport"),
				)
			} else if (useRemoteSwiftPackages) {
				swiftPackage(
					url = url("https://github.com/UbiqueInnovation/openmobilemaps.git"),
					version = exact(project.version.toString()),
					products = listOf(product("MapCore"), product("MapCoreSharedModule")),
					importedClangModules = listOf("MapCore", "MapCoreSharedModule"),
				)
				swiftPackage(
					url = url("https://github.com/UbiqueInnovation/djinni.git"),
					version = range("1.4.0", "1.5.0"),
					products = listOf(product("DjinniSupport")),
					importedClangModules = listOf("DjinniSupport"),
				)
			} else {
				localSwiftPackage(
					directory = project.layout.projectDirectory,
					products = listOf("MapCore", "MapCoreSharedModule"),
					importedClangModules = listOf("MapCore", "MapCoreSharedModule"),
				)
				localSwiftPackage(
					directory = project.layout.projectDirectory.dir("../external/djinni"),
					products = listOf("DjinniSupport"),
					importedClangModules = listOf("DjinniSupport"),
				)
			}
		}
	}
}
