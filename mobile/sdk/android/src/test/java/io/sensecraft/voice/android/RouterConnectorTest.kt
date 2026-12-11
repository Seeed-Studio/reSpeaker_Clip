package io.sensecraft.voice.android

import kotlinx.coroutines.runBlocking
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

class RouterConnectorTest {
    /** Answers each command from a table, and remembers what was sent. */
    private class FakeDevice(private val replies: Map<String, JSONObject>) : AtCommandSender {
        val sent = mutableListOf<Pair<String, Long>>()

        override suspend fun send(command: String, timeoutMs: Long): JSONObject {
            sent += command to timeoutMs
            return replies[command] ?: throw IllegalStateException("unexpected command $command")
        }

        val connector get() = RouterConnector(this)
    }

    private fun network(
        ssid: String,
        band: String = "2.4",
        ch: Int = 6,
        rssi: Int = -50,
        sec: String = "wpa2",
    ) = JSONObject(mapOf("ssid" to ssid, "band" to band, "ch" to ch, "rssi" to rssi, "sec" to sec))

    private fun scanPage(page: Int, total: Int, networks: List<JSONObject>) = JSONObject(
        mapOf(
            "ok" to true,
            "data" to JSONObject(
                mapOf(
                    "total" to total,
                    "page" to page,
                    "per_page" to 7,
                    "age_s" to 0,
                    "networks" to JSONArray(networks),
                ),
            ),
        ),
    )

    private fun joined(ssid: String = "Office", ip: String = "192.168.1.23") = JSONObject(
        mapOf(
            "ok" to true,
            "data" to JSONObject(
                mapOf("mode" to "sta", "ssid" to ssid, "ip" to ip, "port" to 8089),
            ),
        ),
    )

    private fun seven(prefix: String) = (0 until 7).map { network("$prefix$it") }

    @Test
    fun aScanReadsEveryPageUntilTheListIsComplete() = runBlocking {
        val device = FakeDevice(
            mapOf(
                "AT+WSCAN" to scanPage(1, 12, seven("net")),
                "AT+WSCAN?2" to scanPage(2, 12, (7 until 12).map { network("net$it") }),
            ),
        )
        val networks = device.connector.scanNetworks()
        assertEquals((0 until 12).map { "net$it" }, networks.map { it.ssid })
        assertEquals(listOf("AT+WSCAN", "AT+WSCAN?2"), device.sent.map { it.first })
        // A scan powers the radio for seconds: the first command waits it out.
        assertEquals(RouterConnector.SCAN_TIMEOUT_MS, device.sent.first().second)
        assertTrue(RouterConnector.SCAN_TIMEOUT_MS >= 20_000L)
    }

    @Test
    fun theListOfTheLastScanIsReadAgainWithoutAScan() = runBlocking {
        val device = FakeDevice(
            mapOf(
                "AT+WSCAN?" to scanPage(
                    1, 1, listOf(network("ASUS_5G", band = "5", ch = 149, rssi = -37)),
                ),
            ),
        )
        val networks = device.connector.scanNetworks(rescan = false)
        assertEquals(listOf("AT+WSCAN?"), device.sent.map { it.first })
        assertEquals("5", networks.single().band)
        assertEquals(149, networks.single().channel)
        assertEquals(-37, networks.single().rssiDbm)
    }

    @Test
    fun aPageThatComesBackEmptyEndsTheList() = runBlocking {
        val device = FakeDevice(
            mapOf(
                "AT+WSCAN" to scanPage(1, 9, seven("net")),
                "AT+WSCAN?2" to scanPage(2, 9, emptyList()),
            ),
        )
        assertEquals(7, device.connector.scanNetworks().size)
        assertEquals(2, device.sent.size)
    }

    @Test
    fun aRefusalCarriesTheDeviceReason() = runBlocking {
        val device = FakeDevice(
            mapOf("AT+WSCAN" to JSONObject(mapOf("ok" to false, "msg" to "WiFi is running, turn it off first"))),
        )
        try {
            device.connector.scanNetworks()
            fail("expected a refusal")
        } catch (e: SenseCraftVoiceError.InvalidResponse) {
            assertTrue(e.message!!.contains("WiFi is running"))
        }
    }

    @Test
    fun aReplyWithoutTheNetworksListIsRefused() = runBlocking {
        val device = FakeDevice(
            mapOf(
                "AT+WSCAN" to JSONObject(
                    mapOf(
                        "ok" to true,
                        "data" to JSONObject(mapOf("total" to 0, "page" to 1, "per_page" to 7, "networks" to "none")),
                    ),
                ),
            ),
        )
        try {
            device.connector.scanNetworks()
            fail("expected a refusal")
        } catch (_: SenseCraftVoiceError.InvalidResponse) {
        }
    }

    @Test
    fun saysWhetherTheDeviceCanJoinAndWhetherItNeedsAPassword() {
        fun at(sec: String) = WifiNetwork.fromJson(network("x", sec = sec))
        assertTrue(at("open").joinable)
        assertFalse(at("open").needsPassword)
        assertTrue(at("wpa2").joinable)
        assertTrue(at("wpa2").needsPassword)
        for (notJoinable in listOf("wpa3", "wpa", "wep", "enterprise", "other")) {
            assertFalse(notJoinable, at(notJoinable).joinable)
        }
    }

    @Test
    fun joiningSendsTheNetworkAndThePasswordAndWaitsOutTheAssociation() = runBlocking {
        val device = FakeDevice(mapOf("AT+WSTA=Office,secret,with,commas" to joined()))
        val router = device.connector.join("Office", "secret,with,commas")
        assertEquals("AT+WSTA=Office,secret,with,commas", device.sent.single().first)
        assertEquals(RouterConnector.JOIN_TIMEOUT_MS, device.sent.single().second)
        assertTrue(RouterConnector.JOIN_TIMEOUT_MS >= 40_000L)
        assertTrue(router.running)
        assertEquals("Office", router.ssid)
        assertEquals("192.168.1.23", router.ip)
        assertEquals(8089, router.port)
    }

    @Test
    fun anOpenNetworkIsJoinedWithAnEmptyPassword() = runBlocking {
        for (password in listOf(null, "")) {
            val device = FakeDevice(mapOf("AT+WSTA=Cafe," to joined("Cafe", "10.0.0.2")))
            val router = device.connector.join("Cafe", password)
            assertEquals("AT+WSTA=Cafe,", device.sent.single().first)
            assertEquals("Cafe", router.ssid)
        }
    }

    @Test
    fun whatTheDeviceCannotTakeIsRefusedBeforeAnythingIsSent() = runBlocking {
        val device = FakeDevice(emptyMap())
        val connector = device.connector
        for (badSsid in listOf("", "x".repeat(33), "a,b", "a\"b", "a\\b", "a\tb")) {
            try {
                connector.join(badSsid, "secret123")
                fail("expected a refusal for $badSsid")
            } catch (_: IllegalArgumentException) {
            }
        }
        for (badPassword in listOf("short", "x".repeat(65), "secret123\n")) {
            try {
                connector.join("Office", badPassword)
                fail("expected a refusal for $badPassword")
            } catch (_: IllegalArgumentException) {
            }
        }
        assertTrue(device.sent.isEmpty())
    }

    @Test
    fun aNameIsMeasuredInBytes() = runBlocking {
        val device = FakeDevice(mapOf("AT+WSTA=办公室,secret123" to joined("办公室", "10.0.0.3")))
        assertEquals("办公室", device.connector.join("办公室", "secret123").ssid) // 9 bytes
        try {
            device.connector.join("办".repeat(11), "secret123") // 33 bytes
            fail("expected a refusal")
        } catch (_: IllegalArgumentException) {
        }
    }

    @Test
    fun aFailedJoinNamesTheStageTheDeviceStoppedAt() = runBlocking {
        val device = FakeDevice(
            mapOf(
                "AT+WSTA=Office,wrong-password" to JSONObject(
                    mapOf(
                        "ok" to false,
                        "msg" to "Failed to connect (sta:assoc=2@3,4012 rc=-116 c=1/0/3 m=0)",
                    ),
                ),
            ),
        )
        try {
            device.connector.join("Office", "wrong-password")
            fail("expected a refusal")
        } catch (e: SenseCraftVoiceError.InvalidResponse) {
            assertTrue(e.message!!.contains("sta:assoc=2"))
        }
    }

    @Test
    fun statusRejoinAndLeaveUseTheStatusOnAndOffForms() = runBlocking {
        val device = FakeDevice(
            mapOf(
                "AT+WSTA?" to JSONObject(
                    mapOf(
                        "ok" to true,
                        "data" to JSONObject(
                            mapOf("running" to false, "mode" to "ap", "ssid" to "Office", "supp" to "none", "last_error" to ""),
                        ),
                    ),
                ),
                "AT+WSTA=on" to joined(),
                "AT+WSTA=off" to JSONObject(mapOf("ok" to true, "data" to JSONObject(mapOf("mode" to "ap")))),
            ),
        )
        val saved = device.connector.status()
        val again = device.connector.rejoin()
        device.connector.leave()
        assertFalse(saved.running)
        assertEquals("Office", saved.ssid)
        assertNull(saved.ip)
        assertTrue(again.running)
        assertEquals(listOf("AT+WSTA?", "AT+WSTA=on", "AT+WSTA=off"), device.sent.map { it.first })
    }

    @Test
    fun aSessionThatRunsReportsTheLeasedAddress() {
        val running = RouterConnection.fromAtReply(
            JSONObject(
                mapOf(
                    "ok" to true,
                    "data" to JSONObject(
                        mapOf("running" to true, "mode" to "sta", "ssid" to "Office", "ip" to "10.0.0.9", "port" to 8089),
                    ),
                ),
            ),
        )
        assertTrue(running.running)
        assertEquals("10.0.0.9", running.ip)
        assertEquals(8089, running.port)
    }
}
