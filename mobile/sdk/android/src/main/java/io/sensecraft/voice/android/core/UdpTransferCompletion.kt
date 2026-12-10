package io.sensecraft.voice.android.core

/**
 * Ends a Wi-Fi (UDP) download when the device's last frame is lost.
 *
 * The firmware sends `TRANSFER_DONE` once and never repeats it. Over UDP every
 * file is CRC-checked and acknowledged, so once each file this run is owed has
 * arrived, the download is complete whether or not that frame shows up. A
 * session that is still being recorded grows while it is read, so over BLE
 * that frame stays the only end.
 */
class UdpTransferCompletion(
    totalFiles: Int,
    startFile: String?,
    private val graceMs: Long = DEFAULT_GRACE_MS,
    private val now: () -> Long = System::currentTimeMillis,
) {
    /**
     * The files this run is sent, counted from the one a resume starts at.
     *
     * `null` when the device did not say, or when that start lies beyond the
     * end of the session: then only `TRANSFER_DONE` can end the run.
     */
    val expectedFiles: Int? = expectedFileCount(totalFiles, startFile)

    private val files = HashSet<String>()
    private var allInAt: Long? = null

    /**
     * The device started a file. A file that is sent again means the ACK of its
     * first copy was lost: the download is not complete while it runs.
     */
    fun fileStarted() {
        allInAt = null
    }

    /** A file that passed its CRC32. `true` once every expected file is in. */
    fun addFile(name: String): Boolean {
        files.add(name)
        val expected = expectedFiles ?: return false
        if (files.size < expected) return false
        if (allInAt == null) allInAt = now()
        return true
    }

    /**
     * How much longer `TRANSFER_DONE` may take. `null` while a file is still
     * owed or being sent.
     */
    fun timeLeftMs(): Long? = allInAt?.let { graceMs - (now() - it) }

    /** Every expected file is in and `TRANSFER_DONE` did not come in time. */
    val isComplete: Boolean
        get() = (timeLeftMs() ?: 1L) <= 0L

    companion object {
        const val DEFAULT_GRACE_MS: Long = 3_000L

        private val leadingNumber = Regex("""^\s*(\d+)""")

        fun expectedFileCount(totalFiles: Int, startFile: String?): Int? {
            if (totalFiles <= 0) return null
            val first = startFile?.let { leadingNumber.find(it)?.groupValues?.get(1)?.toIntOrNull() } ?: 1
            return (totalFiles - first + 1).takeIf { it > 0 }
        }
    }
}
