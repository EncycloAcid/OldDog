package dev.olddog.app.compat

import android.content.Context
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import java.io.File
import java.util.zip.ZipFile
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** Reads an APK the user picked and turns it into [ApkFacts]. */
class ApkInspector(private val context: Context) {

    fun deviceProfile() = DeviceProfile(
        sdkInt = Build.VERSION.SDK_INT,
        supportedAbis = Build.SUPPORTED_ABIS.toList(),
        supported32BitAbis = Build.SUPPORTED_32_BIT_ABIS.toList(),
    )

    suspend fun inspect(uri: Uri): ApkFacts = withContext(Dispatchers.IO) {
        val file = File(context.cacheDir, "inspect.apk")
        context.contentResolver.openInputStream(uri).use { input ->
            requireNotNull(input) { "Couldn't open the selected file" }
            file.outputStream().use { input.copyTo(it) }
        }
        try {
            inspectFile(file)
        } finally {
            file.delete()
        }
    }

    private fun inspectFile(file: File): ApkFacts {
        val (abis, isSplit) = ZipFile(file).use { zip ->
            val names = zip.entries().asSequence().map { it.name }.toList()
            CompatRules.abisFromEntries(names.asSequence()) to
                ("classes.dex" !in names && names.none { it.startsWith("lib/") })
        }

        val pm = context.packageManager
        @Suppress("DEPRECATION")
        val info = pm.getPackageArchiveInfo(file.path, PackageManager.GET_META_DATA)
            ?: return ApkFacts(null, null, null, null, null, abis, isSplitOnly = isSplit)

        val app = info.applicationInfo
        val label = app?.let {
            it.sourceDir = file.path
            it.publicSourceDir = file.path
            runCatching { it.loadLabel(pm).toString() }.getOrNull()
        }
        return ApkFacts(
            label = label,
            packageName = info.packageName,
            versionName = info.versionName,
            minSdk = app?.minSdkVersion,
            targetSdk = app?.targetSdkVersion,
            nativeAbis = abis,
            isSplitOnly = isSplit,
        )
    }
}
