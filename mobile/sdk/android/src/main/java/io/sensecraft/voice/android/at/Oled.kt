package io.sensecraft.voice.android

import java.io.ByteArrayOutputStream
import java.util.zip.CRC32

internal object Oled {
    fun text(value: String, seconds: Int, priority: Boolean = false): String {
        val lines = value.replace('\n', '|').split('|')
        require(seconds in 1..60 && lines.size <= 2 && lines.all { line ->
            line.isNotBlank() && line.length <= 64 && line.all { it.code in 32..126 }
        })
        val duration = if (priority) "$seconds:1" else "$seconds"
        return "AT+TEXTFOR=$duration," + lines.joinToString("|")
    }

    private fun rle(p: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        var pos = 0
        var start = 0
        fun flush() {
            if (pos > start) {
                out.write(pos - start - 1)
                out.write(p, start, pos - start)
                start = pos
            }
        }
        while (pos < p.size) {
            var end = pos + 1
            while (end < p.size && end - pos < 128 && p[end] == p[pos]) end++
            if (end - pos >= 3) {
                flush()
                out.write(128 + end - pos - 1)
                out.write(p[pos].toInt())
                pos = end
                start = pos
            } else {
                pos++
                if (pos - start == 128) flush()
            }
        }
        flush()
        return out.toByteArray()
    }

    private fun delta(p: ByteArray, base: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        val crc = CRC32().apply { update(base) }.value
        repeat(4) { out.write((crc ushr (8 * it)).toInt()) }
        var i = 0
        while (i < p.size) {
            if (p[i] == base[i]) { i++; continue }
            val start = i
            var end = ++i
            while (i < p.size && i - start < 255 && i - end <= 3) {
                if (p[i] != base[i]) end = i + 1
                i++
            }
            out.write(start)
            out.write(start shr 8)
            out.write(end - start)
            out.write(p, start, end - start)
        }
        return out.toByteArray()
    }

    fun packets(p: ByteArray, base: ByteArray?, seconds: Int, id: Int, limit: Int, priority: Boolean = false): List<ByteArray> {
        require(p.size == 528 && seconds in 1..60 && limit >= 20)
        var mode = 16
        var data = p
        val packed = rle(p)
        if (packed.size < data.size) { mode = 17; data = packed }
        if (base != null) {
            val diff = delta(p, base)
            if (diff.size < data.size) { mode = 18; data = diff }
        }
        val step = minOf(182, limit) - 6
        return (data.indices step step).mapIndexed { seq, start ->
            val end = minOf(data.size, start + step)
            val flags = if (end == data.size) seq or 128 else seq
            byteArrayOf(0x89.toByte(), 79, mode.toByte(), id.toByte(), flags.toByte(), (seconds + if (priority) 128 else 0).toByte()) +
                data.copyOfRange(start, end)
        }
    }
}
