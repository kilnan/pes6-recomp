// Network links (Wi-Fi): the pairing handshake and sealed messages of ../../common/sv_protocol.h, phone side.
// X25519 (CryptoKit), HKDF-SHA256 and HMAC written out to match the Mac's C code byte for byte, AES-128-CTR
// (CommonCrypto). Pairings (Mac id -> 32-byte key) are kept in a file only this app reads.
import CommonCrypto
import CryptoKit
import Foundation

enum SVCrypto {
    static func sha256(_ d: Data) -> Data { Data(SHA256.hash(data: d)) }
    static func hmac(_ key: Data, _ d: Data) -> Data { Data(HMAC<SHA256>.authenticationCode(for: d, using: SymmetricKey(data: key))) }
    static func hkdf(salt: Data, ikm: Data, info: String, count: Int) -> Data {
        let prk = hmac(salt, ikm)
        var out = Data(), t = Data(), i: UInt8 = 1
        while out.count < count {
            t = hmac(prk, t + Data(info.utf8) + Data([i]))
            out += t
            i += 1
        }
        return out.prefix(count)
    }
    /// AES-128-CTR, initial counter block = n (8 bytes LE) || 8 zero bytes, incremented big-endian
    static func ctr(key: Data, n: UInt64, _ input: Data) -> Data {
        var iv = [UInt8](repeating: 0, count: 16)
        for i in 0..<8 { iv[i] = UInt8(truncatingIfNeeded: n >> (8 * UInt64(i))) }
        var ref: CCCryptorRef?
        let st = key.withUnsafeBytes { k in
            CCCryptorCreateWithMode(CCOperation(kCCEncrypt), CCMode(kCCModeCTR), CCAlgorithm(kCCAlgorithmAES), CCPadding(ccNoPadding), iv,
                                    k.baseAddress, 16, nil, 0, 0, CCModeOptions(kCCModeOptionCTR_BE), &ref)
        }
        guard st == kCCSuccess, let ref else { return Data(count: input.count) }
        defer { CCCryptorRelease(ref) }
        var out = Data(count: input.count)
        var moved = 0
        out.withUnsafeMutableBytes { o in
            input.withUnsafeBytes { i in _ = CCCryptorUpdate(ref, i.baseAddress, input.count, o.baseAddress, input.count, &moved) }
        }
        return out
    }
}

/// One direction of a sealed link.
struct SealDir {
    let enc: Data, mac: Data
    var n: UInt64 = 0
    private func tag(_ ct: Data) -> Data {
        var w = ByteWriter()
        w.u64(n)
        return SVCrypto.hmac(mac, w.data + ct).prefix(16)
    }
    mutating func seal(_ plain: Data) -> Data {
        let ct = SVCrypto.ctr(key: enc, n: n, plain)
        let t = tag(ct)
        n += 1
        return ct + t
    }
    mutating func open(_ p: Data) -> Data? {
        guard p.count >= 16 else { return nil }
        let ct = p.prefix(p.count - 16), t = p.suffix(16)
        guard constantTimeEqual(tag(ct), t) else { return nil }
        let plain = SVCrypto.ctr(key: enc, n: n, ct)
        n += 1
        return plain
    }
}

func constantTimeEqual(_ a: Data, _ b: Data) -> Bool {
    guard a.count == b.count else { return false }
    var d: UInt8 = 0
    for (x, y) in zip(a, b) { d |= x ^ y }
    return d == 0
}

final class SecureLink {
    var tx: SealDir, rx: SealDir // phone -> Mac, Mac -> phone
    init(okm: Data) {
        let o = [UInt8](okm)
        rx = SealDir(enc: Data(o[0..<16]), mac: Data(o[16..<48]))
        tx = SealDir(enc: Data(o[48..<64]), mac: Data(o[64..<96]))
    }
    /// a whole plain message (header + payload) -> the SEALED message to send
    func seal(_ message: Data) -> Data {
        let p = tx.seal(message)
        return svHeader(SV.Msg.sealed.rawValue, p.count) + p
    }
    /// a SEALED payload -> the inner message (header + payload), nil if forged
    func open(_ payload: Data) -> Data? { rx.open(payload) }
}

// ---- pairings ----------------------------------------------------------------------------------------------------------
final class Pairings {
    static let shared = Pairings()
    struct Entry: Codable { var id: String; var key: Data; var name: String }
    private let url: URL
    private(set) var entries: [Entry] = []
    let deviceId: Data

    private init() {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("StereoView-device")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        url = dir.appendingPathComponent("pairings.json")
        if let d = try? Data(contentsOf: url), let e = try? JSONDecoder().decode([Entry].self, from: d) { entries = e }
        if let id = UserDefaults.standard.data(forKey: "deviceId"), id.count == 16 {
            deviceId = id
        } else {
            var b = [UInt8](repeating: 0, count: 16)
            _ = SecRandomCopyBytes(kSecRandomDefault, 16, &b)
            deviceId = Data(b)
            UserDefaults.standard.set(deviceId, forKey: "deviceId")
        }
    }
    func key(for id: String) -> Data? { entries.first { $0.id == id }?.key }
    func add(id: String, key: Data, name: String) {
        entries.removeAll { $0.id == id }
        entries.append(Entry(id: id, key: key, name: name))
        save()
    }
    func removeAll() { entries = []; save() }
    private func save() {
        if let d = try? JSONEncoder().encode(entries) {
            try? d.write(to: url, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
        }
    }
}

// ---- handshake (phone side) --------------------------------------------------------------------------------------------
final class PhoneHandshake {
    enum Step { case auth1, auth3, auth4, done, failed }
    private(set) var step = Step.auth1
    private var a1 = Data(), a2 = Data(), th = Data(), okm = Data()
    private let priv = Curve25519.KeyAgreement.PrivateKey()
    private var nonce = Data()
    private(set) var macId = "", macName = "", paired = false
    private var mineSent = false, mineAccepted = false, theirs: (accept: Bool, proof: Data)?
    /// the six-digit code to compare (pairing only)
    private(set) var code = ""
    let deviceName: String

    init(deviceName: String) { self.deviceName = deviceName }

    /// AUTH1 -> AUTH2 payload to send
    func onAuth1(_ p: Data) -> Data? {
        guard step == .auth1, p.count == 80 else { step = .failed; return nil }
        a1 = p
        var r = ByteReader(p)
        macId = hexString(r.take(16)); macName = r.name(32)
        var b = [UInt8](repeating: 0, count: 16)
        _ = SecRandomCopyBytes(kSecRandomDefault, 16, &b)
        nonce = Data(b)
        var w = ByteWriter()
        w.bytes(Pairings.shared.deviceId); w.name(deviceName, 32); w.bytes(priv.publicKey.rawRepresentation); w.bytes(nonce)
        w.u32(Pairings.shared.key(for: macId) != nil ? 1 : 0)
        a2 = w.data
        step = .auth3
        return a2
    }

    /// AUTH3 -> true if the keys are ready (paired: send AUTH4 now; pairing: ask the user first)
    func onAuth3(_ p: Data) -> Bool {
        guard step == .auth3, p.count == 52 else { step = .failed; return false }
        var r = ByteReader(p)
        let macPub = r.take(32), macNonce = r.take(16), flags = r.u32()
        let commit = a1.subdata(in: (a1.startIndex + 48)..<(a1.startIndex + 80))
        guard SVCrypto.sha256(macPub + macNonce) == commit,
              let pk = try? Curve25519.KeyAgreement.PublicKey(rawRepresentation: macPub),
              let shared = try? priv.sharedSecretFromKeyAgreement(with: pk) else { step = .failed; return false }
        let dh = shared.withUnsafeBytes { Data($0) }
        guard dh.contains(where: { $0 != 0 }) else { step = .failed; return false }
        let key = Pairings.shared.key(for: macId)
        paired = flags & 1 != 0
        if paired && key == nil { step = .failed; return false }
        th = SVCrypto.sha256(a1 + a2 + p)
        okm = SVCrypto.hkdf(salt: th, ikm: paired ? dh + key! : dh, info: "SV2 keys", count: 196)
        var c = ByteReader(okm.subdata(in: (okm.startIndex + 192)..<(okm.startIndex + 196)))
        let v = c.u32() % 1_000_000
        code = String(format: "%03u %03u", v / 1000, v % 1000)
        step = .auth4
        return true
    }

    /// our AUTH4 (the user's answer in pairing mode)
    func myAuth4(accept: Bool) -> Data {
        mineSent = true; mineAccepted = accept
        var w = ByteWriter()
        w.u32(accept ? 1 : 0)
        w.bytes(SVCrypto.hmac(okm.subdata(in: (okm.startIndex + 128)..<(okm.startIndex + 160)), th))
        if !accept { step = .failed }
        return w.data
    }

    func onAuth4(_ p: Data) {
        guard step == .auth4, p.count == 36 else { step = .failed; return }
        var r = ByteReader(p)
        let accept = r.u32() == 1
        let proof = r.take(32)
        let want = SVCrypto.hmac(okm.subdata(in: (okm.startIndex + 96)..<(okm.startIndex + 128)), th)
        theirs = (accept, proof)
        if !accept || !constantTimeEqual(want, proof) { step = .failed }
    }

    /// both AUTH4 exchanged and accepted: the sealed link (and the pairing is stored)
    func finish() -> SecureLink? {
        guard step == .auth4, mineSent, mineAccepted, let t = theirs, t.accept else { return nil }
        step = .done
        if !paired { Pairings.shared.add(id: macId, key: okm.subdata(in: (okm.startIndex + 160)..<(okm.startIndex + 192)), name: macName) }
        return SecureLink(okm: okm)
    }
}
