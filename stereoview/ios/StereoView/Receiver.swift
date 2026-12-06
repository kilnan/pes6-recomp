// Listens for the Mac: over USB (usbmuxd delivers the Mac's connection from the loopback address: trusted, plain, as in
// protocol v1) and over Wi-Fi (advertised with Bonjour; the pairing handshake, then sealed messages). Parses the
// protocol and decodes the video.
import CoreMedia
import Foundation
import Network
import VideoToolbox

struct PairingPrompt: Identifiable {
    let id = UUID()
    let macName: String
    let code: String
}

final class Receiver: ObservableObject {
    @Published var status = "Waiting for the Mac"
    @Published var connected = false
    @Published var streamInfo = ""
    @Published var linkInfo = ""
    /// the Mac's MODE (SV_MODE_*, 0 = none sent) and whether it takes input
    @Published var macMode: UInt32 = 0
    @Published var macInput = false
    @Published var pairing: PairingPrompt?

    /// Called on the receive queue with each decoded picture.
    var onFrame: ((CVPixelBuffer, FrameMeta, UInt32) -> Void)?
    /// HELLO payload provider (screen and lens parameters), called on the receive queue.
    var helloProvider: ((_ network: Bool) -> Data)?
    /// Called on the main queue when the Mac is gone (the last picture must not stay on screen).
    var onDisconnect: (() -> Void)?

    private final class Link {
        let conn: NWConnection
        let local: Bool
        var hs: PhoneHandshake?
        var secure: SecureLink?
        init(_ c: NWConnection, local: Bool) { conn = c; self.local = local }
        var trusted: Bool { secure != nil || (local && hs == nil) }
    }

    private let queue = DispatchQueue(label: "sv.receiver", qos: .userInteractive)
    private var listener: NWListener?
    private var active: Link?
    private var pending: [Link] = []
    private var asking: Link? // the link whose pairing question is on screen
    private var format: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var layout: UInt32 = SV.layoutSBS
    private(set) var port: UInt16 = SV.defaultPort
    private var wifi = true
    private var refusedUntil: [String: Date] = [:]
    var deviceName = "StereoView"
    /// (Mac Catalyst test bench: SV_TEST_AUTOPAIR=1 accepts pairings without asking)
    private let autoPair: Bool = {
        #if targetEnvironment(macCatalyst)
        return ProcessInfo.processInfo.environment["SV_TEST_AUTOPAIR"] == "1"
        #else
        return false
        #endif
    }()

    func start(port: UInt16, wifi: Bool) {
        queue.async { self.listen(port: port, wifi: wifi) }
    }

    /// Wi-Fi on/off: the listener is made again (Bonjour advertisement on or off); network links are refused when off.
    func setWifi(_ on: Bool) {
        queue.async {
            guard on != self.wifi else { return }
            self.listen(port: self.port, wifi: on)
            if !on, let a = self.active, !a.local { self.fail(a) }
        }
    }

    private func listen(port: UInt16, wifi: Bool) {
        listener?.cancel()
        self.port = port
        self.wifi = wifi
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        let params = NWParameters(tls: nil, tcp: tcp)
        params.allowLocalEndpointReuse = true
        params.includePeerToPeer = false
        guard let l = try? NWListener(using: params, on: NWEndpoint.Port(rawValue: port)!) else {
            DispatchQueue.main.async { self.status = "Cannot listen on port \(port)" }
            return
        }
        if wifi {
            let txt = NWTXTRecord(["id": hexString(Pairings.shared.deviceId), "v": "2"])
            l.service = NWListener.Service(name: deviceName, type: SV.bonjourType, domain: nil, txtRecord: txt)
        }
        l.newConnectionHandler = { [weak self] c in self?.accept(c) }
        l.stateUpdateHandler = { [weak self] st in
            if case .failed(let e) = st { DispatchQueue.main.async { self?.status = "Listener failed: \(e)" } }
        }
        l.start(queue: queue)
        listener = l
    }

    private static func isLoopback(_ e: NWEndpoint) -> Bool {
        guard case .hostPort(let host, _) = e else { return false }
        switch host {
        case .ipv4(let a): return a.isLoopback
        case .ipv6(let a): return a.isLoopback || (a.asIPv4?.isLoopback ?? false)
        case .name(let n, _): return n == "localhost"
        @unknown default: return false
        }
    }

    private func accept(_ c: NWConnection) {
        let local = Self.isLoopback(c.endpoint)
        if !local && !wifi { c.cancel(); return }
        let link = Link(c, local: local)
        if local {
            if let a = active { a.conn.cancel() } // (USB: one Mac at a time, the newest wins, as in v1)
            active = link
        } else {
            if pending.count >= 4 { c.cancel(); return } // (no flood of half-open handshakes)
            pending.append(link)
            // a network link must finish the handshake within 2 minutes (the pairing question included)
            queue.asyncAfter(deadline: .now() + 120) { [weak self, weak link] in
                guard let self, let link, link.secure == nil else { return }
                self.fail(link)
            }
        }
        c.stateUpdateHandler = { [weak self] st in
            guard let self else { return }
            switch st {
            case .ready:
                if link === self.active {
                    DispatchQueue.main.async { self.connected = true; self.status = "Connected"; self.linkInfo = "USB" }
                    self.sendHello(link)
                }
                self.readHeader(link)
            case .failed, .cancelled:
                self.drop(link)
            default: break
            }
        }
        c.start(queue: queue)
    }

    private func drop(_ link: Link) {
        pending.removeAll { $0 === link }
        if asking === link { asking = nil; DispatchQueue.main.async { self.pairing = nil } }
        guard link === active else { return }
        active = nil
        resetDecoder()
        DispatchQueue.main.async {
            self.connected = false; self.status = "Waiting for the Mac"; self.streamInfo = ""; self.linkInfo = ""
            self.macInput = false // macMode kept: the waiting screen stays in the last mode the Mac asked for (Screen stays Screen)
            self.onDisconnect?()
        }
    }

    private func fail(_ link: Link) { link.conn.cancel(); drop(link) }

    // ---- sending ------------------------------------------------------------------------------------------------
    private func rawSend(_ link: Link, _ message: Data) {
        let out = link.secure?.seal(message) ?? message
        link.conn.send(content: out, completion: .contentProcessed { _ in })
    }

    func send(_ type: SV.Msg, _ payload: Data) {
        queue.async {
            guard let a = self.active, a.trusted else { return }
            self.rawSend(a, svMessage(type, payload))
        }
    }

    /// (again) the HELLO: after connecting, and when the mode or the drawing size changed
    func resendHello() { queue.async { if let a = self.active, a.trusted { self.sendHello(a) } } }

    private func sendHello(_ link: Link) {
        if let h = helloProvider?(!link.local) { rawSend(link, svMessage(.hello, h)) }
    }

    // ---- receiving ----------------------------------------------------------------------------------------------
    private func readHeader(_ link: Link) {
        let c = link.conn
        c.receive(minimumIncompleteLength: 12, maximumLength: 12) { [weak self] d, _, _, err in
            guard let self, let d, d.count == 12, err == nil else { self?.fail(link); return }
            var r = ByteReader(d)
            let magic = r.u32(), vt = r.u32(), len = Int(r.u32())
            let type = UInt16(vt >> 16) // (any version: types are additive)
            let limit = link.trusted ? 16 << 20 : 4096 // (before the handshake: small messages only)
            guard magic == SV.magic, len <= limit else { self.fail(link); return }
            if len == 0 { self.dispatch(link, type, Data()); self.readHeader(link); return }
            c.receive(minimumIncompleteLength: len, maximumLength: len) { p, _, _, err in
                guard let p, p.count == len, err == nil else { self.fail(link); return }
                self.dispatch(link, type, p)
                if link.conn.state != .cancelled { self.readHeader(link) }
            }
        }
    }

    private func dispatch(_ link: Link, _ type: UInt16, _ p: Data) {
        if let s = link.secure {
            guard type == SV.Msg.sealed.rawValue, let inner = s.open(p), inner.count >= 12 else { fail(link); return }
            var r = ByteReader(inner)
            _ = r.u32()
            let t = UInt16(r.u32() >> 16), n = Int(r.u32())
            guard n == inner.count - 12 else { fail(link); return }
            if link === active { handle(t, inner.subdata(in: (inner.startIndex + 12)..<inner.endIndex)) }
            return
        }
        switch SV.Msg(rawValue: type) {
        case .auth1: onAuth1(link, p)
        case .auth3: onAuth3(link, p)
        case .auth4: onAuth4(link, p)
        default:
            if link.local && link.hs == nil && link === active { handle(type, p) } // (USB, plain)
            else if !link.local { fail(link) } // (network: nothing before the handshake)
        }
    }

    private func handle(_ type: UInt16, _ p: Data) {
        switch SV.Msg(rawValue: type) {
        case .config: onConfig(p)
        case .frame: onFrameMsg(p)
        case .mode:
            guard p.count >= 8 else { return }
            var r = ByteReader(p)
            let m = r.u32(), f = r.u32()
            DispatchQueue.main.async { self.macMode = m; self.macInput = f & SV.modeFlagInput != 0 }
        default: break // unknown types are skipped
        }
    }

    // ---- handshake ----------------------------------------------------------------------------------------------
    private func onAuth1(_ link: Link, _ p: Data) {
        guard link.hs == nil, link.secure == nil else { fail(link); return }
        let hs = PhoneHandshake(deviceName: deviceName)
        link.hs = hs
        guard let a2 = hs.onAuth1(p) else { fail(link); return }
        if let until = refusedUntil[hs.macId], until > Date() { fail(link); return } // (refused a minute ago: no new question)
        rawSend(link, svMessage(.auth2, a2))
    }

    private func onAuth3(_ link: Link, _ p: Data) {
        guard let hs = link.hs, hs.onAuth3(p) else { fail(link); return }
        if hs.paired {
            rawSend(link, svMessage(.auth4, hs.myAuth4(accept: true)))
        } else if autoPair {
            rawSend(link, svMessage(.auth4, hs.myAuth4(accept: true)))
        } else {
            if asking != nil { rawSend(link, svMessage(.auth4, hs.myAuth4(accept: false))); fail(link); return } // (one question at a time)
            asking = link
            let prompt = PairingPrompt(macName: hs.macName.isEmpty ? "a Mac" : hs.macName, code: hs.code)
            DispatchQueue.main.async { self.pairing = prompt }
        }
    }

    /// the user's answer to the pairing question
    func answerPairing(_ accept: Bool) {
        DispatchQueue.main.async { self.pairing = nil }
        queue.async {
            guard let link = self.asking, let hs = link.hs else { return }
            self.asking = nil
            self.rawSend(link, svMessage(.auth4, hs.myAuth4(accept: accept)))
            if !accept {
                self.refusedUntil[hs.macId] = Date().addingTimeInterval(60)
                self.queue.asyncAfter(deadline: .now() + 0.5) { self.fail(link) }
                return
            }
            self.tryFinish(link)
        }
    }

    private func onAuth4(_ link: Link, _ p: Data) {
        guard let hs = link.hs else { fail(link); return }
        hs.onAuth4(p)
        if hs.step == .failed {
            if asking === link { asking = nil; DispatchQueue.main.async { self.pairing = nil } }
            fail(link)
            return
        }
        tryFinish(link)
    }

    private func tryFinish(_ link: Link) {
        guard let hs = link.hs, let s = hs.finish() else { return }
        link.secure = s
        pending.removeAll { $0 === link }
        if let a = active, a !== link { a.conn.cancel(); drop(a) } // (an authenticated Mac takes over)
        active = link
        resetDecoder()
        let name = hs.macName
        DispatchQueue.main.async {
            self.connected = true; self.status = "Connected"
            self.linkInfo = link.local ? "local, sealed" : "Wi-Fi\(name.isEmpty ? "" : " · \(name)")"
        }
        sendHello(link)
    }

    // ---- decoding -----------------------------------------------------------------------------------------------
    private func onConfig(_ p: Data) {
        guard p.count >= 20 else { return }
        var r = ByteReader(p)
        let codec = r.u32(), w = r.u32(), h = r.u32()
        layout = r.u32()
        let n = Int(r.u32())
        var sets: [Data] = []
        for _ in 0..<n where r.remaining >= 4 {
            let l = Int(r.u32())
            guard r.remaining >= l else { return }
            sets.append(r.take(l))
        }
        var fmt: CMFormatDescription?
        let st: OSStatus = withPointers(sets) { ptrs, lens in
            codec == SV.codecHEVC
                ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(allocator: nil, parameterSetCount: sets.count, parameterSetPointers: ptrs,
                                                                     parameterSetSizes: lens, nalUnitHeaderLength: 4, extensions: nil, formatDescriptionOut: &fmt)
                : CMVideoFormatDescriptionCreateFromH264ParameterSets(allocator: nil, parameterSetCount: sets.count, parameterSetPointers: ptrs,
                                                                     parameterSetSizes: lens, nalUnitHeaderLength: 4, formatDescriptionOut: &fmt)
        }
        guard st == noErr, let fmt else { return }
        if let s = session, VTDecompressionSessionCanAcceptFormatDescription(s, formatDescription: fmt) { format = fmt; return }
        resetDecoder()
        format = fmt
        let attrs: [CFString: Any] = [kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA, kCVPixelBufferMetalCompatibilityKey: true]
        var s: VTDecompressionSession?
        VTDecompressionSessionCreate(allocator: nil, formatDescription: fmt, decoderSpecification: nil,
                                     imageBufferAttributes: attrs as CFDictionary, outputCallback: nil, decompressionSessionOut: &s)
        if let s { VTSessionSetProperty(s, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue) }
        session = s
        let info = "\(w)×\(h) \(codec == SV.codecHEVC ? "HEVC" : "H.264") \(layout == SV.layoutSBS ? "SBS" : "mono")"
        DispatchQueue.main.async { self.streamInfo = info }
    }

    private func onFrameMsg(_ p: Data) {
        guard p.count > 40, let session, let format else { return }
        var r = ByteReader(p)
        var m = FrameMeta()
        m.frameNo = r.u32(); m.flags = r.u32(); m.macTimeUs = r.u64(); m.poseTimeUs = r.u64()
        m.poseQ = SIMD4(r.f32(), r.f32(), r.f32(), r.f32())
        m.receivedUs = svNowUs()
        let sample = p.subdata(in: (p.startIndex + 40)..<p.endIndex)
        var bb: CMBlockBuffer?
        let len = sample.count
        guard CMBlockBufferCreateWithMemoryBlock(allocator: nil, memoryBlock: nil, blockLength: len, blockAllocator: nil, customBlockSource: nil,
                                                 offsetToData: 0, dataLength: len, flags: 0, blockBufferOut: &bb) == noErr, let bb else { return }
        sample.withUnsafeBytes { _ = CMBlockBufferReplaceDataBytes(with: $0.baseAddress!, blockBuffer: bb, offsetIntoDestination: 0, dataLength: len) }
        var sb: CMSampleBuffer?
        var size = len
        CMSampleBufferCreateReady(allocator: nil, dataBuffer: bb, formatDescription: format, sampleCount: 1, sampleTimingEntryCount: 0,
                                  sampleTimingArray: nil, sampleSizeEntryCount: 1, sampleSizeArray: &size, sampleBufferOut: &sb)
        guard let sb else { return }
        let lay = layout
        let st = VTDecompressionSessionDecodeFrame(session, sampleBuffer: sb, flags: [], infoFlagsOut: nil) { [weak self] status, _, img, _, _ in
            guard let self else { return }
            guard status == noErr, let img else { self.send(.keyreq, Data()); return }
            var mm = m
            mm.decodedUs = svNowUs()
            self.onFrame?(img, mm, lay)
        }
        if st != noErr { send(.keyreq, Data()) }
    }

    private func resetDecoder() {
        if let s = session { VTDecompressionSessionInvalidate(s) }
        session = nil
        format = nil
    }
}

private func withPointers<R>(_ sets: [Data], _ body: ([UnsafePointer<UInt8>], [Int]) -> R) -> R {
    let bufs = sets.map { d -> UnsafeMutablePointer<UInt8> in
        let p = UnsafeMutablePointer<UInt8>.allocate(capacity: d.count)
        d.copyBytes(to: p, count: d.count)
        return p
    }
    defer { bufs.forEach { $0.deallocate() } }
    return body(bufs.map { UnsafePointer($0) }, sets.map { $0.count })
}
