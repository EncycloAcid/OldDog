package dev.olddog.app.compat

/**
 * Pure (Android-free) compatibility rules. Given what an APK contains and what
 * the current device supports, decide whether the app can run as-is, needs the
 * OldDog guest engine, or can't run at all — and explain why in plain words.
 *
 * Kept free of Android types so it is unit-testable on the JVM.
 */

/** Facts about the device we are running on. */
data class DeviceProfile(
    val sdkInt: Int,
    val supportedAbis: List<String>,
    val supported32BitAbis: List<String>,
) {
    val has32BitSupport: Boolean get() = supported32BitAbis.isNotEmpty()
}

/** Facts pulled out of an APK file. */
data class ApkFacts(
    val label: String?,
    val packageName: String?,
    val versionName: String?,
    val minSdk: Int?,
    val targetSdk: Int?,
    /** ABI directory names found under lib/ in the APK, e.g. "armeabi-v7a". */
    val nativeAbis: Set<String>,
    /** True if the APK is a split/bundle fragment rather than a full app. */
    val isSplitOnly: Boolean = false,
)

enum class Verdict {
    /** Should install and run on this phone without help. */
    RUNS_NATIVELY,
    /** Won't run directly, but an OldDog guest engine could run it. */
    NEEDS_ENGINE,
    /** Neither path works (e.g. corrupt file, or app needs a newer Android). */
    UNSUPPORTED,
}

enum class Severity { INFO, WARNING, BLOCKER }

data class Finding(
    val severity: Severity,
    val title: String,
    val detail: String,
)

data class CompatReport(
    val facts: ApkFacts,
    val verdict: Verdict,
    val findings: List<Finding>,
)

object CompatRules {

    private val ABI_32 = setOf("armeabi", "armeabi-v7a", "x86", "mips")
    private val ABI_64 = setOf("arm64-v8a", "x86_64", "mips64", "riscv64")

    /**
     * Lowest targetSdk the platform package installer accepts, per Android release.
     * Android 14 (34) rejects targetSdk < 23; Android 15 (35) and later reject < 24.
     */
    fun minInstallableTargetSdk(deviceSdk: Int): Int? = when {
        deviceSdk >= 35 -> 24
        deviceSdk >= 34 -> 23
        else -> null
    }

    fun evaluate(apk: ApkFacts, device: DeviceProfile): CompatReport {
        val findings = mutableListOf<Finding>()
        var needsEngine = false
        var unsupported = false

        if (apk.isSplitOnly) {
            findings += Finding(
                Severity.BLOCKER,
                "This is only part of an app",
                "This file is a split APK. Old apps are usually a single APK; if this came " +
                    "from an .apks/.xapk bundle, pick the bundle's base APK.",
            )
            unsupported = true
        }

        // --- Native code / CPU architecture -------------------------------------
        val abis = apk.nativeAbis
        if (abis.isEmpty()) {
            findings += Finding(
                Severity.INFO,
                "No native code",
                "The app is pure Java/Kotlin bytecode, so your phone's CPU type doesn't matter.",
            )
        } else {
            val runnable = abis.filter { it in device.supportedAbis }
            if (runnable.isNotEmpty()) {
                findings += Finding(
                    Severity.INFO,
                    "CPU code matches your phone",
                    "Ships native code for ${abis.sorted().joinToString()}; your phone can run " +
                        runnable.sorted().joinToString() + ".",
                )
            } else {
                needsEngine = true
                val only32 = abis.all { it in ABI_32 }
                findings += if (only32 && !device.has32BitSupport) {
                    Finding(
                        Severity.BLOCKER,
                        "32-bit only — your phone is 64-bit only",
                        "This app only contains 32-bit code (${abis.sorted().joinToString()}). " +
                            "Your phone's CPU/OS dropped 32-bit support, which is the #1 reason old " +
                            "games stop working. OldDog's engine will need to translate it.",
                    )
                } else {
                    Finding(
                        Severity.BLOCKER,
                        "Built for a different CPU",
                        "Native code is for ${abis.sorted().joinToString()}, but your phone runs " +
                            "${device.supportedAbis.joinToString()}. It needs CPU translation.",
                    )
                }
            }
            if (abis.any { it in ABI_32 } && abis.none { it in ABI_64 } && device.has32BitSupport) {
                findings += Finding(
                    Severity.WARNING,
                    "32-bit only",
                    "Works today, but newer phones are 64-bit only. Keep a copy of this APK.",
                )
            }
        }

        // --- SDK levels ---------------------------------------------------------
        val minSdk = apk.minSdk
        if (minSdk != null && minSdk > device.sdkInt) {
            findings += Finding(
                Severity.BLOCKER,
                "Needs a newer Android",
                "Requires API $minSdk; this phone is API ${device.sdkInt}. That's the opposite " +
                    "problem from the one OldDog solves.",
            )
            unsupported = true
        }

        val target = apk.targetSdk
        val floor = minInstallableTargetSdk(device.sdkInt)
        if (target != null && floor != null && target < floor) {
            needsEngine = true
            findings += Finding(
                Severity.BLOCKER,
                "Android refuses to install it",
                "The app targets API $target. Since Android 14, the system installer blocks apps " +
                    "targeting below API $floor. An OldDog guest runs an older Android that still accepts it.",
            )
        } else if (target != null && target < 23) {
            findings += Finding(
                Severity.WARNING,
                "Pre-runtime-permission app",
                "Targets API $target (before Android 6). It expects every permission granted at " +
                    "install time and may crash when one is denied.",
            )
        }
        if (target != null && target < 19) {
            findings += Finding(
                Severity.WARNING,
                "Very old app",
                "Targets API $target (Android 4.3 or older). Expect legacy storage, menu-key and " +
                    "screen-size assumptions; a guest running Android 4.4–7 is the best fit.",
            )
        }

        val verdict = when {
            unsupported -> Verdict.UNSUPPORTED
            needsEngine -> Verdict.NEEDS_ENGINE
            else -> Verdict.RUNS_NATIVELY
        }
        return CompatReport(apk, verdict, findings)
    }

    /** Extracts ABI names from APK zip entry paths like "lib/armeabi-v7a/libgame.so". */
    fun abisFromEntries(entryNames: Sequence<String>): Set<String> =
        entryNames
            .filter { it.startsWith("lib/") && it.endsWith(".so") }
            .mapNotNull { it.split('/').getOrNull(1)?.takeIf(String::isNotBlank) }
            .toSet()
}
