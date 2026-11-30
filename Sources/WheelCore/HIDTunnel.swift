import CBridgeAtomics
import Foundation

/// The app's side of bridge/hid_tunnel.h: the TRUEFORCE shim inside Wine sends the Logitech
/// SDK's HID reports here, and the app returns the wheel's input reports. Only the app
/// writes the physical wheel.
public final class HIDTunnel: @unchecked Sendable {
    public enum Collection: UInt32, CaseIterable, Sendable { case joystick, hidppShort, hidppLong, trueForce }
    public struct Report: Equatable, Sendable {
        public var collection: Collection
        public var bytes: [UInt8] // report ID first, as on Windows
        public init(collection: Collection, bytes: [UInt8]) { self.collection = collection; self.bytes = bytes }
    }
    public enum Failure: Error { case unsafeDirectory, unsafeFile, system(Int32) }

    public static let size = 65536, magic: UInt32 = 0x4842_4643, version: UInt32 = 1 // "CFBH"
    static let appHeartbeat = 16, appFlags = 24, appVidPid = 28, dllHeartbeat = 32, dllPid = 40, dllFlags = 44
    static let slot = 72, reportMax = 64, outRing = 256, outSlots = 256, inRing = 20480, inSlots = 128
    static var inStride: Int { 8 + inSlots * slot }
    public static let staleMilliseconds: UInt64 = 1000
    public static var defaultPath: String { "/tmp/crossover-ffb-\(getuid())/hid-v1.bin" }

    private let base: UnsafeMutableRawPointer

    public init(path: String = HIDTunnel.defaultPath) throws {
        let directory = (path as NSString).deletingLastPathComponent
        if mkdir(directory, 0o700) != 0 && errno != EEXIST { throw Failure.system(errno) }
        var info = stat()
        guard lstat(directory, &info) == 0, info.st_uid == getuid(), (info.st_mode & S_IFMT) == S_IFDIR else { throw Failure.unsafeDirectory }
        chmod(directory, 0o700)
        let fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0o600)
        guard fd >= 0 else { throw Failure.system(errno) }
        defer { close(fd) }
        guard fstat(fd, &info) == 0, info.st_uid == getuid(), (info.st_mode & S_IFMT) == S_IFREG else { throw Failure.unsafeFile }
        if info.st_size != Self.size, ftruncate(fd, off_t(Self.size)) != 0 { throw Failure.system(errno) }
        guard let mapped = mmap(nil, Self.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), mapped != MAP_FAILED else { throw Failure.system(errno) }
        base = mapped
        // Start empty: reports left from an earlier session must never reach the wheel.
        for ring in [Self.outRing] + Collection.allCases.map({ Self.inRing + Int($0.rawValue) * Self.inStride }) {
            let head = cfb_load32_acquire(base + ring)
            cfb_store32_release(base + ring + 4, head)
        }
        cfb_store32_relaxed(base + 4, Self.version)
        cfb_store32_relaxed(base + 8, UInt32(Self.size))
        cfb_store32_release(base, Self.magic)
    }
    deinit {
        cfb_store32_release(base + Self.appFlags, 0)
        munmap(base, Self.size)
    }

    /// Offers the wheel to the shim while `present`; call at least every few hundred ms.
    public func heartbeat(present: Bool, vidPid: UInt32 = 0xc266_046d, unixMilliseconds: UInt64 = SharedBridge.nowMilliseconds()) {
        cfb_store32_relaxed(base + Self.appVidPid, vidPid)
        cfb_store64_relaxed(base + Self.appHeartbeat, unixMilliseconds)
        cfb_store32_release(base + Self.appFlags, present ? 1 : 0)
    }

    /// The shim is alive and has a virtual device open.
    public func shimActive(unixMilliseconds: UInt64 = SharedBridge.nowMilliseconds()) -> (active: Bool, pid: UInt32) {
        let beat = cfb_load64_acquire(base + Self.dllHeartbeat)
        let fresh = beat + Self.staleMilliseconds >= unixMilliseconds && beat <= unixMilliseconds + 2000
        return (fresh && cfb_load32_acquire(base + Self.dllFlags) & 1 != 0, cfb_load32_acquire(base + Self.dllPid))
    }

    /// Reports the SDK sent since the last call, oldest first.
    public func drain(limit: Int = 256) -> [Report] {
        let ring = base + Self.outRing
        var tail = cfb_load32_acquire(ring + 4)
        let head = cfb_load32_acquire(ring)
        var out: [Report] = []
        while tail != head && out.count < limit {
            let slot = ring + 8 + Int(tail % UInt32(Self.outSlots)) * Self.slot
            let length = min(Int(cfb_load32_acquire(slot)), Self.reportMax)
            if let collection = Collection(rawValue: cfb_load32_acquire(slot + 4)) {
                out.append(Report(collection: collection, bytes: Array(UnsafeRawBufferPointer(start: slot + 8, count: length))))
            }
            tail &+= 1
        }
        cfb_store32_release(ring + 4, tail)
        return out
    }

    /// Queues an input report for the shim; drops the oldest when the shim falls behind.
    @discardableResult
    public func deliver(_ report: Report) -> Bool {
        guard !report.bytes.isEmpty, report.bytes.count <= Self.reportMax else { return false }
        let ring = base + Self.inRing + Int(report.collection.rawValue) * Self.inStride
        let head = cfb_load32_acquire(ring)
        let slot = ring + 8 + Int(head % UInt32(Self.inSlots)) * Self.slot
        cfb_store32_relaxed(slot, UInt32(report.bytes.count))
        cfb_store32_relaxed(slot + 4, report.collection.rawValue)
        report.bytes.withUnsafeBytes { (slot + 8).copyMemory(from: $0.baseAddress!, byteCount: report.bytes.count) }
        cfb_store32_release(ring, head &+ 1)
        return true
    }
}
