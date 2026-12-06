// Draws the newest decoded picture (headset: with the lens correction; screen: aspect fit), and reports when each new
// frame reached the screen.
import CoreVideo
import Metal
import MetalKit
import ImageIO
import simd

struct Uniforms { // (Shaders.metal, same order)
    var rot0: SIMD4<Float>, rot1: SIMD4<Float>, rot2: SIMD4<Float>
    var screenM: SIMD2<Float>
    var ipd: Float, lensScreen: Float, k1: Float, k2: Float
    var tanHalf: Float, eyeAspect: Float, vOffset: Float
    var layout: UInt32
    var vsWidth: Float, vsDist: Float
    var mode: UInt32
    var viewAspect: Float
    var hasFrame: UInt32
}

final class Renderer: NSObject, MTKViewDelegate {
    let device: MTLDevice
    private let queue: MTLCommandQueue
    private let pipe: MTLRenderPipelineState
    private var cache: CVMetalTextureCache?
    private let lock = NSLock()
    private var pending: (CVPixelBuffer, FrameMeta, UInt32)?
    private var current: (CVMetalTexture, FrameMeta, UInt32)?
    var settings: () -> ViewerSettings = { ViewerSettings() }
    var headPose: () -> simd_quatf = { simd_quatf(ix: 0, iy: 0, iz: 0, r: 1) }
    /// the content mode in effect (SV.mode*), read on the main queue
    var contentMode: () -> UInt32 = { SV.modeHeadsetStereo }
    /// size of the picture on screen now (pixels), for mapping touches; zero before the first picture (main queue)
    private(set) var pictureSize = CGSize.zero
    var screenMeters = SIMD2<Float>(0.141, 0.065)
    var onShown: ((FrameMeta, UInt64) -> Void)?
    private(set) var framesShown: UInt64 = 0
    /// SV_SNAPSHOT=<file.png> (tests): the screen as drawn, once 90 stream frames were shown
    var snapshotPath = ProcessInfo.processInfo.environment["SV_SNAPSHOT"]

    private func snapshot(_ t: MTLTexture, _ cmd: MTLCommandBuffer, _ path: String) {
        let w = t.width, h = t.height
        guard let buf = device.makeBuffer(length: w * h * 4, options: .storageModeShared), let b = cmd.makeBlitCommandEncoder() else { return }
        b.copy(from: t, sourceSlice: 0, sourceLevel: 0, sourceOrigin: MTLOrigin(), sourceSize: MTLSize(width: w, height: h, depth: 1),
               to: buf, destinationOffset: 0, destinationBytesPerRow: w * 4, destinationBytesPerImage: w * h * 4)
        b.endEncoding()
        cmd.addCompletedHandler { _ in
            let cs = CGColorSpaceCreateDeviceRGB()
            guard let ctx = CGContext(data: buf.contents(), width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4, space: cs,
                                      bitmapInfo: CGImageAlphaInfo.noneSkipFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue),
                  let img = ctx.makeImage(),
                  let dst = CGImageDestinationCreateWithURL(URL(fileURLWithPath: path) as CFURL, "public.png" as CFString, 1, nil) else { return }
            CGImageDestinationAddImage(dst, img, nil)
            print("[StereoView] snapshot \(path): \(CGImageDestinationFinalize(dst))")
        }
    }

    init?(view: MTKView) {
        guard let d = view.device ?? MTLCreateSystemDefaultDevice(), let q = d.makeCommandQueue(), let lib = d.makeDefaultLibrary() else { return nil }
        device = d
        queue = q
        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = lib.makeFunction(name: "sv_vs")
        desc.fragmentFunction = lib.makeFunction(name: "sv_fs")
        desc.colorAttachments[0].pixelFormat = view.colorPixelFormat
        guard let p = try? d.makeRenderPipelineState(descriptor: desc) else { return nil }
        pipe = p
        CVMetalTextureCacheCreate(nil, nil, d, nil, &cache)
        super.init()
    }

    /// From the decoder's thread.
    func submit(_ pb: CVPixelBuffer, _ meta: FrameMeta, _ layout: UInt32) {
        lock.lock(); pending = (pb, meta, layout); lock.unlock()
    }

    /// The sender is gone: drop the picture, back to the waiting screen (the alignment grid).
    func clear() {
        lock.lock(); pending = nil; lock.unlock()
        current = nil // (main queue, as draw)
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {}

    func draw(in view: MTKView) {
        lock.lock(); let p = pending; pending = nil; lock.unlock()
        var fresh: FrameMeta?
        if let (pb, meta, layout) = p, let cache {
            var t: CVMetalTexture?
            CVMetalTextureCacheCreateTextureFromImage(nil, cache, pb, nil, .bgra8Unorm, CVPixelBufferGetWidth(pb), CVPixelBufferGetHeight(pb), 0, &t)
            if let t { current = (t, meta, layout); fresh = meta }
        }
        guard let rpd = view.currentRenderPassDescriptor, let drawable = view.currentDrawable, let cmd = queue.makeCommandBuffer(),
              let enc = cmd.makeRenderCommandEncoder(descriptor: rpd) else { return }
        let s = settings()
        let tex = current.flatMap { CVMetalTextureGetTexture($0.0) }
        let mode = contentMode()
        // (Headset virtual screen: any picture is shown as the flat screen)
        let layout = mode == SV.modeHeadsetScreen ? SV.layoutMono : (current?.2 ?? 0)
        var eyeAspect: Float = 16.0 / 9.0
        if let tex {
            let w = Float(tex.width), h = Float(tex.height)
            eyeAspect = (layout == SV.layoutMono || mode == SV.modeScreen) ? w / h : (s.squeezed ? w / h : w / 2 / h)
            pictureSize = CGSize(width: tex.width, height: tex.height)
        } else {
            pictureSize = .zero
        }
        let R = simd_float3x3(headPose())
        let ds = view.drawableSize
        var u = Uniforms(rot0: SIMD4(R.columns.0, 0), rot1: SIMD4(R.columns.1, 0), rot2: SIMD4(R.columns.2, 0),
                         screenM: screenMeters, ipd: s.ipdMM / 1000, lensScreen: s.lensScreenMM / 1000, k1: s.k1, k2: s.k2,
                         tanHalf: tan(s.fovDeg * .pi / 360), eyeAspect: eyeAspect, vOffset: s.vOffsetMM / 1000, layout: layout,
                         vsWidth: s.screenWidthM, vsDist: s.screenDistM, mode: mode == SV.modeScreen ? 1 : 0,
                         viewAspect: ds.height > 0 ? Float(ds.width / ds.height) : 1, hasFrame: tex == nil ? 0 : 1)
        enc.setRenderPipelineState(pipe)
        enc.setFragmentTexture(tex, index: 0)
        enc.setFragmentBytes(&u, length: MemoryLayout<Uniforms>.stride, index: 0)
        enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
        enc.endEncoding()
        if let fresh {
            // (GPU done: the picture goes out at the next refresh; this SDK has no presented-handler on drawables)
            cmd.addCompletedHandler { [weak self] _ in
                self?.framesShown += 1
                self?.onShown?(fresh, svNowUs())
            }
        }
        if let path = snapshotPath, framesShown >= 90, current != nil {
            snapshotPath = nil
            snapshot(drawable.texture, cmd, path)
        }
        cmd.present(drawable)
        cmd.commit()
    }
}
