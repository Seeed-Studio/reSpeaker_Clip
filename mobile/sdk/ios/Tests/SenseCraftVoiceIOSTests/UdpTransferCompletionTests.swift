import XCTest
@testable import SenseCraftVoiceIOS

final class UdpTransferCompletionTests: XCTestCase {
    func testCountsTheFilesARunIsSentFromTheOneAResumeStartsAt() {
        XCTAssertEqual(UdpTransferCompletion.expectedFileCount(totalFiles: 30, startFile: nil), 30)
        XCTAssertEqual(UdpTransferCompletion.expectedFileCount(totalFiles: 30, startFile: "0016.opus"), 15)
        XCTAssertNil(UdpTransferCompletion.expectedFileCount(totalFiles: 0, startFile: nil))
        // A resume beyond the end of the session: the device sends its last
        // file and waits. Only TRANSFER_DONE can end that run.
        XCTAssertNil(UdpTransferCompletion.expectedFileCount(totalFiles: 3, startFile: "0009.opus"))
    }

    func testIsCompleteOnlyAfterEveryExpectedFileOnceEach() {
        var now = Date(timeIntervalSince1970: 1_000)
        let c = UdpTransferCompletion(totalFiles: 2, startFile: nil, grace: 3) { now }
        XCTAssertNil(c.timeLeft())
        XCTAssertFalse(c.addFile("0001.opus"))
        XCTAssertFalse(c.addFile("0001.opus")) // sent again, not a new file
        XCTAssertTrue(c.addFile("0002.opus"))
        now = now.addingTimeInterval(2)
        XCTAssertFalse(c.isComplete)
        now = now.addingTimeInterval(2)
        XCTAssertTrue(c.isComplete)
    }

    func testWaitsForAFileThatIsSentAgainDuringTheGrace() {
        var now = Date(timeIntervalSince1970: 1_000)
        let c = UdpTransferCompletion(totalFiles: 1, startFile: nil, grace: 3) { now }
        XCTAssertTrue(c.addFile("0001.opus"))
        // Its ACK was lost, so the device sends it once more.
        c.fileStarted()
        XCTAssertNil(c.timeLeft())
        now = now.addingTimeInterval(30)
        XCTAssertFalse(c.isComplete)
        XCTAssertTrue(c.addFile("0001.opus"))
        XCTAssertEqual(c.timeLeft(), 3)
        now = now.addingTimeInterval(4)
        XCTAssertTrue(c.isComplete)
    }

    func testWithoutAFileCountOnlyTransferDoneEndsTheRun() {
        let c = UdpTransferCompletion(totalFiles: 0, startFile: nil)
        XCTAssertFalse(c.addFile("0001.opus"))
        XCTAssertFalse(c.isComplete)
    }
}
