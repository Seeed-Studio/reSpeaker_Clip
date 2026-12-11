import XCTest
@testable import SenseCraftVoiceIOS

final class RouterConnectorTests: XCTestCase {
    /// Answers each command from a table, and remembers what was sent.
    private final class FakeDevice {
        let replies: [String: JSONObject]
        private(set) var sent: [(command: String, timeout: TimeInterval)] = []

        init(_ replies: [String: JSONObject]) { self.replies = replies }

        func send(_ command: String, _ timeout: TimeInterval) async throws -> JSONObject {
            sent.append((command, timeout))
            guard let reply = replies[command] else {
                throw SenseCraftVoiceError.internalError("unexpected command \(command)")
            }
            return reply
        }
    }

    private func network(
        _ ssid: String, band: String = "2.4", ch: Int = 6, rssi: Int = -50, sec: String = "wpa2"
    ) -> JSONObject {
        ["ssid": ssid, "band": band, "ch": ch, "rssi": rssi, "sec": sec]
    }

    private func scanPage(_ page: Int, _ total: Int, _ networks: [JSONObject]) -> JSONObject {
        let data: JSONObject = [
            "total": total, "page": page, "per_page": 7, "age_s": 0, "networks": networks,
        ]
        return ["ok": true, "data": data]
    }

    private func joined(ssid: String = "Office", ip: String = "192.168.1.23") -> JSONObject {
        let data: JSONObject = ["mode": "sta", "ssid": ssid, "ip": ip, "port": 8089]
        return ["ok": true, "data": data]
    }

    private func seven(_ prefix: String) -> [JSONObject] {
        (0..<7).map { network("\(prefix)\($0)") }
    }

    private func refused(_ message: String) -> JSONObject {
        ["ok": false, "msg": message]
    }

    func testAScanReadsEveryPageUntilTheListIsComplete() async throws {
        let device = FakeDevice([
            "AT+WSCAN": scanPage(1, 12, seven("net")),
            "AT+WSCAN?2": scanPage(2, 12, (7..<12).map { network("net\($0)") }),
        ])
        let connector = RouterConnector(sender: device.send)
        let networks = try await connector.scanNetworks()
        XCTAssertEqual(networks.map(\.ssid), (0..<12).map { "net\($0)" })
        XCTAssertEqual(device.sent.map(\.command), ["AT+WSCAN", "AT+WSCAN?2"])
        // A scan powers the radio for seconds: the first command waits it out.
        XCTAssertEqual(device.sent.first?.timeout, RouterConnector.scanTimeout)
        XCTAssertGreaterThanOrEqual(RouterConnector.scanTimeout, 20)
    }

    func testTheListOfTheLastScanIsReadAgainWithoutAScan() async throws {
        let device = FakeDevice([
            "AT+WSCAN?": scanPage(1, 1, [network("ASUS_5G", band: "5", ch: 149, rssi: -37)]),
        ])
        let networks = try await RouterConnector(sender: device.send).scanNetworks(rescan: false)
        XCTAssertEqual(device.sent.map(\.command), ["AT+WSCAN?"])
        XCTAssertEqual(networks.first?.band, "5")
        XCTAssertEqual(networks.first?.channel, 149)
        XCTAssertEqual(networks.first?.rssiDbm, -37)
    }

    func testAPageThatComesBackEmptyEndsTheList() async throws {
        let device = FakeDevice([
            "AT+WSCAN": scanPage(1, 9, seven("net")),
            "AT+WSCAN?2": scanPage(2, 9, []),
        ])
        let networks = try await RouterConnector(sender: device.send).scanNetworks()
        XCTAssertEqual(networks.count, 7)
        XCTAssertEqual(device.sent.count, 2)
    }

    func testARefusalCarriesTheDeviceReason() async throws {
        let device = FakeDevice(["AT+WSCAN": refused("WiFi is running, turn it off first")])
        do {
            _ = try await RouterConnector(sender: device.send).scanNetworks()
            XCTFail("expected a refusal")
        } catch let error as SenseCraftVoiceError {
            XCTAssertTrue("\(error)".contains("WiFi is running"))
        }
    }

    func testAReplyWithoutTheNetworksListIsRefused() async throws {
        let device = FakeDevice([
            "AT+WSCAN": ["ok": true, "data": ["total": 0, "page": 1, "per_page": 7, "networks": "none"] as JSONObject],
        ])
        do {
            _ = try await RouterConnector(sender: device.send).scanNetworks()
            XCTFail("expected a refusal")
        } catch is SenseCraftVoiceError {
        }
    }

    func testSaysWhetherTheDeviceCanJoinAndWhetherItNeedsAPassword() {
        func at(_ sec: String) -> WifiNetwork { WifiNetwork.fromJson(network("x", sec: sec)) }
        XCTAssertTrue(at("open").joinable)
        XCTAssertFalse(at("open").needsPassword)
        XCTAssertTrue(at("wpa2").joinable)
        XCTAssertTrue(at("wpa2").needsPassword)
        for name in ["wpa3", "wpa", "wep", "enterprise", "other"] {
            XCTAssertFalse(at(name).joinable, name)
        }
    }

    func testJoiningSendsTheNetworkAndThePasswordAndWaitsOutTheAssociation() async throws {
        let device = FakeDevice(["AT+WSTA=Office,secret,with,commas": joined()])
        let router = try await RouterConnector(sender: device.send)
            .join("Office", password: "secret,with,commas")
        XCTAssertEqual(device.sent.map(\.command), ["AT+WSTA=Office,secret,with,commas"])
        XCTAssertEqual(device.sent.first?.timeout, RouterConnector.joinTimeout)
        XCTAssertGreaterThanOrEqual(RouterConnector.joinTimeout, 40)
        XCTAssertTrue(router.running)
        XCTAssertEqual(router.ssid, "Office")
        XCTAssertEqual(router.ip, "192.168.1.23")
        XCTAssertEqual(router.port, 8089)
    }

    func testAnOpenNetworkIsJoinedWithAnEmptyPassword() async throws {
        for password: String? in [nil, ""] {
            let device = FakeDevice(["AT+WSTA=Cafe,": joined(ssid: "Cafe", ip: "10.0.0.2")])
            let router = try await RouterConnector(sender: device.send).join("Cafe", password: password)
            XCTAssertEqual(device.sent.map(\.command), ["AT+WSTA=Cafe,"])
            XCTAssertEqual(router.ssid, "Cafe")
        }
    }

    func testWhatTheDeviceCannotTakeIsRefusedBeforeAnythingIsSent() async throws {
        let device = FakeDevice([:])
        let connector = RouterConnector(sender: device.send)
        for badSsid in ["", String(repeating: "x", count: 33), "a,b", "a\"b", "a\\b", "a\tb"] {
            do {
                _ = try await connector.join(badSsid, password: "secret123")
                XCTFail("expected a refusal for \(badSsid)")
            } catch is RouterConnectorError {
            }
        }
        for badPassword in ["short", String(repeating: "x", count: 65), "secret123\n"] {
            do {
                _ = try await connector.join("Office", password: badPassword)
                XCTFail("expected a refusal for \(badPassword)")
            } catch is RouterConnectorError {
            }
        }
        XCTAssertTrue(device.sent.isEmpty)
    }

    func testANameIsMeasuredInBytes() async throws {
        let device = FakeDevice(["AT+WSTA=办公室,secret123": joined(ssid: "办公室", ip: "10.0.0.3")])
        let router = try await RouterConnector(sender: device.send).join("办公室", password: "secret123")
        XCTAssertEqual(router.ssid, "办公室")  // 9 bytes
        do {
            _ = try await RouterConnector(sender: device.send)
                .join(String(repeating: "办", count: 11), password: "secret123")  // 33 bytes
            XCTFail("expected a refusal")
        } catch is RouterConnectorError {
        }
    }

    func testAFailedJoinNamesTheStageTheDeviceStoppedAt() async throws {
        let device = FakeDevice([
            "AT+WSTA=Office,wrong-password": refused("Failed to connect (sta:assoc=2@3,4012 rc=-116 c=1/0/3 m=0)"),
        ])
        do {
            _ = try await RouterConnector(sender: device.send).join("Office", password: "wrong-password")
            XCTFail("expected a refusal")
        } catch let error as SenseCraftVoiceError {
            XCTAssertTrue("\(error)".contains("sta:assoc=2"))
        }
    }

    func testStatusRejoinAndLeaveUseTheStatusOnAndOffForms() async throws {
        let saved: JSONObject = [
            "running": false, "mode": "ap", "ssid": "Office", "supp": "none", "last_error": "",
        ]
        let device = FakeDevice([
            "AT+WSTA?": ["ok": true, "data": saved],
            "AT+WSTA=on": joined(),
            "AT+WSTA=off": ["ok": true, "data": ["mode": "ap"] as JSONObject],
        ])
        let connector = RouterConnector(sender: device.send)
        let status = try await connector.status()
        let again = try await connector.rejoin()
        try await connector.leave()
        XCTAssertFalse(status.running)
        XCTAssertEqual(status.ssid, "Office")
        XCTAssertNil(status.ip)
        XCTAssertTrue(again.running)
        XCTAssertEqual(device.sent.map(\.command), ["AT+WSTA?", "AT+WSTA=on", "AT+WSTA=off"])
    }

    func testASessionThatRunsReportsTheLeasedAddress() {
        let data: JSONObject = ["running": true, "mode": "sta", "ssid": "Office", "ip": "10.0.0.9", "port": 8089]
        let running = RouterConnection.fromAtReply(["ok": true, "data": data])
        XCTAssertTrue(running.running)
        XCTAssertEqual(running.ip, "10.0.0.9")
        XCTAssertEqual(running.port, 8089)
    }
}
