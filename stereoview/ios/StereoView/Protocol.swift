// StereoView wire protocol v2: Swift side of ../../common/sv_protocol.h (the reference). Little-endian, 12-byte header.
import Foundation

enum SV {
    static let magic: UInt32 = 0x3157_5653 // "SVW1"
    static let version: UInt16 = 2
    static let defaultPort: UInt16 = 41750
    static let bonjourType = "_stereoview._tcp"
    enum Msg: UInt16 {
        case hello = 1, pose = 2, shown = 3, keyreq = 4, pointer = 5, key = 6
        case config = 16, frame = 17, mode = 18
        case auth1 = 32, auth2 = 33, auth3 = 34, auth4 = 35, sealed = 36
    }
    static let codecH264: UInt32 = 0x3163_7661, codecHEVC: UInt32 = 0x3163_7668
    static let layoutSBS: UInt32 = 0, layoutMono: UInt32 = 1
    static let frameKey: UInt32 = 1
    // content modes (sv_mode)
    static let modeAuto: UInt32 = 0, modeHeadsetStereo: UInt32 = 1, modeHeadsetScreen: UInt32 = 2, modeScreen: UInt32 = 3
    static let modeFlagInput: UInt32 = 1
    static let helloTouch: UInt32 = 1, helloKeyboard: UInt32 = 2, helloNetwork: UInt32 = 4
    // pointer kinds
    static let ptrMove: UInt32 = 0, ptrDown: UInt32 = 1, ptrDrag: UInt32 = 2, ptrUp: UInt32 = 3, ptrScroll: UInt32 = 4
    static let keyShift: UInt32 = 1, keyCtrl: UInt32 = 2, keyAlt: UInt32 = 4, keyCmd: UInt32 = 8, keyCaps: UInt32 = 16
}

struct ByteWriter {
    var data = Data()
    mutating func u16(_ v: UInt16) { withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) } }
    mutating func u32(_ v: UInt32) { withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) } }
    mutating func u64(_ v: UInt64) { withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) } }
    mutating func f32(_ v: Float) { u32(v.bitPattern) }
    mutating func bytes(_ b: [UInt8]) { data.append(contentsOf: b) }
    mutating func bytes(_ d: Data) { data.append(d) }
    /// a NUL-padded fixed-size UTF-8 string
    mutating func name(_ s: String, _ n: Int) {
        var b = Array(s.utf8.prefix(n - 1))
        b += [UInt8](repeating: 0, count: n - b.count)
        bytes(b)
    }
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
    mutating func name(_ n: Int) -> String {
        let d = take(n)
        return String(decoding: d.prefix { $0 != 0 }, as: UTF8.self)
    }
}

func svHeader(_ type: UInt16, _ length: Int) -> Data {
    var w = ByteWriter()
    w.u32(SV.magic); w.u16(SV.version); w.u16(type); w.u32(UInt32(length))
    return w.data
}

func svMessage(_ type: SV.Msg, _ payload: Data) -> Data { svHeader(type.rawValue, payload.count) + payload }

func svNowUs() -> UInt64 { clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000 }

func hexString(_ d: Data) -> String { d.map { String(format: "%02x", $0) }.joined() }

struct FrameMeta {
    var frameNo: UInt32 = 0
    var flags: UInt32 = 0
    var macTimeUs: UInt64 = 0
    var poseTimeUs: UInt64 = 0
    var poseQ = SIMD4<Float>(0, 0, 0, 1) // kept per frame for a later timewarp
    var receivedUs: UInt64 = 0
    var decodedUs: UInt64 = 0
}
