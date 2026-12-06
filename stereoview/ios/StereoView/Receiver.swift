// Listens for the Mac (USB via usbmuxd lands here as a plain TCP connection), parses the protocol, decodes the video.
import CoreMedia
import Foundation
import Network
import VideoToolbox

final class Receiver: ObservableObject {
    @Published var status = "Waiting for the Mac"
    @Published var connected = false
    @Published var streamInfo = ""

    /// Called on the receive queue with each decoded picture.
    var onFrame: ((CVPixelBuffer, FrameMeta, UInt32) -> Void)?
    /// HELLO payload provider (screen and lens parameters).
    var helloProvider: (() -> Data)?
    /// Called on the main queue when the Mac is gone (the last picture must not stay on screen).
    var onDisconnect: (() -> Void)?

    private let queue = DispatchQueue(label: "sv.receiver", qos: .userInteractive)
    private var listener: NWListener?
    private var conn: NWConnection?
    private var format: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var layout: UInt32 = SV.layoutSBS
    private(set) var port: UInt16 = SV.defaultPort

    func start(port: UInt16) {
        self.port = port
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        let params = NWParameters(tls: nil, tcp: tcp)
        params.allowLocalEndpointReuse = true
        guard let l = try? NWListener(using: params, on: NWEndpoint.Port(rawValue: port)!) else {
            status = "Cannot listen on port \(port)"
            return
        }
        l.newConnectionHandler = { [weak self] c in self?.accept(c) }
        l.stateUpdateHandler = { [weak self] st in
            if case .failed(let e) = st { DispatchQueue.main.async { self?.status = "Listener failed: \(e)" } }
        }
        l.start(queue: queue)
        listener = l
    }

    private func accept(_ c: NWConnection) {
        conn?.cancel() // (one Mac at a time: the newest wins)
        conn = c
        c.stateUpdateHandler = { [weak self, weak c] st in
            guard let self, let c, c === self.conn else { return }
            switch st {
            case .ready:
                DispatchQueue.main.async { self.connected = true; self.status = "Connected" }
                if let h = self.helloProvider?() { self.send(.hello, h) }
                self.readHeader(c)
            case .failed, .cancelled:
                self.drop(c)
            default: break
            }
        }
        c.start(queue: queue)
    }

    private func drop(_ c: NWConnection) {
        guard c === conn else { return }
        conn = nil
        resetDecoder()
        DispatchQueue.main.async {
            self.connected = false; self.status = "Waiting for the Mac"; self.streamInfo = ""
            self.onDisconnect?()
        }
    }

    func send(_ type: SV.Msg, _ payload: Data) {
        queue.async { self.conn?.send(content: svMessage(type, payload), completion: .contentProcessed { _ in }) }
    }

    private func readHeader(_ c: NWConnection) {
        c.receive(minimumIncompleteLength: 12, maximumLength: 12) { [weak self] d, _, done, err in
            guard let self, let d, d.count == 12, err == nil else { self?.fail(c); return }
            var r = ByteReader(d)
            let magic = r.u32(), vt = r.u32(), len = Int(r.u32())
            let type = UInt16(vt >> 16)
            guard magic == SV.magic, len <= 16 << 20 else { self.fail(c); return }
            if len == 0 { self.handle(type, Data(), c); self.readHeader(c); return }
            c.receive(minimumIncompleteLength: len, maximumLength: len) { p, _, _, err in
                guard let p, p.count == len, err == nil else { self.fail(c); return }
                self.handle(type, p, c)
                self.readHeader(c)
            }
            _ = done
        }
    }

    private func fail(_ c: NWConnection) { c.cancel(); drop(c) }

    private func handle(_ type: UInt16, _ p: Data, _ c: NWConnection) {
        switch SV.Msg(rawValue: type) {
        case .config: onConfig(p)
        case .frame: onFrameMsg(p)
        default: break // unknown types are skipped
        }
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
