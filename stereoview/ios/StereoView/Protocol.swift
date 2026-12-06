// StereoView wire protocol v1: Swift side of ../../common/sv_protocol.h (the reference). Little-endian, 12-byte header.
import Foundation

enum SV {
    static let magic: UInt32 = 0x3157_5653 // "SVW1"
    static let version: UInt16 = 1
    static let defaultPort: UInt16 = 41750
    enum Msg: UInt16 { case hello = 1, pose = 2, shown = 3, keyreq = 4, config = 16, frame = 17 }
    static let codecH264: UInt32 = 0x3163_7661, codecHEVC: UInt32 = 0x3163_7668
    static let layoutSBS: UInt32 = 0, layoutMono: UInt32 = 1
    static let frameKey: UInt32 = 1
}

struct ByteWriter {
    var data = Data()
    mutating func u16(_ v: UInt16) { withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) } }
    mutating func u32(_ v: UInt32) { withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) } }
    mutating func u64(_ v: UInt64) { withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) } }
    mutating func f32(_ v: Float) { u32(v.bitPattern) }
    mutating func bytes(_ b: [UInt8]) { data.append(contentsOf: b) }
}

struct ByteReader {
    let data: Data
    var pos: Int
    init(_ d: Data) { data = d; pos = d.startIndex }
    var remaining: Int { data.endIndex - pos }
    mutating func u32() -> UInt32 {
        var v: UInt32 = 0
        for i in 0..<4 { v |= UInt32(data[pos + i]) << (8 * UInt32(i)) }
        pos += 4
        return v
    }
    mutating func u64() -> UInt64 { UInt64(u32()) | (UInt64(u32()) << 32) }
    mutating func f32() -> Float { Float(bitPattern: u32()) }
    mutating func take(_ n: Int) -> Data { let d = data.subdata(in: pos..<(pos + n)); pos += n; return d }
}

func svMessage(_ type: SV.Msg, _ payload: Data) -> Data {
    var w = ByteWriter()
    w.u32(SV.magic); w.u16(SV.version); w.u16(type.rawValue); w.u32(UInt32(payload.count))
    return w.data + payload
}

func svNowUs() -> UInt64 { clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000 }

struct FrameMeta {
    var frameNo: UInt32 = 0
    var flags: UInt32 = 0
    var macTimeUs: UInt64 = 0
    var poseTimeUs: UInt64 = 0
    var poseQ = SIMD4<Float>(0, 0, 0, 1) // kept per frame for a later timewarp
    var receivedUs: UInt64 = 0
    var decodedUs: UInt64 = 0
}
