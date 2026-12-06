// StereoView: shows a Mac's picture on an iPhone / iPad. Modes: headset 3D (phone VR viewer, lens correction, head pose
// back to the Mac), headset virtual screen (a flat screen fixed in space), screen (plain full screen, e.g. a tablet as a
// second monitor, with touch and keyboard input back to the Mac). Long press: settings.
import Combine
import MetalKit
import SwiftUI
import UIKit
#if canImport(GameController)
import GameController
#endif

struct ViewerSettings {
    var ipdMM: Float = 64       // lens centre distance
    var lensScreenMM: Float = 39 // screen to lens
    var k1: Float = 0.34, k2: Float = 0.55 // Cardboard v2-like
    var fovDeg: Float = 90      // horizontal field of view one eye's content covers
    var vOffsetMM: Float = 0    // lens centre above the screen centre
    var squeezed = true         // half-SBS: each eye squeezed to half width (PES6, most SBS video)
    var screenWidthM: Float = 2.3 // virtual screen: width (2.3 m at 2 m: about 60°)
    var screenDistM: Float = 2.0  // virtual screen: distance
}

final class AppModel: ObservableObject, InputSink {
    @AppStorage("ipd") var ipd: Double = 64
    @AppStorage("lensScreen") var lensScreen: Double = 39
    @AppStorage("k1") var k1: Double = 0.34
    @AppStorage("k2") var k2: Double = 0.55
    @AppStorage("fov") var fov: Double = 90
    @AppStorage("vOffset") var vOffset: Double = 0
    @AppStorage("squeezed") var squeezed = true
    @AppStorage("vsWidth") var vsWidth: Double = 2.3
    @AppStorage("vsDist") var vsDist: Double = 2.0
    @AppStorage("ppi") var ppi: Double = 0 // 0 = from the model table
    /// SV.mode*: 0 = follow the Mac
    @AppStorage("contentMode") var modeSetting: Int = 0 { didSet { objectWillChange.send(); receiver.resendHello() } }
    @AppStorage("touchInput") var touchInput = true { didSet { objectWillChange.send() } }
    @AppStorage("wifi") var wifi = true { didSet { objectWillChange.send(); receiver.setWifi(wifi) } }
    @Published var showSettings = false

    let receiver = Receiver()
    let motion = Motion()
    var renderer: Renderer?
    private weak var view: InputMTKView?
    private var subs: Set<AnyCancellable> = []
    /// the drawing area (pixels) and scale, for HELLO (written on main, read on the receiver queue)
    private let geoLock = NSLock()
    private var geo = (w: UInt32(0), h: UInt32(0), scale: Float(2))
    /// the mode in effect, as last drawn (read by the motion queue)
    private var drawnMode = SV.modeHeadsetStereo

    var settings: ViewerSettings {
        ViewerSettings(ipdMM: Float(ipd), lensScreenMM: Float(lensScreen), k1: Float(k1), k2: Float(k2), fovDeg: Float(fov),
                       vOffsetMM: Float(vOffset), squeezed: squeezed, screenWidthM: Float(vsWidth), screenDistM: Float(vsDist))
    }

    /// the content mode in effect: the device's choice, else the Mac's, else headset 3D (PES6)
    var effectiveMode: UInt32 {
        if modeSetting != 0 { return UInt32(modeSetting) }
        return receiver.macMode != 0 ? receiver.macMode : SV.modeHeadsetStereo
    }

    var inputEnabled: Bool { effectiveMode == SV.modeScreen && touchInput && receiver.macInput && receiver.connected }

    /// Physical screen size in landscape (m). iOS does not report the pixel density: a table of common panels.
    var screenMeters: SIMD2<Float> {
        #if targetEnvironment(macCatalyst)
        return SIMD2(0.1412, 0.0651) // (desktop test bench: the window stands for an iPhone 15's 2556 x 1179 screen)
        #else
        let nb = UIScreen.main.nativeBounds
        let w = Float(max(nb.width, nb.height)), h = Float(min(nb.width, nb.height))
        var d: Float
        if UIDevice.current.userInterfaceIdiom == .pad {
            d = w >= 2732 || w == 2388 || w == 2420 || w == 2752 ? 264 : (w == 2266 ? 326 : 264) // (iPad Pro / Air 264, mini 326)
        } else {
            switch Int(w) {
            case 1334, 1792, 1136: d = 326
            case 2340: d = 476
            case 2208, 1920: d = 401
            default: d = 460 // iPhone X ... 16 (OLED, 458-460)
            }
        }
        if ppi > 0 { d = Float(ppi) }
        return SIMD2(w / d * 0.0254, h / d * 0.0254)
        #endif
    }

    func helloPayload(network: Bool) -> Data {
        let nb = UIScreen.main.nativeBounds, m = screenMeters, s = settings
        var w = ByteWriter()
        w.u32(UInt32(max(nb.width, nb.height))); w.u32(UInt32(min(nb.width, nb.height)))
        w.f32(m.x); w.f32(m.y); w.f32(s.ipdMM / 1000); w.f32(s.lensScreenMM / 1000); w.f32(s.k1); w.f32(s.k2); w.f32(s.fovDeg)
        w.u32(3)
        w.name(receiver.deviceName, 32)
        // v2 extension
        geoLock.lock(); let g = geo; geoLock.unlock()
        w.u32(UInt32(modeSetting))
        w.u32(g.w > 0 ? g.w : UInt32(max(nb.width, nb.height))); w.u32(g.h > 0 ? g.h : UInt32(min(nb.width, nb.height)))
        w.f32(g.scale)
        var flags = SV.helloTouch
        #if canImport(GameController)
        if #available(iOS 14.0, *), GCKeyboard.coalesced != nil { flags |= SV.helloKeyboard }
        #endif
        if network { flags |= SV.helloNetwork }
        w.u32(flags)
        w.f32(Float(UIScreen.main.maximumFramesPerSecond))
        w.bytes(Pairings.shared.deviceId)
        return w.data
    }

    func start(view: InputMTKView) {
        guard renderer == nil, let r = Renderer(view: view) else { return }
        renderer = r
        self.view = view
        view.delegate = r
        view.sink = self
        view.pictureSize = { [weak r] in r?.pictureSize ?? .zero }
        r.screenMeters = screenMeters
        r.settings = { [unowned self] in self.settings }
        r.headPose = { [unowned self] in self.motion.latest }
        r.contentMode = { [unowned self] in
            let m = self.effectiveMode
            self.drawnMode = m
            return m
        }
        r.onShown = { [unowned self] meta, now in
            var w = ByteWriter()
            w.u32(meta.frameNo); w.u64(meta.macTimeUs)
            w.u32(UInt32(clamping: meta.decodedUs - meta.receivedUs)); w.u32(UInt32(clamping: now - meta.receivedUs))
            self.receiver.send(.shown, w.data)
        }
        receiver.deviceName = UIDevice.current.name
        receiver.helloProvider = { [unowned self] network in self.helloPayload(network: network) }
        receiver.onFrame = { [weak r] pb, meta, layout in r?.submit(pb, meta, layout) }
        receiver.onDisconnect = { [weak r] in r?.clear() }
        receiver.objectWillChange.sink { [weak self] in DispatchQueue.main.async { self?.objectWillChange.send() } }.store(in: &subs)
        motion.onPose = { [unowned self] t, q, seq in
            guard self.receiver.connected, self.drawnMode != SV.modeScreen else { return }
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
        viewSizeChanged()
        motion.start()
        receiver.start(port: SV.defaultPort, wifi: wifi)
    }

    // ---- InputSink ----
    func recentre() { motion.recentre() }
    func openSettings() { showSettings = true }

    func pointer(_ kind: UInt32, button: UInt32, at p: CGPoint, scroll: CGPoint, modifiers: UInt32) {
        var w = ByteWriter()
        w.u32(kind); w.u32(button); w.f32(Float(p.x)); w.f32(Float(p.y)); w.f32(Float(scroll.x)); w.f32(Float(scroll.y)); w.u32(modifiers)
        receiver.send(.pointer, w.data)
    }

    func key(usage: UInt32, down: Bool, modifiers: UInt32) {
        var w = ByteWriter()
        w.u32(usage); w.u32(down ? 1 : 0); w.u32(modifiers)
        receiver.send(.key, w.data)
    }

    func viewSizeChanged() {
        guard let v = view else { return }
        let scale = Float(v.contentScaleFactor), b = v.bounds.size
        geoLock.lock()
        geo = (UInt32(b.width * CGFloat(scale)), UInt32(b.height * CGFloat(scale)), scale)
        geoLock.unlock()
        motion.topLeft = v.window?.windowScene?.interfaceOrientation != .landscapeLeft
        receiver.resendHello()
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
    func makeUIView(context: Context) -> InputMTKView {
        let v = InputMTKView(frame: .zero, device: MTLCreateSystemDefaultDevice())
        v.colorPixelFormat = .bgra8Unorm
        v.preferredFramesPerSecond = 120
        v.framebufferOnly = ProcessInfo.processInfo.environment["SV_SNAPSHOT"] == nil
        DispatchQueue.main.async { model.start(view: v) }
        return v
    }
    func updateUIView(_ v: InputMTKView, context: Context) {}
}

private struct HideOverlays: ViewModifier {
    func body(content: Content) -> some View {
        if #available(iOS 16.0, *) { content.persistentSystemOverlays(.hidden) } else { content }
    }
}

struct ContentView: View {
    @EnvironmentObject var model: AppModel
    var body: some View {
        InnerView(rx: model.receiver)
    }
}

private struct InnerView: View {
    @EnvironmentObject var model: AppModel
    @ObservedObject var rx: Receiver
    var body: some View {
        ZStack(alignment: .top) {
            MetalView(model: model).ignoresSafeArea()
            if !rx.connected {
                VStack(spacing: 6) {
                    Text("StereoView").font(.headline)
                    Text("\(rx.status) · port \(rx.port)\(model.wifi ? " · USB or Wi-Fi" : " · USB")").font(.caption)
                    Text(model.effectiveMode == SV.modeScreen ? "Long press (two fingers): settings"
                                                              : "Long press: settings · double tap: recentre").font(.caption2).opacity(0.7)
                }
                .foregroundColor(.white).padding(10).background(Color.black.opacity(0.6)).cornerRadius(8).padding(.top, 12)
                .allowsHitTesting(false)
            }
        }
        .statusBarHidden()
        .modifier(HideOverlays())
        .sheet(isPresented: $model.showSettings) { SettingsView(rx: rx).environmentObject(model) }
        .alert("Pair with \(rx.pairing?.macName ?? "Mac")?", isPresented: Binding(get: { rx.pairing != nil }, set: { _ in }), // (answered by the buttons)
               presenting: rx.pairing) { _ in
            Button("Pair") { rx.answerPairing(true) }
            Button("Cancel", role: .cancel) { rx.answerPairing(false) }
        } message: { p in
            Text("The Mac shows a code. Pair only if it is\n\n\(p.code)\n\nThe Mac can then show its screen here and receive your touches and keys over Wi-Fi.")
        }
    }
}

struct SettingsView: View {
    @EnvironmentObject var m: AppModel
    @ObservedObject var rx: Receiver
    @Environment(\.dismiss) private var dismiss
    @State private var forgot = false
    var body: some View {
        NavigationView {
            Form {
                Section(footer: Text(modeFooter)) {
                    Picker("Mode", selection: $m.modeSetting) {
                        Text("Auto (as the Mac says)").tag(0)
                        Text("Headset, 3D").tag(Int(SV.modeHeadsetStereo))
                        Text("Headset, virtual screen").tag(Int(SV.modeHeadsetScreen))
                        Text("Screen (monitor)").tag(Int(SV.modeScreen))
                    }
                    Toggle("Touch and keyboard control the Mac", isOn: $m.touchInput)
                }
                Section("Virtual screen (headset)") {
                    row("Width", $m.vsWidth, 0.5...6, "%.1f m")
                    row("Distance", $m.vsDist, 0.5...6, "%.1f m")
                    Button("Recentre (look straight ahead)") { m.recentre() }
                }
                Section(header: Text("Wi-Fi"), footer: Text("USB always works. Over Wi-Fi a Mac must be paired once: both show a code to compare.")) {
                    Toggle("Allow Wi-Fi connections", isOn: $m.wifi)
                    HStack { Text("Paired Macs"); Spacer(); Text("\(forgot ? 0 : Pairings.shared.entries.count)").foregroundColor(.secondary) }
                    Button("Forget paired Macs", role: .destructive) { Pairings.shared.removeAll(); forgot = true }
                    if rx.connected { HStack { Text("Connected"); Spacer(); Text(rx.linkInfo).foregroundColor(.secondary) } }
                }
                Section("Viewer (lenses)") {
                    row("Lens distance (IPD)", $m.ipd, 50...75, "%.1f mm")
                    row("Screen to lens", $m.lensScreen, 25...60, "%.1f mm")
                    row("Distortion k1", $m.k1, 0...1, "%.2f")
                    row("Distortion k2", $m.k2, 0...1, "%.2f")
                    row("Lens height offset", $m.vOffset, -15...15, "%.1f mm")
                }
                Section("Content (headset 3D)") {
                    row("Field of view per eye", $m.fov, 40...120, "%.0f°")
                    Toggle("Half side-by-side (squeezed)", isOn: $m.squeezed)
                }
                Section("Screen") {
                    row("Pixel density (0 = auto)", $m.ppi, 0...600, "%.0f ppi")
                }
                Section {
                    Button("Reset to defaults") {
                        m.ipd = 64; m.lensScreen = 39; m.k1 = 0.34; m.k2 = 0.55; m.fov = 90; m.vOffset = 0; m.squeezed = true
                        m.vsWidth = 2.3; m.vsDist = 2.0; m.ppi = 0; m.modeSetting = 0; m.touchInput = true
                    }
                }
            }
            .navigationTitle("StereoView")
            .toolbar { Button("Done") { m.renderer?.screenMeters = m.screenMeters; dismiss() } }
        }
        .navigationViewStyle(.stack)
    }
    private var modeFooter: String {
        let now: String
        switch m.effectiveMode {
        case SV.modeScreen: now = "screen"
        case SV.modeHeadsetScreen: now = "headset, virtual screen"
        default: now = "headset, 3D"
        }
        return "Now: \(now). Screen: full screen without lenses, for an iPad or a phone used as a monitor; touches and keys go to the Mac. "
            + "In Screen mode the settings open with a two-finger long press."
    }
    private func row(_ title: String, _ v: Binding<Double>, _ r: ClosedRange<Double>, _ fmt: String) -> some View {
        VStack(alignment: .leading) {
            HStack { Text(title); Spacer(); Text(String(format: fmt, v.wrappedValue)).monospacedDigit() }
            Slider(value: v, in: r)
        }
    }
}
