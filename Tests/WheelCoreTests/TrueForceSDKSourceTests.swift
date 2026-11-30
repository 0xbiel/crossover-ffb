import XCTest
@testable import WheelCore

/// Synthetic depots and PE files laid out like Logitech's (no Logitech bytes in the repository).
final class TrueForceSDKSourceTests: XCTestCase {
    static func le32(_ v: Int) -> [UInt8] { [UInt8(v & 0xff), UInt8(v >> 8 & 0xff), UInt8(v >> 16 & 0xff), UInt8(v >> 24 & 0xff)] }
    static func le16(_ v: Int) -> [UInt8] { [UInt8(v & 0xff), UInt8(v >> 8 & 0xff)] }

    /// A PE32+ with one .rsrc section holding `blobs` as RCDATA resources 1…n.
    static func installer(_ blobs: [Data]) -> Data {
        var pe = [UInt8](repeating: 0, count: 0x200)
        pe[0] = 0x4d; pe[1] = 0x5a; pe[0x3c] = 0x40
        func put(_ at: Int, _ bytes: [UInt8]) { for (i, b) in bytes.enumerated() { pe[at + i] = b } }
        put(0x40, Array("PE\0\0".utf8)); put(0x44, le16(0x8664)); put(0x46, le16(1)); put(0x54, le16(240)); put(0x56, le16(0x22))
        put(0x58, le16(0x20b))
        // Resource tree: root -> type 10 -> one name per blob -> language -> data entry.
        let n = blobs.count
        var tree: [UInt8] = []
        func directory(_ entries: [(id: Int, target: Int)]) -> [UInt8] {
            [UInt8](repeating: 0, count: 12) + le16(0) + le16(entries.count) + entries.flatMap { le32($0.id) + le32($0.target) }
        }
        let rootSize = 16 + 8, typeSize = 16 + 8 * n, langSize = 16 + 8
        let typeAt = rootSize, langAt = typeAt + typeSize, dataAt = langAt + langSize * n, blobAt = dataAt + 16 * n
        tree += directory([(10, 0x8000_0000 | typeAt)])
        tree += directory((0..<n).map { ($0 + 1, 0x8000_0000 | (langAt + langSize * $0)) })
        for i in 0..<n { tree += directory([(0x409, dataAt + 16 * i)]) }
        var offsets: [Int] = [], at = blobAt
        for blob in blobs { offsets.append(at); at += blob.count }
        for i in 0..<n { tree += le32(0x1000 + offsets[i]) + le32(blobs[i].count) + le32(0) + le32(0) }
        for blob in blobs { tree += [UInt8](blob) }
        put(0x58 + 112 + 16, le32(0x1000) + le32(tree.count)) // data directory 2: resources
        put(0x148, Array(".rsrc\0\0\0".utf8) + le32(tree.count) + le32(0x1000) + le32(tree.count) + le32(0x200))
        return Data(pe + tree)
    }

    static func depot(_ files: [(String, Data)]) -> Data {
        let header = Data(("{\"files\": [" + files.map { "{\"name\": \"\($0.0)\", \"mode\": 33206}" }.joined(separator: ", ") + "]}").utf8)
        var data = Data([0x10, 0x01, 0x17, 0x20] + le32(header.count)) + header
        for (_, contents) in files { data += Data(le32(contents.count)) + contents }
        return data
    }

    func testDepotFilesAndInstallerResources() throws {
        let other = InstallerTests.pe32() + Data("not the sdk".utf8)
        let installer = Self.installer([other, TrueForceInstallTests.sdk()])
        let files = try TrueForceSDKSource.files(inDepot: Self.depot([("manifest.json", Data("{}".utf8)), ("trueforce_manager.exe", installer)]))
        XCTAssertEqual(files["manifest.json"], Data("{}".utf8))
        XCTAssertEqual(files["trueforce_manager.exe"], installer)
        let blobs = PEResources.blobs(in: installer)
        XCTAssertEqual(blobs, [other, TrueForceInstallTests.sdk()])
        XCTAssertEqual(blobs.filter(BridgeInstaller.isTrueForceSDK), [TrueForceInstallTests.sdk()])
    }

    func testRejectsAnythingButLogitechsDepot() {
        let depot = Self.depot([("trueforce_manager.exe", Self.installer([TrueForceInstallTests.sdk()]))])
        // Right layout, wrong bytes: only the pinned depot from Logitech's manifest is accepted.
        XCTAssertThrowsError(try TrueForceSDKSource.sdk(fromDepot: depot)) { XCTAssertEqual($0 as? TrueForceSDKSource.Failure, .unexpectedDownload) }
        for bad in [Data(), Data("PK\u{3}\u{4}".utf8), Data([0x10, 0x01, 0x17, 0x20, 0xff, 0xff, 0, 0]), depot.dropLast(1)] {
            XCTAssertThrowsError(try TrueForceSDKSource.files(inDepot: bad))
        }
        XCTAssertEqual(PEResources.blobs(in: Data("MZ".utf8) + Data(count: 100)), [])
        XCTAssertEqual(PEResources.blobs(in: InstallerTests.pe64()), [])
    }
}
