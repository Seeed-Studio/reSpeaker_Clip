package io.sensecraft.voice.android

import io.sensecraft.voice.android.core.UdpTransferCompletion
import java.io.Closeable
import java.io.File
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.SocketException
import java.nio.charset.StandardCharsets
import java.nio.file.Files
import java.util.Collections
import kotlin.concurrent.thread
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeoutOrNull
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class UdpTransferCompletionTest {
    @Test
    fun countsTheFilesARunIsSentFromTheOneAResumeStartsAt() {
        assertEquals(30, UdpTransferCompletion.expectedFileCount(30, null))
        assertEquals(15, UdpTransferCompletion.expectedFileCount(30, "0016.opus"))
        assertNull(UdpTransferCompletion.expectedFileCount(0, null))
        // A resume beyond the end of the session: the device sends its last
        // file and waits. Only TRANSFER_DONE can end that run.
        assertNull(UdpTransferCompletion.expectedFileCount(3, "0009.opus"))
    }

    @Test
    fun isCompleteOnlyAfterEveryExpectedFileOnceEach() {
        var now = 1_000L
        val c = UdpTransferCompletion(2, null, graceMs = 3_000) { now }
        assertNull(c.timeLeftMs())
        assertFalse(c.addFile("0001.opus"))
        assertFalse(c.addFile("0001.opus")) // sent again, not a new file
        assertTrue(c.addFile("0002.opus"))
        now += 2_000
        assertFalse(c.isComplete)
        now += 2_000
        assertTrue(c.isComplete)
    }

    @Test
    fun waitsForAFileThatIsSentAgainDuringTheGrace() {
        var now = 1_000L
        val c = UdpTransferCompletion(1, null, graceMs = 3_000) { now }
        assertTrue(c.addFile("0001.opus"))
        // Its ACK was lost, so the device sends it once more.
        c.fileStarted()
        assertNull(c.timeLeftMs())
        now += 30_000
        assertFalse(c.isComplete)
        assertTrue(c.addFile("0001.opus"))
        assertEquals(3_000L, c.timeLeftMs())
        now += 4_000
        assertTrue(c.isComplete)
    }

    @Test
    fun withoutAFileCountOnlyTransferDoneEndsTheRun() {
        val c = UdpTransferCompletion(0, null)
        assertFalse(c.addFile("0001.opus"))
        assertFalse(c.isComplete)
    }
}

/** The real UDP client against a device that answers on loopback. */
class ClipUdpSyncClientCompletionTest {
    private val clients = mutableListOf<ClipUdpSyncClient>()

    @Test
    fun endsWithoutTransferDoneOnceEveryFileIsIn() = withDevice { device, dir ->
        device.plan(files = listOf("0001.opus", "0002.opus"), transferDone = false)
        val client = connect(device.port, graceMs = 300)
        val startedAt = System.currentTimeMillis()
        val bytes = client.downloadSession(SID, dir)
        val elapsed = System.currentTimeMillis() - startedAt

        assertEquals(FakeDevice.payload.size * 2, bytes)
        assertTrue("took ${elapsed}ms", elapsed in 300..5_000)
        assertEquals(listOf(true, true), device.acks.toList())
        assertEquals("AT+DOWNLOAD=$SID", device.lastCommand)
        for (name in listOf("0001.opus", "0002.opus")) {
            assertArrayEquals(FakeDevice.payload, File(dir, name).readBytes())
        }
    }

    @Test
    fun transferDoneStillEndsTheDownloadAtOnce() = withDevice { device, dir ->
        device.plan(files = listOf("0001.opus", "0002.opus"), transferDone = true)
        val client = connect(device.port, graceMs = 3_000)
        val startedAt = System.currentTimeMillis()
        val bytes = client.downloadSession(SID, dir)
        val elapsed = System.currentTimeMillis() - startedAt

        assertEquals(FakeDevice.payload.size * 2, bytes)
        assertTrue("took ${elapsed}ms", elapsed < 3_000)
    }

    @Test
    fun aResumeCountsOnlyTheFilesFromItsStartFileOn() = withDevice { device, dir ->
        device.plan(files = listOf("0002.opus", "0003.opus"), filesInSession = 3, transferDone = false)
        val client = connect(device.port, graceMs = 300)
        val bytes = client.downloadSession(SID, dir, startFile = "0002.opus")

        assertEquals(FakeDevice.payload.size * 2, bytes)
        assertEquals("AT+DOWNLOAD=$SID:0002.opus", device.lastCommand)
        assertTrue(File(dir, "0003.opus").exists())
    }

    @Test
    fun aFileMissingFromTheCardIsNotTakenAsComplete() = withDevice { device, dir ->
        device.plan(files = listOf("0001.opus"), filesInSession = 2, transferDone = false)
        val client = connect(device.port, graceMs = 300)

        // Several graces long: only TRANSFER_DONE can end this run.
        val bytes = withTimeoutOrNull(1_500) { client.downloadSession(SID, dir) }

        assertNull("one of two files is in", bytes)
        assertEquals(listOf(true), device.acks.toList())
    }

    @Test
    fun aFileSentAgainDuringTheGraceIsAcknowledgedFirst() = withDevice { device, dir ->
        device.plan(
            files = listOf("0001.opus", "0002.opus"),
            transferDone = false,
            repeatLastAfterMs = 300,
        )
        val client = connect(device.port, graceMs = 1_500)
        val bytes = client.downloadSession(SID, dir)

        assertEquals(FakeDevice.payload.size * 3, bytes)
        assertEquals(listOf(true, true, true), device.acks.toList())
    }

    private suspend fun connect(port: Int, graceMs: Long): ClipUdpSyncClient =
        ClipUdpSyncClient(receiveTimeoutMs = 200, transferDoneGraceMs = graceMs).also {
            clients.add(it)
            it.connect("127.0.0.1", port)
        }

    /** Runs [block] inside `runBlocking`, with a loopback device and an empty session directory. */
    private fun withDevice(block: suspend (FakeDevice, File) -> Unit) {
        val device = FakeDevice()
        val dir = Files.createTempDirectory("clip_udp_test").toFile()
        try {
            runBlocking { block(device, dir) }
        } finally {
            clients.forEach { it.dispose() }
            clients.clear()
            device.close()
            dir.deleteRecursively()
        }
    }
}

private const val SID = "20260716022113"

/** Answers AT commands and streams files like the firmware, on loopback. */
private class FakeDevice : Closeable {
    companion object {
        val payload: ByteArray = ByteArray(300) { (it and 0xff).toByte() }
    }

    private val socket = DatagramSocket(0, InetAddress.getLoopbackAddress())
    val acks = Collections.synchronizedList(mutableListOf<Boolean>())

    @Volatile
    var lastCommand: String? = null

    @Volatile
    private var files: List<String> = emptyList()

    @Volatile
    private var filesInSession = 0

    @Volatile
    private var transferDone = true

    @Volatile
    private var repeatLastAfterMs: Long? = null

    private val reader = thread(start = true, isDaemon = true, name = "fake-clip") {
        val buf = ByteArray(65_535)
        while (!socket.isClosed) {
            val packet = DatagramPacket(buf, buf.size)
            try {
                socket.receive(packet)
            } catch (_: SocketException) {
                break
            }
            handle(packet)
        }
    }

    val port: Int get() = socket.localPort

    fun plan(
        files: List<String>,
        transferDone: Boolean = true,
        filesInSession: Int = 0,
        repeatLastAfterMs: Long? = null,
    ) {
        this.files = files
        this.transferDone = transferDone
        this.filesInSession = filesInSession
        this.repeatLastAfterMs = repeatLastAfterMs
    }

    override fun close() {
        socket.close()
        reader.join(2_000)
    }

    private fun handle(packet: DatagramPacket) {
        val data = packet.data.copyOfRange(packet.offset, packet.offset + packet.length)
        if (data.isNotEmpty() && data[0] == ClipUdpSyncClient.FRAME_FILE_ACK.toByte()) {
            acks.add(data[1] == 0x00.toByte())
            return
        }
        val text = String(data, StandardCharsets.UTF_8)
        if (!text.startsWith("AT")) return // wake-up and heartbeats
        val command = text.trim()
        lastCommand = command
        val port = packet.port
        when {
            command == "AT+LIST=$SID" -> reply(
                """{"ok":true,"data":{"files":${if (filesInSession > 0) filesInSession else files.size},""" +
                    """"size":${payload.size * files.size}}}""",
                port,
            )
            command.startsWith("AT+DOWNLOAD=") -> {
                reply("""{"ok":true,"data":{"state":"transmitting","total":$filesInSession}}""", port)
                stream(port)
            }
            else -> reply("""{"ok":true,"data":{}}""", port)
        }
    }

    private fun stream(port: Int) {
        for (name in files) file(name, port)
        repeatLastAfterMs?.let {
            Thread.sleep(it)
            file(files.last(), port)
        }
        if (transferDone) {
            val id = SID.toByteArray(StandardCharsets.UTF_8)
            send(byteArrayOf(0x12, id.size.toByte()) + id + le32(files.size.toLong()), port)
        }
    }

    private fun file(name: String, port: Int) {
        val encoded = name.toByteArray(StandardCharsets.UTF_8)
        val size = payload.size
        send(byteArrayOf(0x10, encoded.size.toByte()) + encoded + le32(size.toLong()), port)
        val crc = crc32Ieee(payload)
        send(
            byteArrayOf(0x01, 0, 0, (size and 0xff).toByte(), (size shr 8).toByte()) + le32(crc) + payload,
            port,
        )
        send(byteArrayOf(0x11) + le32(crc), port)
    }

    private fun reply(json: String, port: Int) {
        val body = json.toByteArray(StandardCharsets.UTF_8)
        send(byteArrayOf(0x20, (body.size and 0xff).toByte(), (body.size shr 8).toByte()) + body, port)
    }

    private fun send(frame: ByteArray, port: Int) {
        socket.send(DatagramPacket(frame, frame.size, InetAddress.getLoopbackAddress(), port))
    }
}

private fun le32(value: Long): ByteArray = byteArrayOf(
    (value and 0xff).toByte(),
    ((value shr 8) and 0xff).toByte(),
    ((value shr 16) and 0xff).toByte(),
    ((value shr 24) and 0xff).toByte(),
)
