import Foundation
import XCTest
@testable import WheelCore

final class HIDTunnelTests: XCTestCase {
    private func temporaryPath() -> String {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent("cfb-hid-\(UUID().uuidString)")
        return directory.appendingPathComponent("hid-v1.bin").path
    }

    /// The Swift offsets must match the shim's C header exactly.
    func testLayoutMatchesShimHeader() throws {
        let header = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            .appendingPathComponent("bridge/hid_tunnel.h")
        let text = try String(contentsOf: header, encoding: .utf8)
        var defines: [String: Int] = [:]
        for line in text.split(separator: "\n") where line.hasPrefix("#define HID_") {
            let parts = line.split(separator: " ", omittingEmptySubsequences: true)
            guard parts.count >= 3 else { continue }
            let literal = parts[2].replacingOccurrences(of: "u", with: "")
            defines[String(parts[1])] = literal.hasPrefix("0x") ? Int(literal.dropFirst(2), radix: 16) : Int(literal)
        }
        XCTAssertEqual(defines["HID_SIZE"], HIDTunnel.size)
        XCTAssertEqual(defines["HID_MAGIC"].map(UInt32.init), HIDTunnel.magic)
        XCTAssertEqual(defines["HID_VERSION"].map(UInt32.init), HIDTunnel.version)
        XCTAssertEqual(defines["HID_APP_HEARTBEAT"], HIDTunnel.appHeartbeat)
        XCTAssertEqual(defines["HID_APP_FLAGS"], HIDTunnel.appFlags)
        XCTAssertEqual(defines["HID_APP_VIDPID"], HIDTunnel.appVidPid)
        XCTAssertEqual(defines["HID_DLL_HEARTBEAT"], HIDTunnel.dllHeartbeat)
        XCTAssertEqual(defines["HID_DLL_PID"], HIDTunnel.dllPid)
        XCTAssertEqual(defines["HID_DLL_FLAGS"], HIDTunnel.dllFlags)
        XCTAssertEqual(defines["HID_SLOT"], HIDTunnel.slot)
        XCTAssertEqual(defines["HID_REPORT_MAX"], HIDTunnel.reportMax)
        XCTAssertEqual(defines["HID_OUT_RING"], HIDTunnel.outRing)
        XCTAssertEqual(defines["HID_OUT_SLOTS"], HIDTunnel.outSlots)
        XCTAssertEqual(defines["HID_IN_RING"], HIDTunnel.inRing)
        XCTAssertEqual(defines["HID_IN_SLOTS"], HIDTunnel.inSlots)
        XCTAssertEqual(defines["HID_STALE_MS"].map(UInt64.init), HIDTunnel.staleMilliseconds)
        XCTAssertEqual(HIDTunnel.Collection.allCases.count, 4)
    }

    func testRingsRoundTripAndStartEmpty() throws {
        let path = temporaryPath()
        let tunnel = try HIDTunnel(path: path)
        tunnel.heartbeat(present: true, unixMilliseconds: 5000)
        // Map the same file as the shim would and write two reports into the out ring.
        let fd = open(path, O_RDWR)
        defer { close(fd) }
        let raw = try XCTUnwrap(mmap(nil, HIDTunnel.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0))
        defer { munmap(raw, HIDTunnel.size) }
        XCTAssertEqual(raw.load(fromByteOffset: 0, as: UInt32.self), HIDTunnel.magic)
        XCTAssertEqual(raw.load(fromByteOffset: HIDTunnel.appFlags, as: UInt32.self), 1)
        XCTAssertEqual(raw.load(fromByteOffset: HIDTunnel.appHeartbeat, as: UInt64.self), 5000)
        func shimSend(_ index: UInt32, _ collection: UInt32, _ bytes: [UInt8]) {
            let slot = HIDTunnel.outRing + 8 + Int(index) * HIDTunnel.slot
            raw.storeBytes(of: UInt32(bytes.count), toByteOffset: slot, as: UInt32.self)
            raw.storeBytes(of: collection, toByteOffset: slot + 4, as: UInt32.self)
            for (i, b) in bytes.enumerated() { raw.storeBytes(of: b, toByteOffset: slot + 8 + i, as: UInt8.self) }
            raw.storeBytes(of: index + 1, toByteOffset: HIDTunnel.outRing, as: UInt32.self)
        }
        shimSend(0, 3, [0x01, 0x00, 0x7e])
        shimSend(1, 0, [0x00, 0xf8, 0x0a])
        XCTAssertEqual(tunnel.drain(), [HIDTunnel.Report(collection: .trueForce, bytes: [0x01, 0x00, 0x7e]),
                                        HIDTunnel.Report(collection: .joystick, bytes: [0x00, 0xf8, 0x0a])])
        XCTAssertTrue(tunnel.drain().isEmpty)
        // Input reports land in the collection's own ring.
        XCTAssertTrue(tunnel.deliver(HIDTunnel.Report(collection: .trueForce, bytes: [0x01, 0xaa])))
        XCTAssertFalse(tunnel.deliver(HIDTunnel.Report(collection: .trueForce, bytes: [])))
        XCTAssertFalse(tunnel.deliver(HIDTunnel.Report(collection: .trueForce, bytes: Array(repeating: 0, count: 65))))
        let ring = HIDTunnel.inRing + 3 * HIDTunnel.inStride
        XCTAssertEqual(raw.load(fromByteOffset: ring, as: UInt32.self), 1)
        XCTAssertEqual(raw.load(fromByteOffset: ring + 8, as: UInt32.self), 2)
        XCTAssertEqual(raw.load(fromByteOffset: ring + 16 + 1, as: UInt8.self), 0xaa)
        // The shim's heartbeat and open flag mark it active only while fresh.
        raw.storeBytes(of: UInt64(9000), toByteOffset: HIDTunnel.dllHeartbeat, as: UInt64.self)
        raw.storeBytes(of: UInt32(77), toByteOffset: HIDTunnel.dllPid, as: UInt32.self)
        raw.storeBytes(of: UInt32(1), toByteOffset: HIDTunnel.dllFlags, as: UInt32.self)
        XCTAssertEqual(tunnel.shimActive(unixMilliseconds: 9500).active, true)
        XCTAssertEqual(tunnel.shimActive(unixMilliseconds: 9500).pid, 77)
        XCTAssertEqual(tunnel.shimActive(unixMilliseconds: 10_001).active, false)
        // A reopened tunnel discards anything still queued from before.
        shimSend(2, 3, [0x01, 0x04])
        let reopened = try HIDTunnel(path: path)
        XCTAssertTrue(reopened.drain().isEmpty)
        XCTAssertEqual(raw.load(fromByteOffset: ring + 4, as: UInt32.self), 1)
    }
}
