import Foundation

/// Sends one AT command and answers its JSON reply.
public typealias AtCommandSender = (String, TimeInterval) async throws -> JSONObject

/// A name or password the device cannot take.
public enum RouterConnectorError: Error, CustomStringConvertible {
    case invalidArgument(String)

    public var description: String {
        switch self {
        case .invalidArgument(let s): return "Invalid argument: \(s)"
        }
    }
}

/// One network of the device's scan list (`AT+WSCAN`): its strongest BSS. A
/// network that broadcasts on both bands appears once, as the stronger BSS.
///
/// `band` is `"2.4"`, `"5"` or `"6"`; `security` is `open`, `wpa2`, `wpa3`,
/// `wpa`, `wep`, `enterprise` or `other`.
public struct WifiNetwork {
    public let ssid: String
    public let band: String
    public let channel: Int
    public let rssiDbm: Int
    public let security: String

    public init(ssid: String, band: String, channel: Int, rssiDbm: Int, security: String) {
        self.ssid = ssid
        self.band = band
        self.channel = channel
        self.rssiDbm = rssiDbm
        self.security = security
    }

    public static func fromJson(_ json: JSONObject) -> WifiNetwork {
        WifiNetwork(
            ssid: text(json["ssid"]) ?? "",
            band: text(json["band"]) ?? "",
            channel: wholeNumber(json["ch"]) ?? 0,
            rssiDbm: wholeNumber(json["rssi"]) ?? 0,
            security: text(json["sec"]) ?? ""
        )
    }

    /// What this firmware joins: an open network, or WPA2 with a password (a
    /// WPA2/WPA3 network included). WPA3-only, WPA, WEP and enterprise are not.
    public var joinable: Bool { security == "open" || security == "wpa2" }

    public var needsPassword: Bool { security != "open" }
}

/// The router session (`AT+WSTA`): the Clip is a station on a LAN.
public struct RouterConnection {
    public let running: Bool
    /// The network the device saved: also when the session is not running.
    public let ssid: String?
    /// The address the router leased: the UDP target while the session runs.
    public let ip: String?
    public let port: Int?

    public init(running: Bool, ssid: String?, ip: String?, port: Int?) {
        self.running = running
        self.ssid = ssid
        self.ip = ip
        self.port = port
    }

    public static func fromAtReply(_ resp: JSONObject) -> RouterConnection {
        let data = (resp["data"] as? JSONObject) ?? resp
        return RouterConnection(
            running: flag(data["running"]) == true || text(data["mode"]) == "sta",
            ssid: text(data["ssid"]),
            ip: text(data["ip"]),
            port: wholeNumber(data["port"])
        )
    }
}

/// Router mode: the Clip joins the user's router instead of hosting an access
/// point (`AT+WSCAN`, `AT+WSTA`). Phone and Clip then share the LAN, and the
/// phone keeps its internet connection.
///
/// The onboarding flow is `scanNetworks()` → the user picks a `WifiNetwork`
/// and types its password → `join`. The BLE link carries these commands; it
/// must stay connected for them.
public final class RouterConnector {
    /// A scan powers the radio for seconds: 4–8 s measured on the bench.
    public static let scanTimeout: TimeInterval = 30

    /// The device waits up to 40 s for the association and the leased address.
    public static let joinTimeout: TimeInterval = 60
    public static let queryTimeout: TimeInterval = 10

    private let send: AtCommandSender

    public convenience init(at: AtTransport) {
        self.init(sender: { command, timeout in try await at.send(command, timeout: timeout) })
    }

    /// Tests and other transports provide the sender themselves.
    public init(sender: @escaping AtCommandSender) {
        send = sender
    }

    /// The networks in range, strongest first.
    ///
    /// `rescan: false` reads the list of the last scan at once. The device
    /// refuses a scan while its Wi-Fi is up, a recording runs or the battery
    /// is below the Wi-Fi floor: the error then carries the device's reason.
    public func scanNetworks(rescan: Bool = true) async throws -> [WifiNetwork] {
        let command = rescan ? "AT+WSCAN" : "AT+WSCAN?"
        let first = try Self.data(try await send(command, Self.scanTimeout), command)
        var networks = try Self.networksOf(first)
        let total = wholeNumber(first["total"]) ?? 0
        var page = 2
        while networks.count < total {
            let next = "AT+WSCAN?\(page)"
            let data = try Self.data(try await send(next, Self.queryTimeout), next)
            let received = try Self.networksOf(data)
            if received.isEmpty { break }  // a page beyond the end
            networks.append(contentsOf: received)
            page += 1
        }
        return networks
    }

    /// The router session: running or not, the saved network, the LAN address.
    public func status() async throws -> RouterConnection {
        let command = "AT+WSTA?"
        return RouterConnection.fromAtReply(
            try Self.data(try await send(command, Self.queryTimeout), command))
    }

    /// Join a network and wait for the address it leases.
    ///
    /// An open network takes no password (`nil` or `""`). Only
    /// `WifiNetwork.joinable` networks can be joined. The network is saved on
    /// the device: `rejoin()` connects to it again later. A recording must
    /// not be running, and the device's Wi-Fi must be off.
    public func join(_ ssid: String, password: String? = nil) async throws -> RouterConnection {
        let command = "AT+WSTA=\(try Self.checkedSsid(ssid)),\(try Self.checkedPassword(password ?? ""))"
        return RouterConnection.fromAtReply(
            try Self.data(try await send(command, Self.joinTimeout), "AT+WSTA"))
    }

    /// Join the saved network again.
    public func rejoin() async throws -> RouterConnection {
        let command = "AT+WSTA=on"
        return RouterConnection.fromAtReply(
            try Self.data(try await send(command, Self.joinTimeout), command))
    }

    /// Leave the network. The saved network stays, and the device's own
    /// access point is what `AT+WIFI=on` brings up again.
    public func leave() async throws {
        let command = "AT+WSTA=off"
        _ = try Self.data(try await send(command, Self.queryTimeout), command)
    }

    // MARK: - Parts the tests reach

    /// The networks of one page of a scan reply.
    public static func networksOf(_ data: JSONObject) throws -> [WifiNetwork] {
        guard let values = data["networks"] as? [Any] else {
            throw SenseCraftVoiceError.invalidResponse("AT+WSCAN reply has no networks list")
        }
        return values.compactMap { $0 as? JSONObject }.map(WifiNetwork.fromJson)
    }

    /// A network name the device accepts: 1..32 UTF-8 bytes, and nothing the
    /// device cannot take back — it splits the command on the first comma and
    /// puts the name unescaped into its JSON answers.
    public static func checkedSsid(_ ssid: String) throws -> String {
        let count = ssid.utf8.count
        if count == 0 || count > 32 {
            throw RouterConnectorError.invalidArgument("ssid must contain 1..32 UTF-8 bytes")
        }
        if matches(forbiddenName, ssid) {
            throw RouterConnectorError.invalidArgument(
                "ssid cannot contain control characters, a comma, a quote or a backslash")
        }
        return ssid
    }

    /// A WPA2 password of 8..64 bytes, or `""` for an open network.
    public static func checkedPassword(_ password: String) throws -> String {
        let count = password.utf8.count
        if count != 0 && (count < 8 || count > 64) {
            throw RouterConnectorError.invalidArgument(
                "password must be empty for an open network or contain 8..64 bytes")
        }
        if matches(controlCharacters, password) {
            throw RouterConnectorError.invalidArgument("password cannot contain control characters")
        }
        return password
    }

    /// The device's reason in a refusal, wherever the firmware puts it.
    public static func failureDetail(_ resp: JSONObject) -> String {
        for source in [resp, resp["data"] as? JSONObject] {
            guard let source else { continue }
            for key in ["msg", "message", "error"] {
                if let value = text(source[key]) { return value }
            }
        }
        return String(describing: resp)
    }

    private static let controlCharacters = try! NSRegularExpression(pattern: "[\\x00-\\x1f\\x7f]")
    private static let forbiddenName = try! NSRegularExpression(pattern: "[\\x00-\\x1f\\x7f,\"\\\\]")

    private static func matches(_ regex: NSRegularExpression, _ text: String) -> Bool {
        let range = NSRange(text.startIndex..., in: text)
        return regex.firstMatch(in: text, options: [], range: range) != nil
    }

    private static func data(_ resp: JSONObject, _ command: String) throws -> JSONObject {
        guard flag(resp["ok"]) == true else {
            throw SenseCraftVoiceError.invalidResponse("\(command) failed: \(failureDetail(resp))")
        }
        return (resp["data"] as? JSONObject) ?? resp
    }
}

private func text(_ value: Any?) -> String? {
    guard let value = value, !(value is NSNull) else { return nil }
    let result = String(describing: value).trimmingCharacters(in: .whitespaces)
    return result.isEmpty ? nil : result
}

private func wholeNumber(_ value: Any?) -> Int? {
    if let number = value as? NSNumber { return number.intValue }
    if let string = value as? String { return Int(string.trimmingCharacters(in: .whitespaces)) }
    return nil
}

private func flag(_ value: Any?) -> Bool? {
    if let number = value as? NSNumber { return number.boolValue }
    guard let string = value as? String else { return nil }
    switch string.lowercased() {
    case "true", "1", "yes": return true
    case "false", "0", "no": return false
    default: return nil
    }
}
