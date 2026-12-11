package io.sensecraft.voice.android

import org.json.JSONObject

/** Sends one AT command and answers its JSON reply. */
fun interface AtCommandSender {
    suspend fun send(command: String, timeoutMs: Long): JSONObject
}

/**
 * One network of the device's scan list (`AT+WSCAN`): its strongest BSS. A
 * network that broadcasts on both bands appears once, as the stronger BSS.
 *
 * [band] is `"2.4"`, `"5"` or `"6"`; [security] is `open`, `wpa2`, `wpa3`,
 * `wpa`, `wep`, `enterprise` or `other`.
 */
data class WifiNetwork(
    val ssid: String,
    val band: String,
    val channel: Int,
    val rssiDbm: Int,
    val security: String,
) {
    /**
     * What this firmware joins: an open network, or WPA2 with a password (a
     * WPA2/WPA3 network included). WPA3-only, WPA, WEP and enterprise are not.
     */
    val joinable: Boolean get() = security == "open" || security == "wpa2"

    val needsPassword: Boolean get() = security != "open"

    companion object {
        fun fromJson(json: JSONObject): WifiNetwork = WifiNetwork(
            ssid = json.optStringOrNull("ssid") ?: "",
            band = json.optStringOrNull("band") ?: "",
            channel = json.optIntOrNull("ch") ?: 0,
            rssiDbm = json.optIntOrNull("rssi") ?: 0,
            security = json.optStringOrNull("sec") ?: "",
        )
    }
}

/** The router session (`AT+WSTA`): the Clip is a station on a LAN. */
data class RouterConnection(
    val running: Boolean,
    val ssid: String?,
    val ip: String?,
    val port: Int?,
) {
    companion object {
        fun fromAtReply(resp: JSONObject): RouterConnection {
            val data = resp.optJSONObject("data") ?: resp
            return RouterConnection(
                running = data.optBoolOrNull("running") == true || data.optStringOrNull("mode") == "sta",
                ssid = data.optStringOrNull("ssid")?.takeIf { it.isNotEmpty() },
                ip = data.optStringOrNull("ip")?.takeIf { it.isNotEmpty() },
                port = data.optIntOrNull("port"),
            )
        }
    }
}

/**
 * Router mode: the Clip joins the user's router instead of hosting an access
 * point (`AT+WSCAN`, `AT+WSTA`). Phone and Clip then share the LAN, and the
 * phone keeps its internet connection.
 *
 * The onboarding flow is [scanNetworks] → the user picks a [WifiNetwork] and
 * types its password → [join]. The BLE link carries these commands; it must
 * stay connected for them.
 */
class RouterConnector(private val send: AtCommandSender) {
    constructor(at: AtTransport) : this(AtCommandSender { command, timeoutMs ->
        at.send(command, timeoutMs)
    })

    /** The networks in range, strongest first. */
    suspend fun scanNetworks(rescan: Boolean = true): List<WifiNetwork> {
        val command = if (rescan) "AT+WSCAN" else "AT+WSCAN?"
        val first = data(send.send(command, SCAN_TIMEOUT_MS), command)
        val networks = networksOf(first).toMutableList()
        val total = first.optIntOrNull("total") ?: 0
        var page = 2
        while (networks.size < total) {
            val next = "AT+WSCAN?$page"
            val received = networksOf(data(send.send(next, QUERY_TIMEOUT_MS), next))
            if (received.isEmpty()) break // a page beyond the end
            networks.addAll(received)
            page++
        }
        return networks
    }

    /** The router session: running or not, the saved network, the LAN address. */
    suspend fun status(): RouterConnection =
        RouterConnection.fromAtReply(data(send.send("AT+WSTA?", QUERY_TIMEOUT_MS), "AT+WSTA?"))

    /**
     * Join a network and wait for the address it leases.
     *
     * An open network takes no [password] (`null` or `""`). Only
     * [WifiNetwork.joinable] networks can be joined. The network is saved on
     * the device: [rejoin] connects to it again later. A recording must not
     * be running, and the device's Wi-Fi must be off.
     */
    suspend fun join(ssid: String, password: String? = null): RouterConnection {
        val command = "AT+WSTA=${checkedSsid(ssid)},${checkedPassword(password ?: "")}"
        return RouterConnection.fromAtReply(data(send.send(command, JOIN_TIMEOUT_MS), "AT+WSTA"))
    }

    /** Join the saved network again. */
    suspend fun rejoin(): RouterConnection =
        RouterConnection.fromAtReply(data(send.send("AT+WSTA=on", JOIN_TIMEOUT_MS), "AT+WSTA=on"))

    /**
     * Leave the network. The saved network stays, and the device's own access
     * point is what `AT+WIFI=on` brings up again.
     */
    suspend fun leave() {
        data(send.send("AT+WSTA=off", QUERY_TIMEOUT_MS), "AT+WSTA=off")
    }

    companion object {
        /** A scan powers the radio for seconds: 4–8 s measured on the bench. */
        const val SCAN_TIMEOUT_MS = 30_000L

        /** The device waits up to 40 s for the association and the leased address. */
        const val JOIN_TIMEOUT_MS = 60_000L
        const val QUERY_TIMEOUT_MS = 10_000L

        private val control = Regex("[\\x00-\\x1f\\x7f]")
        private val forbidden = Regex("[\\x00-\\x1f\\x7f,\"\\\\]")

        /** The networks of one page of a scan reply. */
        fun networksOf(data: JSONObject): List<WifiNetwork> {
            val values = data.optJSONArray("networks")
                ?: throw SenseCraftVoiceError.InvalidResponse("AT+WSCAN reply has no networks list")
            return (0 until values.length())
                .mapNotNull { values.optJSONObject(it) }
                .map { WifiNetwork.fromJson(it) }
        }

        /**
         * A network name the device accepts: 1..32 UTF-8 bytes, and nothing
         * the device cannot take back — it splits the command on the first
         * comma and puts the name unescaped into its JSON answers.
         */
        fun checkedSsid(ssid: String): String {
            val bytes = ssid.toByteArray(Charsets.UTF_8).size
            if (bytes == 0 || bytes > 32) {
                throw IllegalArgumentException("ssid must contain 1..32 UTF-8 bytes")
            }
            if (forbidden.containsMatchIn(ssid)) {
                throw IllegalArgumentException(
                    "ssid cannot contain control characters, a comma, a quote or a backslash",
                )
            }
            return ssid
        }

        /** A WPA2 password of 8..64 bytes, or `""` for an open network. */
        fun checkedPassword(password: String): String {
            val bytes = password.toByteArray(Charsets.UTF_8).size
            if (bytes != 0 && (bytes < 8 || bytes > 64)) {
                throw IllegalArgumentException(
                    "password must be empty for an open network or contain 8..64 bytes",
                )
            }
            if (control.containsMatchIn(password)) {
                throw IllegalArgumentException("password cannot contain control characters")
            }
            return password
        }

        /** The device's reason in a refusal, wherever the firmware puts it. */
        fun failureDetail(resp: JSONObject): String {
            for (source in listOf(resp, resp.optJSONObject("data"))) {
                if (source != null) {
                    for (key in listOf("msg", "message", "error")) {
                        val value = source.optStringOrNull(key)
                        if (!value.isNullOrEmpty()) return value
                    }
                }
            }
            return resp.toString()
        }

        private fun data(resp: JSONObject, command: String): JSONObject {
            if (resp.optBoolean("ok") != true) {
                throw SenseCraftVoiceError.InvalidResponse("$command failed: ${failureDetail(resp)}")
            }
            return resp.optJSONObject("data") ?: resp
        }
    }
}
