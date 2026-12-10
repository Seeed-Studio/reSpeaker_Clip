import Foundation

/// Ends a Wi-Fi (UDP) download when the device's last frame is lost.
///
/// The firmware sends `TRANSFER_DONE` once and never repeats it. Over UDP every
/// file is CRC-checked and acknowledged, so once each file this run is owed has
/// arrived, the download is complete whether or not that frame shows up. A
/// session that is still being recorded grows while it is read, so over BLE
/// that frame stays the only end.
public final class UdpTransferCompletion {
    /// How long `TRANSFER_DONE` gets after the last expected file arrived.
    public static let defaultGrace: TimeInterval = 3

    /// The files this run is sent, counted from the one a resume starts at.
    ///
    /// `nil` when the device did not say, or when that start lies beyond the
    /// end of the session: then only `TRANSFER_DONE` can end the run.
    public let expectedFiles: Int?

    private let grace: TimeInterval
    private let now: () -> Date
    private var files = Set<String>()
    private var allInAt: Date?

    public init(
        totalFiles: Int,
        startFile: String?,
        grace: TimeInterval = UdpTransferCompletion.defaultGrace,
        now: @escaping () -> Date = Date.init
    ) {
        expectedFiles = Self.expectedFileCount(totalFiles: totalFiles, startFile: startFile)
        self.grace = grace
        self.now = now
    }

    public static func expectedFileCount(totalFiles: Int, startFile: String?) -> Int? {
        if totalFiles <= 0 { return nil }
        let digits = startFile?.drop(while: { $0.isWhitespace }).prefix(while: { $0.isNumber })
        let first = digits.flatMap { Int($0) } ?? 1
        let count = totalFiles - first + 1
        return count > 0 ? count : nil
    }

    /// The device started a file. A file that is sent again means the ACK of
    /// its first copy was lost: the download is not complete while it runs.
    public func fileStarted() {
        allInAt = nil
    }

    /// A file that passed its CRC32. `true` once every expected file is in.
    @discardableResult
    public func addFile(_ name: String) -> Bool {
        files.insert(name)
        guard let expected = expectedFiles, files.count >= expected else { return false }
        if allInAt == nil { allInAt = now() }
        return true
    }

    /// How much longer `TRANSFER_DONE` may take. `nil` while a file is still
    /// owed or being sent.
    public func timeLeft(at date: Date? = nil) -> TimeInterval? {
        guard let allInAt else { return nil }
        return grace - (date ?? now()).timeIntervalSince(allInAt)
    }

    /// Every expected file is in and `TRANSFER_DONE` did not come in time.
    public var isComplete: Bool { (timeLeft() ?? 1) <= 0 }
}
