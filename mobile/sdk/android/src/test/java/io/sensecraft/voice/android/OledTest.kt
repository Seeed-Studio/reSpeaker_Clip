package io.sensecraft.voice.android

import org.junit.Assert.*
import org.junit.Test

class OledTest {
    @Test fun displayFrames() {
        val base = ByteArray(528) { it.toByte() }
        val changed = base.copyOf()
        changed[527] = 42
        val packet = Oled.packets(changed, base, 5, 7, 182).single()
        assertEquals(listOf(137,79,18,7,128,5,81,86,118,130,15,2,1,42), packet.map { it.toInt() and 255 })
        assertEquals(3, Oled.packets(base, null, 5, 0, 182).size)
        assertEquals(16, Oled.packets(ByteArray(528), null, 5, 0, 20).single().size)
        assertEquals("AT+TEXTFOR=3,Hello|Clip", Oled.text("Hello\nClip", 3))
        assertTrue(Oled.packets(base, null, 5, 0, 20).all { it.size <= 20 })
    }
}
