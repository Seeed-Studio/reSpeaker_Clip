import Foundation

enum Oled {
    static func text(_ text: String, seconds: Int, priority: Bool = false) throws -> String {
        let value = text.replacingOccurrences(of: "\n", with: "|")
        let lines = value.components(separatedBy: "|")
        guard (1...60).contains(seconds), lines.count <= 2,
              lines.allSatisfy({ line in
                  line.utf8.count <= 64 && line.utf8.contains(where: { $0 != 32 }) &&
                  line.utf8.allSatisfy { (32...126).contains($0) }
              }) else {
            throw SenseCraftVoiceError.unsupported("Expected 1-2 printable ASCII lines and 1-60 seconds")
        }
        let duration = String(seconds) + (priority ? ":1" : "")
        return "AT+TEXTFOR=\(duration),\(value)"
    }

    private static func rle(_ p: [UInt8]) -> [UInt8] {
        var output = [UInt8]()
        var pos = 0
        var start = 0
        func flush() {
            if pos > start {
                output.append(UInt8(pos - start - 1))
                output.append(contentsOf: p[start..<pos])
                start = pos
            }
        }
        while pos < p.count {
            var end = pos + 1
            while end < p.count && end - pos < 128 && p[pos] == p[end] { end += 1 }
            if end - pos >= 3 {
                flush()
                output.append(contentsOf: [UInt8(127 + end - pos), p[pos]])
                pos = end
                start = pos
            } else {
                pos += 1
                if pos - start == 128 { flush() }
            }
        }
        flush()
        return output
    }

    private static func delta(_ p: [UInt8], base: [UInt8]) -> [UInt8] {
        var crc = UInt32.max
        for b in base {
            crc ^= UInt32(b)
            for _ in 0..<8 {
                crc = (crc >> 1) ^ ((crc & 1) == 1 ? 0xedb88320 : 0)
            }
        }
        crc = ~crc
        var output = (0..<4).map { UInt8(truncatingIfNeeded: crc >> ($0 * 8)) }
        var i = 0
        while i < p.count {
            if p[i] == base[i] {
                i += 1
                continue
            }
            let start = i
            i += 1
            var end = i
            while i < p.count && i - start < 255 && i - end <= 3 {
                if p[i] != base[i] { end = i + 1 }
                i += 1
            }
            output.append(contentsOf: [UInt8(truncatingIfNeeded: start), UInt8(start >> 8), UInt8(end - start)])
            output.append(contentsOf: p[start..<end])
        }
        return output
    }

    static func packets(_ pixels: [UInt8], base: [UInt8]?, seconds: Int, id: UInt8, limit: Int, priority: Bool = false) throws -> [Data] {
        guard pixels.count == 528, (1...60).contains(seconds), limit >= 20 else {
            throw SenseCraftVoiceError.unsupported("Expected 528 bytes, 1-60 seconds and at least 20 bytes per write")
        }
        var data = pixels
        var mode: UInt8 = 16
        let packed = rle(pixels)
        if packed.count < data.count {
            mode = 17
            data = packed
        }
        if let base, base.count == pixels.count {
            let diff = delta(pixels, base: base)
            if diff.count < data.count {
                mode = 18
                data = diff
            }
        }
        let step = min(limit, 182) - 6
        var packets = [Data]()
        for i in stride(from: 0, to: data.count, by: step) {
            let end = min(data.count, i + step)
            let flags = UInt8(packets.count) | (end == data.count ? 128 : 0)
            var packet = Data([137, 79, mode, id, flags, UInt8(seconds) | (priority ? 128 : 0)])
            packet.append(contentsOf: data[i..<end])
            packets.append(packet)
        }
        return packets
    }
}
