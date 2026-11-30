import Foundation

/// Native TRUEFORCE: Logitech's own SDK inside the game. Games check that the registered SDK
/// is signed by Logitech, so the real DLL is registered; the dinput8 bridge attaches the
/// cfb_trueforce shim when the game loads it, and the shim sends its HID traffic to the app.
/// Installed per Wine prefix next to the dinput8 bridge, with the same backup rules: the previous
/// SDK registration is kept and restored, and nothing is removed while another installed game in
/// the prefix still uses it.
public extension BridgeInstaller {
    /// Games find the SDK through this CLSID's default value (the DLL path).
    static let trueForceCLSID = "{e8dfb59f-141f-40e4-8dd4-5526ead25a4c}"
    static let trueForceSection = "Software\\\\Classes\\\\CLSID\\\\" + trueForceCLSID
    static let trueForceFolder = "Program Files/crossover-ffb/TRUEFORCE"
    static let trueForceRegistryPath = "C:\\\\Program Files\\\\crossover-ffb\\\\TRUEFORCE\\\\trueforce_sdk_x64.dll"
    static let sdkName = "trueforce_sdk_x64.dll", shimName = "cfb_trueforce_x64.dll"

    enum SDKImportFailure: Error, LocalizedError {
        case notSDK
        public var errorDescription: String? {
            "That file is not Logitech's 64-bit TRUEFORCE SDK (trueforce_sdk_x64.dll from Windows G HUB, in C:\\Program Files\\Logi\\Trueforce\\<version>)."
        }
    }

    /// Where the imported SDK lives; one copy serves every game.
    var importedSDK: URL { stateDirectory.appendingPathComponent("TRUEFORCE").appendingPathComponent(Self.sdkName) }
    var hasTrueForceSDK: Bool { FileManager.default.fileExists(atPath: importedSDK.path) && !trueForceShim.isEmpty }

    /// Checks the file without running it: a 64-bit PE exporting the TRUEFORCE entry points,
    /// and not our own shim.
    static func isTrueForceSDK(_ data: Data) -> Bool {
        guard PE.architecture(of: data) == .x64 else { return false }
        let required = ["logiWheelOpenByDirectInputA", "logiTrueForceSupported", "logiTrueForceSetTorqueKF", "dllOpen"]
        return required.allSatisfy { data.range(of: Data(($0 + "\0").utf8)) != nil } && data.range(of: Data("cfb-trueforce-v".utf8)) == nil
    }

    func importTrueForceSDK(from url: URL) throws {
        try storeTrueForceSDK(try wrap { try Data(contentsOf: url) })
    }

    func storeTrueForceSDK(_ data: Data) throws {
        guard Self.isTrueForceSDK(data) else { throw SDKImportFailure.notSDK }
        try wrap {
            try FileManager.default.createDirectory(at: importedSDK.deletingLastPathComponent(), withIntermediateDirectories: true)
            try Self.atomicWrite(data, to: importedSDK)
        }
    }

    /// Downloads Logitech's TRUEFORCE package from Logitech's update server and stores the SDK
    /// from it (TrueForceSDKSource). Installed 64-bit games then show as needing an update.
    /// `progress` gets 0…1 as bytes arrive, on a background queue.
    func downloadTrueForceSDK(progress: @escaping @Sendable (Double) -> Void = { _ in }) async throws {
        let depot = try await TrueForceSDKSource.download(progress: progress)
        try storeTrueForceSDK(try TrueForceSDKSource.sdk(fromDepot: depot))
    }

    func trueForceFolder(_ game: GameEntry) -> URL { game.prefix.url.appendingPathComponent("drive_c").appendingPathComponent(Self.trueForceFolder) }
    func systemRegistryURL(_ game: GameEntry) -> URL { game.prefix.url.appendingPathComponent("system.reg") }

    /// Native TRUEFORCE is installed and current for this game's prefix.
    func trueForceInstalled(_ game: GameEntry) -> Bool {
        let folder = trueForceFolder(game)
        guard let shim = try? Data(contentsOf: folder.appendingPathComponent(Self.shimName)), shim == Self.patch(trueForceShim, uid: uid),
              let sdk = try? Data(contentsOf: folder.appendingPathComponent(Self.sdkName)), sdk == (try? Data(contentsOf: importedSDK)),
              let registry = try? String(contentsOf: systemRegistryURL(game), encoding: .utf8) else { return false }
        return UserRegistry(registry).value(section: Self.trueForceSection, name: "@") == Self.trueForceRegistryPath
    }

    /// Called by install for 64-bit games once the SDK is imported. The caller holds the
    /// prefix-not-running check.
    internal func installTrueForce(_ game: GameEntry, record: inout Record) throws {
        let sdk = try wrap { try Data(contentsOf: importedSDK) }
        let folder = trueForceFolder(game)
        try wrap {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            try Self.atomicWrite(sdk, to: folder.appendingPathComponent(Self.sdkName))
            try Self.atomicWrite(Self.patch(trueForceShim, uid: uid), to: folder.appendingPathComponent(Self.shimName))
        }
        let reg = systemRegistryURL(game)
        let before = try wrap { try String(contentsOf: reg, encoding: .utf8) }
        var registry = UserRegistry(before)
        let previous = registry.value(section: Self.trueForceSection, name: "@")
        if record.previousSDKRegistration == nil, let previous, !previous.contains("crossover-ffb") { record.previousSDKRegistration = previous }
        registry.set(section: Self.trueForceSection, name: "@", value: Self.trueForceRegistryPath)
        if registry.text != before {
            try saveRegistryBackup(before, game: game, kind: "system")
            try wrap { try Self.atomicWrite(Data(registry.text.utf8), to: reg) }
        }
        record.trueForce = true
    }

    /// Called by uninstall. Leaves everything in place while another installed game in the same
    /// prefix still has native TRUEFORCE.
    internal func uninstallTrueForce(_ game: GameEntry, record: Record, others: [Record]) throws {
        guard record.trueForce == true, !others.contains(where: { $0.prefix == record.prefix && $0.trueForce == true }) else { return }
        let reg = systemRegistryURL(game)
        if let before = try? String(contentsOf: reg, encoding: .utf8) {
            var registry = UserRegistry(before)
            if let previous = record.previousSDKRegistration {
                registry.set(section: Self.trueForceSection, name: "@", value: previous)
            } else if registry.value(section: Self.trueForceSection, name: "@")?.contains("crossover-ffb") == true {
                registry.remove(section: Self.trueForceSection, name: "@")
            }
            if registry.text != before {
                try saveRegistryBackup(before, game: game, kind: "system")
                try wrap { try Self.atomicWrite(Data(registry.text.utf8), to: reg) }
            }
        }
        let fm = FileManager.default, folder = trueForceFolder(game)
        for name in [Self.shimName, Self.sdkName] where fm.fileExists(atPath: folder.appendingPathComponent(name).path) {
            try wrap { try fm.removeItem(at: folder.appendingPathComponent(name)) }
        }
        // Folders only go if nothing else was put in them.
        for dir in [folder, folder.deletingLastPathComponent()] where (try? fm.contentsOfDirectory(atPath: dir.path))?.isEmpty == true {
            try? fm.removeItem(at: dir)
        }
    }
}
