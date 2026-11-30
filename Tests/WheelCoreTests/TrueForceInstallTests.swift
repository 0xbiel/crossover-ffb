import XCTest
@testable import WheelCore

final class TrueForceInstallTests: XCTestCase {
    var root: URL!
    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory.appendingPathComponent("cfb-trueforce-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    }
    override func tearDownWithError() throws { try? FileManager.default.removeItem(at: root) }

    static let system = "WINE REGISTRY Version 2\n;; All keys relative to \\\\Machine\n\n#arch=win64\n\n[Software\\\\Classes\\\\CLSID] 1700000000\n#time=1\n"
    static func sdk() -> Data { InstallerTests.pe64() + Data("dllOpen\0logiWheelOpenByDirectInputA\0logiTrueForceSupported\0logiTrueForceSetTorqueKF\0".utf8) }
    static func shim() -> Data { InstallerTests.pe64() + Data("cfb-trueforce-v1 CFBUID=0".utf8) + Data(count: 24) }

    func makeGame(_ name: String = "Game", folder: String = "Game", system: String = TrueForceInstallTests.system) throws -> GameEntry {
        let pfx = root.appendingPathComponent("pfx"), dir = root.appendingPathComponent(folder)
        try FileManager.default.createDirectory(at: pfx.appendingPathComponent("drive_c"), withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        if !FileManager.default.fileExists(atPath: pfx.appendingPathComponent("user.reg").path) {
            try "WINE REGISTRY Version 2\n\n#arch=win64\n".write(to: pfx.appendingPathComponent("user.reg"), atomically: true, encoding: .utf8)
            try system.write(to: pfx.appendingPathComponent("system.reg"), atomically: true, encoding: .utf8)
        }
        try InstallerTests.pe64().write(to: dir.appendingPathComponent("\(name).exe"))
        return GameEntry(name: name, executable: dir.appendingPathComponent("\(name).exe"), prefix: WinePrefix(url: pfx, label: "test"), source: "test", known: false, telemetry: false)
    }
    func installer(withSDK: Bool = true) throws -> BridgeInstaller {
        var i = BridgeInstaller(payload: InstallerTests.bridgeDLL(), payload32: InstallerTests.bridgeDLL32(), trueForceShim: Self.shim(),
                                stateDirectory: root.appendingPathComponent("state"))
        i.uid = 501; i.wineTemp = root
        if withSDK {
            let file = root.appendingPathComponent("trueforce_sdk_x64.dll")
            try Self.sdk().write(to: file)
            try i.importTrueForceSDK(from: file)
        }
        return i
    }
    func system(_ game: GameEntry) throws -> String { try String(contentsOf: game.prefix.url.appendingPathComponent("system.reg"), encoding: .utf8) }

    func testImportAcceptsOnlyThe64BitSDK() throws {
        let i = try installer(withSDK: false)
        XCTAssertFalse(i.hasTrueForceSDK)
        for (name, data) in [("shim", Self.shim() + Self.sdk()), ("x86", InstallerTests.pe32() + Self.sdk().dropFirst(512)), ("other", InstallerTests.pe64())] {
            let file = root.appendingPathComponent(name)
            try data.write(to: file)
            XCTAssertThrowsError(try i.importTrueForceSDK(from: file), name)
        }
        XCTAssertFalse(i.hasTrueForceSDK)
        XCTAssertTrue(try installer().hasTrueForceSDK)
    }

    func testInstallRegistersShimAndUninstallRestoresPrevious() throws {
        let previous = "C:\\\\Program Files\\\\Logi\\\\Trueforce\\\\1_3_12\\\\trueforce_sdk_x64.dll"
        let game = try makeGame(system: Self.system + "\n[Software\\\\Classes\\\\CLSID\\\\{e8dfb59f-141f-40e4-8dd4-5526ead25a4c}] 1700000001\n#time=2\n@=\"\(previous)\"\n")
        let original = try system(game)
        let i = try installer()
        try i.install(game)
        let folder = game.prefix.url.appendingPathComponent("drive_c/Program Files/crossover-ffb/TRUEFORCE")
        XCTAssertEqual(try Data(contentsOf: folder.appendingPathComponent("trueforce_sdk_x64.dll")), Self.sdk())
        XCTAssertNotNil(try Data(contentsOf: folder.appendingPathComponent("cfb_trueforce_x64.dll")).range(of: Data("CFBUID=501".utf8)))
        XCTAssertTrue(try system(game).contains("@=\"C:\\\\Program Files\\\\crossover-ffb\\\\TRUEFORCE\\\\trueforce_sdk_x64.dll\""))
        XCTAssertTrue(i.trueForceInstalled(game))
        XCTAssertEqual(i.status(game), .installed)
        try i.install(game) // reinstall keeps the original registration recorded
        try i.uninstall(game)
        XCTAssertEqual(try system(game), original)
        XCTAssertFalse(FileManager.default.fileExists(atPath: folder.path))
        XCTAssertFalse(i.trueForceInstalled(game))
    }

    func testFreshPrefixGetsKeyRemovedAndSharedPrefixWaitsForLastGame() throws {
        let first = try makeGame("First", folder: "A"), second = try makeGame("Second", folder: "B")
        let original = try system(first)
        let i = try installer()
        try i.install(first)
        try i.install(second)
        try i.uninstall(first) // the second game still uses the prefix's SDK registration
        XCTAssertTrue(i.trueForceInstalled(second))
        try i.uninstall(second)
        XCTAssertFalse(try system(second).contains("e8dfb59f"))
        XCTAssertEqual(try system(second).trimmingCharacters(in: .whitespacesAndNewlines), original.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    func testNoSDKOr32BitGameLeavesTrueForceAlone() throws {
        let game = try makeGame()
        let original = try system(game)
        try installer(withSDK: false).install(game)
        XCTAssertEqual(try system(game), original)
        let win32 = try makeGame("Launcher", folder: "C")
        try InstallerTests.pe32().write(to: win32.executable)
        try installer().install(win32)
        XCTAssertEqual(try system(win32), original)
        XCTAssertEqual(try installer().status(win32), .installed) // 32-bit games never need the SDK
    }

    func testImportingTheSDKAsksInstalledGamesForAnUpdate() throws {
        let game = try makeGame()
        try installer(withSDK: false).install(game)
        XCTAssertEqual(try installer(withSDK: false).status(game), .installed)
        let withSDK = try installer()
        XCTAssertEqual(withSDK.status(game), .outdated)
        try withSDK.install(game)
        XCTAssertEqual(withSDK.status(game), .installed)
    }
}
