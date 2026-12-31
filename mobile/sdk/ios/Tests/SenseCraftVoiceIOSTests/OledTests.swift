import XCTest
@testable import SenseCraftVoiceIOS

final class OledTests: XCTestCase {
    func testFrameEncoding() throws {
        XCTAssertEqual(try Oled.text("Live", seconds: 8, priority: true), "AT+TEXTFOR=8:1,Live")
        let frame = [UInt8](repeating: 0, count: 528)
        let packet = try Oled.packets(frame, base: nil, seconds: 8, id: 0, limit: 182, priority: true)
        XCTAssertEqual(packet.first?[5], 136)
        let base = (0..<528).map { UInt8(truncatingIfNeeded: $0) }
        var changed = base
        changed[527] = 42
        let packets = try Oled.packets(changed, base: base, seconds: 5, id: 7, limit: 182)
        XCTAssertEqual(packets, [Data([137, 79, 18, 7, 128, 5, 81, 86, 118, 130, 15, 2, 1, 42])])
        XCTAssertEqual(try Oled.packets(base, base: nil, seconds: 5, id: 0, limit: 182).count, 3)
        let blank = [UInt8](repeating: 0, count: 528)
        XCTAssertEqual(try Oled.packets(blank, base: nil, seconds: 5, id: 0, limit: 20).first?.count, 16)
        XCTAssertEqual(try Oled.text("Hello\nClip", seconds: 3), "AT+TEXTFOR=3,Hello|Clip")
    }
}
