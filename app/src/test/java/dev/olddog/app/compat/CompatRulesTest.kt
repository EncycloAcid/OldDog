package dev.olddog.app.compat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class CompatRulesTest {

    private val pixel64Only = DeviceProfile(35, listOf("arm64-v8a"), emptyList())
    private val older32Capable = DeviceProfile(33, listOf("arm64-v8a", "armeabi-v7a", "armeabi"), listOf("armeabi-v7a", "armeabi"))

    private fun apk(abis: Set<String> = emptySet(), min: Int? = 9, target: Int? = 30) =
        ApkFacts("Game", "com.example.game", "1.0", min, target, abis)

    @Test fun pureJavaModernAppRunsNatively() {
        assertEquals(Verdict.RUNS_NATIVELY, CompatRules.evaluate(apk(), pixel64Only).verdict)
    }

    @Test fun arm32OnlyGameNeedsEngineOn64BitOnlyPhone() {
        val r = CompatRules.evaluate(apk(setOf("armeabi-v7a")), pixel64Only)
        assertEquals(Verdict.NEEDS_ENGINE, r.verdict)
        assertTrue(r.findings.any { it.title.startsWith("32-bit only — ") })
    }

    @Test fun arm32OnlyGameRunsOnPhoneWith32BitSupportButWarns() {
        val r = CompatRules.evaluate(apk(setOf("armeabi-v7a")), older32Capable)
        assertEquals(Verdict.RUNS_NATIVELY, r.verdict)
        assertTrue(r.findings.any { it.severity == Severity.WARNING && it.title == "32-bit only" })
    }

    @Test fun lowTargetSdkIsBlockedByInstallerOnAndroid15() {
        val r = CompatRules.evaluate(apk(target = 22), pixel64Only)
        assertEquals(Verdict.NEEDS_ENGINE, r.verdict)
    }

    @Test fun installerFloorPerRelease() {
        assertEquals(null, CompatRules.minInstallableTargetSdk(33))
        assertEquals(23, CompatRules.minInstallableTargetSdk(34))
        assertEquals(24, CompatRules.minInstallableTargetSdk(36))
    }

    @Test fun appNeedingNewerAndroidIsUnsupported() {
        val r = CompatRules.evaluate(apk(min = 40), pixel64Only)
        assertEquals(Verdict.UNSUPPORTED, r.verdict)
    }

    @Test fun abisAreParsedFromZipEntries() {
        val abis = CompatRules.abisFromEntries(
            sequenceOf("classes.dex", "lib/armeabi-v7a/libgame.so", "lib/x86/libgame.so", "lib/readme.txt", "assets/lib/foo.so"),
        )
        assertEquals(setOf("armeabi-v7a", "x86"), abis)
    }
}
