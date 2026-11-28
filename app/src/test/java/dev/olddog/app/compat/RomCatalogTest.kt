package dev.olddog.app.compat

import dev.olddog.app.rom.Checksum
import dev.olddog.app.rom.RomCatalog
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RomCatalogTest {
    private val bundled = File("src/main/assets/rom_catalog.json").readText()

    @Test fun bundledCatalogIsWellFormed() {
        val roms = RomCatalog.parse(bundled)
        assertTrue(roms.size >= 10)
        for (r in roms) {
            assertTrue(r.url, r.url.startsWith("https://dl.google.com/"))
            assertNotNull(r.sha256)
            assertEquals(64, r.sha256!!.length)
            assertTrue(r.size!! > 100_000_000)
            assertEquals("arm64", r.arch)
        }
        assertEquals(roms.size, roms.map { it.id }.toSet().size)  // ids are unique
    }

    @Test fun customRomValidation() {
        assertNull(RomCatalog.validateCustom("Lineage GSI", "https://example.org/lineage.zip", ""))
        assertNotNull(RomCatalog.validateCustom("", "https://example.org/a.zip", ""))
        assertNotNull(RomCatalog.validateCustom("x", "http://example.org/a.zip", ""))  // plain http refused
        assertNotNull(RomCatalog.validateCustom("x", "ftp://example.org/a.zip", ""))
        assertNotNull(RomCatalog.validateCustom("x", "https://example.org/a.zip", "abc"))
        assertNull(RomCatalog.validateCustom("x", "https://example.org/a.zip", "a".repeat(64)))
    }

    @Test fun customRomsRoundTrip() {
        val rom = RomCatalog.custom("My ROM", "https://example.org/my.zip", "AB".repeat(32), "9")
        val back = RomCatalog.parse(RomCatalog.serialize(listOf(rom))).single()
        assertEquals(rom, back)
        assertEquals("ab".repeat(32), back.sha256)
        assertEquals("example.org", back.source)
    }

    @Test fun sha256MatchesKnownVector() {
        assertEquals(
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            Checksum.sha256("abc".byteInputStream()),
        )
    }
}
