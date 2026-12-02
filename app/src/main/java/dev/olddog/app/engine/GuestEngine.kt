package dev.olddog.app.engine

/**
 * A guest engine runs an older Android userspace so legacy apps can execute.
 * See docs/ARCHITECTURE.md for the plan. Nothing here is implemented yet —
 * this file pins down the contract the UI codes against.
 */
interface GuestEngine {
    val id: String
    val displayName: String
    val status: EngineStatus

    /** Guest Android API level this engine boots (e.g. 25 for Android 7.1). */
    val guestSdk: Int
}

enum class EngineStatus { PLANNED, IN_DEVELOPMENT, EXPERIMENTAL, READY }

/** Engines on the roadmap, in the order we intend to build them. */
object EngineRoadmap {
    val engines: List<GuestEngine> = listOf(
        PlannedEngine(
            id = "arm32-translator",
            displayName = "ARM32 → ARM64 translation for 64-bit-only phones",
            guestSdk = 25,
            status = EngineStatus.IN_DEVELOPMENT,
        ),
        PlannedEngine(
            id = "container",
            displayName = "Rootless Android container (Binder, properties, HALs, display/input)",
            guestSdk = 29,
            status = EngineStatus.EXPERIMENTAL,
        ),
        PlannedEngine(
            id = "full-vm",
            displayName = "Full-system VM (QEMU) fallback",
            guestSdk = 19,
        ),
    )

    private data class PlannedEngine(
        override val id: String,
        override val displayName: String,
        override val guestSdk: Int,
        override val status: EngineStatus = EngineStatus.PLANNED,
    ) : GuestEngine
}
