// The Metal view with the device's gestures and keyboard.
// Headset modes: double tap = recentre, long press = settings.
// Screen mode with input on (the Mac accepts it): tap = click, two-finger tap (or a mouse's right button) = right click,
// drag = drag, two-finger drag (or a trackpad / mouse wheel) = scroll, iPad pointer hover = move, hardware keyboard =
// keys. Two-finger long press = settings in every mode.
import MetalKit
import UIKit

protocol InputSink: AnyObject {
    var inputEnabled: Bool { get }
    func recentre()
    func openSettings()
    func pointer(_ kind: UInt32, button: UInt32, at p: CGPoint, scroll: CGPoint, modifiers: UInt32)
    func key(usage: UInt32, down: Bool, modifiers: UInt32)
    func viewSizeChanged()
}

final class InputMTKView: MTKView, UIGestureRecognizerDelegate {
    weak var sink: InputSink?
    /// picture size in pixels (the Renderer's), to map points to the aspect-fit picture
    var pictureSize: () -> CGSize = { .zero }
    private var lastScroll = CGPoint.zero
    private var lastSize = CGSize.zero

    override init(frame: CGRect, device: MTLDevice?) {
        super.init(frame: frame, device: device)
        setup()
    }
    required init(coder: NSCoder) { super.init(coder: coder); setup() }

    private func setup() {
        isMultipleTouchEnabled = true
        let tap = UITapGestureRecognizer(target: self, action: #selector(onTap(_:)))
        let dtap = UITapGestureRecognizer(target: self, action: #selector(onDoubleTap(_:)))
        dtap.numberOfTapsRequired = 2
        let tap2 = UITapGestureRecognizer(target: self, action: #selector(onTwoFingerTap(_:)))
        tap2.numberOfTouchesRequired = 2
        let rclick = UITapGestureRecognizer(target: self, action: #selector(onTwoFingerTap(_:)))
        rclick.buttonMaskRequired = .secondary
        let press = UILongPressGestureRecognizer(target: self, action: #selector(onLongPress(_:)))
        press.minimumPressDuration = 0.6
        let press2 = UILongPressGestureRecognizer(target: self, action: #selector(onSettingsPress(_:)))
        press2.numberOfTouchesRequired = 2
        press2.minimumPressDuration = 0.8
        let pan = UIPanGestureRecognizer(target: self, action: #selector(onPan(_:)))
        pan.minimumNumberOfTouches = 1
        pan.maximumNumberOfTouches = 1
        let pan2 = UIPanGestureRecognizer(target: self, action: #selector(onScroll(_:)))
        pan2.minimumNumberOfTouches = 2
        pan2.maximumNumberOfTouches = 2
        pan2.allowedScrollTypesMask = .all
        let hover = UIHoverGestureRecognizer(target: self, action: #selector(onHover(_:)))
        for g in [tap, dtap, tap2, rclick, press, press2, pan, pan2, hover] as [UIGestureRecognizer] {
            g.delegate = self
            addGestureRecognizer(g)
        }
    }

    func gestureRecognizer(_ g: UIGestureRecognizer, shouldRecognizeSimultaneouslyWith o: UIGestureRecognizer) -> Bool {
        // taps and double taps both fire (a double tap is two clicks on the Mac); the rest are exclusive
        (g is UITapGestureRecognizer && o is UITapGestureRecognizer) || g is UIHoverGestureRecognizer || o is UIHoverGestureRecognizer
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.size != lastSize { lastSize = bounds.size; sink?.viewSizeChanged() }
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window != nil { becomeFirstResponder() }
    }
    override var canBecomeFirstResponder: Bool { true }

    /// a point in the view -> the picture (0..1), using the aspect-fit rectangle the shader draws
    private func picturePoint(_ p: CGPoint) -> CGPoint {
        let ps = pictureSize(), b = bounds.size
        guard ps.width > 0, ps.height > 0, b.width > 0, b.height > 0 else { return CGPoint(x: p.x / max(b.width, 1), y: p.y / max(b.height, 1)) }
        let pa = ps.width / ps.height, va = b.width / b.height
        var r = CGRect(origin: .zero, size: b)
        if va > pa { r.size.width = b.height * pa; r.origin.x = (b.width - r.size.width) / 2 } else { r.size.height = b.width / pa; r.origin.y = (b.height - r.size.height) / 2 }
        return CGPoint(x: min(max((p.x - r.minX) / r.width, 0), 1), y: min(max((p.y - r.minY) / r.height, 0), 1))
    }

    /// view points -> picture pixels (for scroll distances)
    private var pixelsPerPoint: CGFloat {
        let ps = pictureSize(), b = bounds.size
        guard ps.width > 0, b.width > 0, b.height > 0 else { return 1 }
        return max(ps.width / b.width, ps.height / b.height)
    }

    private func mods(_ f: UIKeyModifierFlags) -> UInt32 {
        var m: UInt32 = 0
        if f.contains(.shift) { m |= SV.keyShift }
        if f.contains(.control) { m |= SV.keyCtrl }
        if f.contains(.alternate) { m |= SV.keyAlt }
        if f.contains(.command) { m |= SV.keyCmd }
        if f.contains(.alphaShift) { m |= SV.keyCaps }
        return m
    }

    private var input: Bool { sink?.inputEnabled ?? false }

    /// SV_DEBUG_INPUT=1: log the gestures (tests)
    private let debug = ProcessInfo.processInfo.environment["SV_DEBUG_INPUT"] == "1"

    @objc private func onTap(_ g: UITapGestureRecognizer) {
        if debug { NSLog("[StereoView] tap at %@, input %d", "\(g.location(in: self))", input ? 1 : 0) }
        guard input, g.state == .ended else { return }
        let p = picturePoint(g.location(in: self)), m = mods(g.modifierFlags)
        sink?.pointer(SV.ptrDown, button: 0, at: p, scroll: .zero, modifiers: m)
        sink?.pointer(SV.ptrUp, button: 0, at: p, scroll: .zero, modifiers: m)
    }

    @objc private func onDoubleTap(_ g: UITapGestureRecognizer) {
        if !input && g.state == .ended { sink?.recentre() }
    }

    @objc private func onTwoFingerTap(_ g: UITapGestureRecognizer) {
        guard input, g.state == .ended else { return }
        let p = picturePoint(g.location(in: self)), m = mods(g.modifierFlags)
        sink?.pointer(SV.ptrDown, button: 1, at: p, scroll: .zero, modifiers: m)
        sink?.pointer(SV.ptrUp, button: 1, at: p, scroll: .zero, modifiers: m)
    }

    @objc private func onLongPress(_ g: UILongPressGestureRecognizer) {
        if !input && g.state == .began { sink?.openSettings() }
    }

    @objc private func onSettingsPress(_ g: UILongPressGestureRecognizer) {
        if g.state == .began { sink?.openSettings() }
    }

    @objc private func onPan(_ g: UIPanGestureRecognizer) {
        if debug && g.state != .changed { NSLog("[StereoView] pan %d at %@, input %d", g.state.rawValue, "\(g.location(in: self))", input ? 1 : 0) }
        guard input else { return }
        let loc = g.location(in: self), m = mods(g.modifierFlags)
        switch g.state {
        case .began:
            let t = g.translation(in: self)
            sink?.pointer(SV.ptrDown, button: 0, at: picturePoint(CGPoint(x: loc.x - t.x, y: loc.y - t.y)), scroll: .zero, modifiers: m)
            sink?.pointer(SV.ptrDrag, button: 0, at: picturePoint(loc), scroll: .zero, modifiers: m)
        case .changed:
            sink?.pointer(SV.ptrDrag, button: 0, at: picturePoint(loc), scroll: .zero, modifiers: m)
        case .ended, .cancelled, .failed:
            sink?.pointer(SV.ptrUp, button: 0, at: picturePoint(loc), scroll: .zero, modifiers: m)
        default: break
        }
    }

    @objc private func onScroll(_ g: UIPanGestureRecognizer) {
        guard input else { return }
        let t = g.translation(in: self)
        if g.state == .began { lastScroll = .zero }
        guard g.state == .began || g.state == .changed else { return }
        let d = CGPoint(x: (t.x - lastScroll.x) * pixelsPerPoint, y: (t.y - lastScroll.y) * pixelsPerPoint)
        lastScroll = t
        if d != .zero { sink?.pointer(SV.ptrScroll, button: 0, at: picturePoint(g.location(in: self)), scroll: d, modifiers: mods(g.modifierFlags)) }
    }

    @objc private func onHover(_ g: UIHoverGestureRecognizer) {
        guard input, g.state == .began || g.state == .changed else { return }
        sink?.pointer(SV.ptrMove, button: 0, at: picturePoint(g.location(in: self)), scroll: .zero, modifiers: mods(g.modifierFlags))
    }

    // hardware keyboard (iPad): keys go to the Mac while input is on
    private func handle(_ presses: Set<UIPress>, down: Bool) -> Bool {
        guard input else { return false }
        var used = false
        for p in presses {
            guard let k = p.key else { continue }
            sink?.key(usage: UInt32(k.keyCode.rawValue), down: down, modifiers: mods(k.modifierFlags))
            used = true
        }
        return used
    }
    override func pressesBegan(_ presses: Set<UIPress>, with e: UIPressesEvent?) {
        if !handle(presses, down: true) { super.pressesBegan(presses, with: e) }
    }
    override func pressesEnded(_ presses: Set<UIPress>, with e: UIPressesEvent?) {
        if !handle(presses, down: false) { super.pressesEnded(presses, with: e) }
    }
    override func pressesCancelled(_ presses: Set<UIPress>, with e: UIPressesEvent?) {
        if !handle(presses, down: false) { super.pressesCancelled(presses, with: e) }
    }
}
