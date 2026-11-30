import CryptoKit
import Foundation

/// Gets Logitech's TRUEFORCE SDK from Logitech, without G HUB or Wine. G HUB's update server
/// serves the SDK on its own as the small `trueforce_sdk` depot: Logitech's installer,
/// `trueforce_manager.exe`, which carries the signed SDK DLLs uncompressed as resources. The app
/// downloads that depot onto the user's Mac and takes the 64-bit DLL out; crossover-ffb itself
/// never ships or hosts Logitech's file.
public enum TrueForceSDKSource {
    /// The depot as listed in G HUB build 894862 (SDK 1.3.12), the version tested in ACC.
    public static let depotURL = URL(string: "https://updates.ghub.logitechg.com/depots/36a78699-c8c5-4d1c-9789-aecca4044216/trueforce_sdk.depot")!
    /// SHA-256 of that depot, from the same build's signed manifest. Anything else is rejected.
    public static let depotSHA256 = "4c2048a2e5dcb56b608021057e363b1b3ec9eb0b9835b2dbb50d61668e1489e7"
    public static let version = "1.3.12"
    /// Its size in bytes, from the same manifest; progress is measured against it.
    public static let depotSize = 2_236_040

    /// Fetches the depot, reporting 0…1 as bytes arrive (on a background queue).
    public static func download(progress: @escaping @Sendable (Double) -> Void) async throws -> Data {
        let receiver = Receiver(progress: progress)
        let session = URLSession(configuration: .ephemeral, delegate: receiver, delegateQueue: nil)
        defer { session.finishTasksAndInvalidate() }
        return try await withCheckedThrowingContinuation { continuation in
            receiver.continuation = continuation
            session.dataTask(with: depotURL).resume()
        }
    }

    private final class Receiver: NSObject, URLSessionDataDelegate, @unchecked Sendable {
        let progress: @Sendable (Double) -> Void
        var continuation: CheckedContinuation<Data, Error>?
        var data = Data(), ok = false
        init(progress: @escaping @Sendable (Double) -> Void) { self.progress = progress }
        func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive response: URLResponse,
                        completionHandler: @escaping (URLSession.ResponseDisposition) -> Void) {
            ok = (response as? HTTPURLResponse)?.statusCode == 200
            completionHandler(ok ? .allow : .cancel)
        }
        func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive chunk: Data) {
            data += chunk
            guard data.count <= depotSize else { dataTask.cancel(); return } // not the expected file
            progress(Double(data.count) / Double(depotSize))
        }
        func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
            if ok, data.count <= depotSize, error == nil { continuation?.resume(returning: data) }
            else if let error, ok, data.count <= depotSize { continuation?.resume(throwing: error) }
            else { continuation?.resume(throwing: Failure.unexpectedDownload) }
            continuation = nil
        }
    }

    public enum Failure: Error, LocalizedError, Equatable {
        case unexpectedDownload, malformedDepot, noInstaller, noSDK
        public var errorDescription: String? {
            switch self {
            case .unexpectedDownload: "Logitech's server returned a different file than expected. Try again later, or choose the DLL yourself."
            case .malformedDepot: "Logitech's TRUEFORCE package could not be read."
            case .noInstaller: "Logitech's TRUEFORCE package has no installer in it."
            case .noSDK: "Logitech's TRUEFORCE installer has no 64-bit SDK in it."
            }
        }
    }

    public static func sha256(_ data: Data) -> String { SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined() }

    /// The 64-bit SDK DLL from a downloaded depot, after checking the depot's hash.
    public static func sdk(fromDepot depot: Data) throws -> Data {
        guard sha256(depot) == depotSHA256 else { throw Failure.unexpectedDownload }
        guard let installer = try files(inDepot: depot)["trueforce_manager.exe"] else { throw Failure.noInstaller }
        guard let sdk = PEResources.blobs(in: installer).first(where: BridgeInstaller.isTrueForceSDK) else { throw Failure.noSDK }
        return sdk
    }

    /// G HUB depot container: magic `10 01 17 20`, a little-endian u32 length and a JSON header
    /// `{"files": [{"name": …}, …]}`, then each file in that order as a u32 length and its bytes.
    public static func files(inDepot data: Data) throws -> [String: Data] {
        let bytes = [UInt8](data)
        guard bytes.count >= 8, bytes[0..<4] == [0x10, 0x01, 0x17, 0x20] else { throw Failure.malformedDepot }
        func u32(_ at: Int) -> Int? { at + 4 <= bytes.count ? Int(bytes[at]) | Int(bytes[at + 1]) << 8 | Int(bytes[at + 2]) << 16 | Int(bytes[at + 3]) << 24 : nil }
        guard let headerLength = u32(4), 8 + headerLength <= bytes.count else { throw Failure.malformedDepot }
        struct Header: Decodable { struct File: Decodable { var name: String }; var files: [File] }
        guard let header = try? JSONDecoder().decode(Header.self, from: Data(bytes[8..<8 + headerLength])) else { throw Failure.malformedDepot }
        var files: [String: Data] = [:], at = 8 + headerLength
        for file in header.files {
            guard let length = u32(at), at + 4 + length <= bytes.count else { throw Failure.malformedDepot }
            files[file.name] = Data(bytes[at + 4..<at + 4 + length])
            at += 4 + length
        }
        return files
    }
}

/// Reads the resource data of a PE file (Windows .exe or .dll) without running it.
public enum PEResources {
    /// Every leaf of the resource tree, in file order.
    public static func blobs(in data: Data) -> [Data] {
        let b = [UInt8](data)
        func u16(_ at: Int) -> Int? { at >= 0 && at + 2 <= b.count ? Int(b[at]) | Int(b[at + 1]) << 8 : nil }
        func u32(_ at: Int) -> Int? { at >= 0 && at + 4 <= b.count ? Int(b[at]) | Int(b[at + 1]) << 8 | Int(b[at + 2]) << 16 | Int(b[at + 3]) << 24 : nil }
        guard b.count >= 0x40, b[0] == 0x4d, b[1] == 0x5a, let pe = u32(0x3c), u32(pe) == 0x4550,
              let sectionCount = u16(pe + 6), let optionalSize = u16(pe + 20), let magic = u16(pe + 24) else { return [] }
        let optional = pe + 24
        let directories = optional + (magic == 0x20b ? 112 : 96)
        guard directories + 3 * 8 <= optional + optionalSize, let resourceRVA = u32(directories + 2 * 8), resourceRVA != 0 else { return [] }
        // Section table: map RVAs to file offsets.
        var sections: [(rva: Int, size: Int, raw: Int)] = []
        for i in 0..<sectionCount {
            let s = optional + optionalSize + 40 * i
            guard let virtualSize = u32(s + 8), let rva = u32(s + 12), let rawSize = u32(s + 16), let raw = u32(s + 20) else { return [] }
            sections.append((rva, max(virtualSize, rawSize), raw))
        }
        func offset(_ rva: Int) -> Int? { sections.first { rva >= $0.rva && rva < $0.rva + $0.size }.map { rva - $0.rva + $0.raw } }
        guard let root = offset(resourceRVA) else { return [] }
        var blobs: [Data] = [], visited = Set<Int>()
        func walk(_ directory: Int, depth: Int) {
            guard depth < 4, visited.insert(directory).inserted, let named = u16(root + directory + 12), let ids = u16(root + directory + 14) else { return }
            for i in 0..<(named + ids) {
                guard let target = u32(root + directory + 16 + 8 * i + 4) else { return }
                if target & 0x8000_0000 != 0 {
                    walk(target & 0x7fff_ffff, depth: depth + 1)
                } else if let rva = u32(root + target), let size = u32(root + target + 4), let start = offset(rva), start + size <= b.count {
                    blobs.append(Data(b[start..<start + size]))
                }
            }
        }
        walk(0, depth: 0)
        return blobs
    }
}
