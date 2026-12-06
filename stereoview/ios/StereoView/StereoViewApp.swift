// StereoView: shows a Mac's stereo picture in a phone VR viewer (Cardboard style), sends the head pose back.
import MetalKit
import SwiftUI
import UIKit

struct ViewerSettings {
    var ipdMM: Float = 64       // lens centre distance
    var lensScreenMM: Float = 39 // screen to lens
    var k1: Float = 0.34, k2: Float = 0.55 // Cardboard v2-like
    var fovDeg: Float = 90      // horizontal field of view one eye's content covers
    var vOffsetMM: Float = 0    // lens centre above the screen centre
    var squeezed = true         // half-SBS: each eye squeezed to half width (PES6, most SBS video)
    var monoSizeDeg: Float = 60 // mono: virtual screen width
    var port: Int = Int(SV.defaultPort)
}

final class AppModel: ObservableObject {
    @AppStorage("ipd") var ipd: Double = 64
    @AppStorage("lensScreen") var lensScreen: Double = 39
    @AppStorage("k1") var k1: Double = 0.34
    @AppStorage("k2") var k2: Double = 0.55
    @AppStorage("fov") var fov: Double = 90
    @AppStorage("vOffset") var vOffset: Double = 0
    @AppStorage("squeezed") var squeezed = true
    @AppStorage("monoSize") var monoSize: Double = 60
    @AppStorage("ppi") var ppi: Double = 0 // 0 = from the model table

    let receiver = Receiver()
    let motion = Motion()
    var renderer: Renderer?

    var settings: ViewerSettings {
        ViewerSettings(ipdMM: Float(ipd), lensScreenMM: Float(lensScreen), k1: Float(k1), k2: Float(k2), fovDeg: Float(fov),
                       vOffsetMM: Float(vOffset), squeezed: squeezed, monoSizeDeg: Float(monoSize))
    }

    /// Physical screen size in landscape (m). iOS does not report the pixel density: a table of common panels.
    var screenMeters: SIMD2<Float> {
        #if targetEnvironment(macCatalyst)
        return SIMD2(0.1412, 0.0651) // (desktop test bench: the window stands for an iPhone 15's 2556 x 1179 screen)
        #else
        let nb = UIScreen.main.nativeBounds
        let w = Float(max(nb.width, nb.height)), h = Float(min(nb.width, nb.height))
        var d: Float
        switch Int(w) {
        case 1334, 1792: d = 326
        case 2340: d = 476
        case 2208, 1920: d = 401
        default: d = 460 // iPhone X ... 16 (OLED, 458-460)
        }
        if ppi > 0 { d = Float(ppi) }
        return SIMD2(w / d * 0.0254, h / d * 0.0254)
        #endif
    }

    func helloPayload() -> Data {
        let nb = UIScreen.main.nativeBounds, m = screenMeters, s = settings
        var w = ByteWriter()
        w.u32(UInt32(max(nb.width, nb.height))); w.u32(UInt32(min(nb.width, nb.height)))
        w.f32(m.x); w.f32(m.y); w.f32(s.ipdMM / 1000); w.f32(s.lensScreenMM / 1000); w.f32(s.k1); w.f32(s.k2); w.f32(s.fovDeg)
        w.u32(3)
        var name = Array(UIDevice.current.name.utf8.prefix(31)); name += [UInt8](repeating: 0, count: 32 - name.count)
        w.bytes(name)
        return w.data
    }

    func start(view: MTKView) {
        guard renderer == nil, let r = Renderer(view: view) else { return }
        renderer = r
        view.delegate = r
        r.screenMeters = screenMeters
        r.settings = { [unowned self] in self.settings }
        r.headPose = { [unowned self] in self.motion.latest }
        r.onShown = { [unowned self] meta, now in
            var w = ByteWriter()
            w.u32(meta.frameNo); w.u64(meta.macTimeUs)
            w.u32(UInt32(clamping: meta.decodedUs - meta.receivedUs)); w.u32(UInt32(clamping: now - meta.receivedUs))
            self.receiver.send(.shown, w.data)
        }
        receiver.helloProvider = { [unowned self] in self.helloPayload() }
        receiver.onFrame = { [weak r] pb, meta, layout in r?.submit(pb, meta, layout) }
        receiver.onDisconnect = { [weak r] in r?.clear() }
        motion.onPose = { [unowned self] t, q, seq in
            guard self.receiver.connected else { return }
            var w = ByteWriter()
            w.u64(t); w.f32(q.vector.x); w.f32(q.vector.y); w.f32(q.vector.z); w.f32(q.vector.w); w.u32(seq)
            self.receiver.send(.pose, w.data)
        }
        motion.topLeft = view.window?.windowScene?.interfaceOrientation != .landscapeLeft
        #if targetEnvironment(macCatalyst)
        // desktop test bench: a phone-shaped window (2556 x 1179 points / 2)
        view.window?.windowScene?.sizeRestrictions?.minimumSize = CGSize(width: 1278, height: 590)
        view.window?.windowScene?.sizeRestrictions?.maximumSize = CGSize(width: 1278, height: 590)
        #endif
        motion.start()
        receiver.start(port: SV.defaultPort)
    }
}

@main
struct StereoViewApp: App {
    @StateObject private var model = AppModel()
    var body: some Scene {
        WindowGroup {
            ContentView().environmentObject(model)
                .onAppear { UIApplication.shared.isIdleTimerDisabled = true }
        }
    }
}

struct MetalView: UIViewRepresentable {
    let model: AppModel
    func makeUIView(context: Context) -> MTKView {
        let v = MTKView(frame: .zero, device: MTLCreateSystemDefaultDevice())
        v.colorPixelFormat = .bgra8Unorm
        v.preferredFramesPerSecond = 120
        v.framebufferOnly = ProcessInfo.processInfo.environment["SV_SNAPSHOT"] == nil
        DispatchQueue.main.async { model.start(view: v) }
        return v
    }
    func updateUIView(_ v: MTKView, context: Context) {}
}

struct ContentView: View {
    @EnvironmentObject var model: AppModel
    @State private var showSettings = false
    var body: some View {
        InnerView(rx: model.receiver, showSettings: $showSettings)
    }
}

private struct InnerView: View {
    @EnvironmentObject var model: AppModel
    @ObservedObject var rx: Receiver
    @Binding var showSettings: Bool
    var body: some View {
        ZStack(alignment: .top) {
            MetalView(model: model).ignoresSafeArea()
                .onTapGesture(count: 2) { model.motion.recentre() }
                .onLongPressGesture { showSettings = true }
            if !rx.connected {
                VStack(spacing: 6) {
                    Text("StereoView").font(.headline)
                    Text("\(rx.status) · port \(rx.port)").font(.caption)
                    Text("Long press: settings · double tap: recentre").font(.caption2).opacity(0.7)
                }
                .foregroundColor(.white).padding(10).background(.black.opacity(0.6)).cornerRadius(8).padding(.top, 12)
            }
        }
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
        .sheet(isPresented: $showSettings) { SettingsView().environmentObject(model) }
    }
}

struct SettingsView: View {
    @EnvironmentObject var m: AppModel
    @Environment(\.dismiss) private var dismiss
    var body: some View {
        NavigationStack {
            Form {
                Section("Viewer (lenses)") {
                    row("Lens distance (IPD)", $m.ipd, 50...75, "%.1f mm")
                    row("Screen to lens", $m.lensScreen, 25...60, "%.1f mm")
                    row("Distortion k1", $m.k1, 0...1, "%.2f")
                    row("Distortion k2", $m.k2, 0...1, "%.2f")
                    row("Lens height offset", $m.vOffset, -15...15, "%.1f mm")
                }
                Section("Content") {
                    row("Field of view per eye", $m.fov, 40...120, "%.0f°")
                    Toggle("Half side-by-side (squeezed)", isOn: $m.squeezed)
                    row("Flat screen size (mono)", $m.monoSize, 20...100, "%.0f°")
                }
                Section("Screen") {
                    row("Pixel density (0 = auto)", $m.ppi, 0...600, "%.0f ppi")
                }
                Section { Button("Reset to defaults") { m.ipd = 64; m.lensScreen = 39; m.k1 = 0.34; m.k2 = 0.55; m.fov = 90; m.vOffset = 0; m.squeezed = true; m.monoSize = 60; m.ppi = 0 } }
            }
            .navigationTitle("StereoView")
            .toolbar { Button("Done") { m.renderer?.screenMeters = m.screenMeters; dismiss() } }
        }
    }
    private func row(_ title: String, _ v: Binding<Double>, _ r: ClosedRange<Double>, _ fmt: String) -> some View {
        VStack(alignment: .leading) {
            HStack { Text(title); Spacer(); Text(String(format: fmt, v.wrappedValue)).monospacedDigit() }
            Slider(value: v, in: r)
        }
    }
}
