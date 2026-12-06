# StereoView

A Mac's picture on an iPhone or iPad, over the USB cable or Wi-Fi. The Mac encodes with VideoToolbox (low-latency
H.264) and streams; the app decodes and shows it in one of three modes:

- **Headset, 3D**: the phone in a phone VR viewer (Cardboard style), lens correction, side-by-side stereo, head pose
  back to the Mac. First client: the PES6 port (`PES6_STEREOVIEW`). No timewarp yet (each frame carries the pose it
  was rendered with, so it can be added).
- **Headset, virtual screen**: the phone in the viewer, the picture as a flat screen fixed in space (size, distance,
  recentre).
- **Screen**: plain full screen, aspect fit, no lenses: an iPad (or an old tablet, or a phone) as a monitor. Touches
  and a hardware keyboard control the Mac.

`stereoview-display` (Mac) makes an **extra monitor that exists only on the device** (a virtual display), or mirrors a
display or a window, and sends it there. Protocol version 2 (`common/sv_protocol.h`); PES6's version-1 sender still
works with the new app (USB).

```
stereoview/
  common/sv_protocol.h   the wire protocol (versioned, documented in the header: messages, handshake, sealing)
  mac/                   libstereoview.a: sender library (C API, sv_sender.h), usbmux client, Wi-Fi transport
                         (sv_wifi.h: Bonjour + pairing + sealed link, sv_crypto.c); sv_test (test tool);
                         stereoview-display (stereoview_display.m, CGVirtualDisplay.h: private API declarations)
  ios/                   the app (SwiftUI + Metal, iPhone + iPad + Mac Catalyst), StereoView.xcodeproj (from
                         project.yml by xcodegen)
```

## Requirements

- **Mac**: macOS 13 or later (ScreenCaptureKit), Apple silicon or Intel with a hardware H.264 encoder. Built and
  tested on macOS 27. The virtual display uses `CGVirtualDisplay`, a **private** macOS API (as DeskPad and BetterDisplay
  do): a macOS update can break it; `--mirror` / `--window` do not depend on it.
- **iOS / iPadOS 15.0 or later** (iPhone 6s / SE 1 and later; iPad Air 2, iPad mini 4, iPad 5th gen, every iPad Pro).
  15.0 is the oldest target Xcode 27 can build for (its SDK's minimum); older tablets (iPad Air 1, mini 2/3, stuck on
  iOS 12) would need an older Xcode and a UIKit rewrite of the SwiftUI app: not done. Installing on an iOS 15/16 device
  from Xcode 27 may need that iOS version's device support files (Xcode tells you).
- Xcode 15+ with an Apple ID (a free one works, the app then has to be re-signed every 7 days).

## Setup of the app (once)

1. **Xcode account**: open Xcode → Settings → Accounts → `+` → Apple ID, sign in (a free Apple ID is enough).
2. **Open the app project**: `stereoview/ios/StereoView.xcodeproj`. Select the `StereoView` target → Signing &
   Capabilities → Team: your Apple ID (Personal Team). If Xcode says the bundle identifier is taken, change
   `it.paustian.stereoview` to something of your own.
3. **iPhone / iPad**: connect it with the cable, unlock it, answer **Trust** to "Trust this computer?".
   Turn on **Developer Mode**: Settings → Privacy & Security → Developer Mode → on, restart, confirm.
4. In Xcode pick the device as the run destination (top bar) and press **Run** (⌘R).
   The first time iOS blocks the app: Settings → General → VPN & Device Management → your Apple ID → Trust.
5. **Free account**: the app stops opening after 7 days. Connect the device and press Run again to re-sign it.
6. The first time the app runs, iOS asks to allow **Local Network** access: allow it (needed for Wi-Fi; USB works
   without it). Settings → Privacy & Security → Local Network → StereoView, if you said no.

`project.yml` keeps `DEVELOPMENT_TEAM: ""`: if you regenerate the project with `xcodegen`, pick your Team again in
Xcode (Signing & Capabilities) afterwards.

## The Mac as an extra monitor on the device: `stereoview-display`

```sh
make -C stereoview/mac                        # builds stereoview/mac/build/stereoview-display
stereoview/mac/build/stereoview-display       # then open the app on the device and connect the cable
```

- Start the app on the device. With the cable the Mac finds it by itself. A new display appears in System Settings →
  Displays, sized for the device: its pixels as the device is held, HiDPI (like a Retina Mac) when the device's screen
  is 2x/3x. Rotate an iPad and the display turns with it (same display, new mode: its windows stay). Arrange it in System
  Settings → Displays like any monitor; macOS remembers where.
- **Ctrl-C** (or Quit in its `SV` menu-bar item) removes the display; windows on it move back to the Mac's screen.
  If the process is killed, macOS removes the display as well.
- The app goes into **Screen** mode by itself (the Mac announces it); on the device: long press with **two fingers** →
  settings (mode, touch input, Wi-Fi). In Screen mode:
  **tap** = click (two quick taps = double click), **drag** = drag, **two-finger drag** = scroll (the content follows
  the fingers), **two-finger tap** = right click; an iPad's trackpad / mouse: pointer, clicks, right button, scrolling;
  an iPad's **hardware keyboard** types on the Mac (iPadOS keeps a few system shortcuts for itself, e.g. ⌘-Tab, ⌘-H,
  Globe keys).
- **Headset**: `stereoview-display --headset` (default 1920x1080) or `--headset 2560x1440`: a display of that size,
  shown as a virtual screen in the viewer. On the device: Settings → Mode → "Headset, virtual screen" works with any
  sender; width and distance of the screen in the settings; double tap recentres (look straight ahead first). If the
  device itself is set to a headset mode, `stereoview-display` makes the headset size without `--headset`.
- **Mirroring** instead of a new display: `--mirror` (the main display), `--mirror ID`, `--window ID` or
  `--window NAME` (an app name or a title; `--list` shows displays, windows and devices). The picture is scaled to fit
  the device. Touch input lands on the mirrored display / window.
- Only changed pictures are sent (ScreenCaptureKit delivers a frame only when the screen changed); a still screen is
  sent twice more to sharpen (the low-latency encoder improves a still picture over a few frames), and again when the
  device needs a keyframe. A still desktop costs ~nothing; typing and scrolling 0.3–3 Mbit/s; full-screen video up to
  the cap (`--bitrate`, default 20000 kbit/s).
- Other options: `--size WxH` (points), `--hidpi` / `--no-hidpi`, `--fps N`, `--no-input`, `--no-wifi`, `--no-usb`,
  `--no-menu`, `-v` (link, latency every 5 s), `--demo` (a moving test window on the virtual display that logs clicks;
  injected keys are caught by an event tap and never reach other apps).

### Permissions on the Mac (once)

macOS asks on the first run; the permission belongs to the app you start `stereoview-display` from (Terminal, iTerm,
…), not to the tool:

- **Screen Recording** (System Settings → Privacy & Security → Screen & System Audio Recording → turn on your terminal
  app, then quit and reopen it). Without it there is no picture (the tool says so).
- **Accessibility** (System Settings → Privacy & Security → Accessibility → your terminal app), only for touch and
  keyboard input. Without it the picture works and touches are ignored; the tool notices when you grant it.

### Wi-Fi

USB needs nothing. For Wi-Fi (a tablet on the move, not cabled; Mac and device on the same network, or the Mac's
Internet Sharing / a phone hotspot both join):

1. Pair once: `stereoview-display --pair` (or `--pair iPad` to pick a device by name) with the app open. The device
   asks "Pair with <Mac>?" and shows a six-digit code; the Terminal shows a code too. **Only if they are the same**:
   tap Pair on the device and type `y` on the Mac.
2. From then on plain `stereoview-display` connects to the paired device over Wi-Fi when there is no cable.
   `stereoview-display --forget NAME` / `--forget all` (Mac) and Settings → "Forget paired Macs" (device) undo it.

Security: the device advertises itself with Bonjour; the Mac never contacts a device it has not paired with (unless
`--pair`). Every Wi-Fi connection runs a handshake (fresh X25519 keys, a commitment against a man in the middle, the
stored pairing key as the second factor) and then everything is encrypted and authenticated (AES-128-CTR +
HMAC-SHA256), so someone else on the same Wi-Fi can neither see the screen nor inject input nor pose as the device.
A pairing request from an unknown Mac always needs a tap on the device; a refused Mac is ignored for a minute. USB
links (the device sees them as coming from itself) are trusted and plain, as in version 1. Settings → "Allow Wi-Fi
connections" off: the device stops advertising and refuses network links.

### Limits

- Private API: `CGVirtualDisplay` may change in a macOS update. Observed on macOS 27: the display's process must run
  the AppKit event loop (stereoview-display does) to see its own mode; macOS offers no HiDPI mode narrower than about
  1024 points (an iPhone's 852 x 393 points): then the display is made at the device's pixels at 1x.
- Wi-Fi latency and quality depend on the network; a busy or 2.4 GHz network adds delay and drops. USB is steadier.
- The device decodes what the Mac sends at its native size: an iPad Pro's 2732 x 2048 is fine for H.264 on recent
  iPads; on old ones (A8/A8X) 2048 x 1536 at 60 fps may be the limit (`--no-hidpi --size` or `--fps 30`).
- Text sharpness is H.264 4:2:0 at the device's pixels: fine for reading and coding, colour fringes on small coloured
  text.
- In the headset modes there is no input from the device (use the Mac's keyboard and trackpad).
- The cursor is drawn into the picture (ScreenCaptureKit), so it lags like the picture.

## Use in the headset (PES6 and side-by-side content)

## Use

- Start the app on the iPhone (it keeps the screen awake), put the phone in the viewer, connect the cable to the Mac.
- No network setup: the Mac reaches the app through the USB cable (usbmuxd). The app waits on TCP port 41750.
- In the app: **double tap** = recentre the view (look straight ahead first); **long press** = settings.
- Settings: mode (Auto follows the Mac: PES6 = headset 3D), lens distance (IPD), screen-to-lens distance, distortion
  k1/k2 (Cardboard v2-like defaults 0.34/0.55), lens height, field of view per eye (90°), half side-by-side (squeezed)
  on/off, virtual screen width and distance for flat content (2.3 m at 2 m ≈ 60°; it has the right parallax for that
  distance), pixel density. With no stream the app shows a grid through the lenses: adjust until its lines look
  straight.

### With PES6

Needs a build of `PES 6.app` that includes StereoView (the next app update). Either add these lines to
`~/Library/Application Support/PES6 Recomp/settings.txt`:

```
PES6_STEREO=sbs
PES6_STEREOVIEW=1
PES6_CAM=player1st
PES6_LOCK=0:auto
```

(in the panel: Grafica → "3D stereoscopico" = Affiancato, "Visore iPhone" = Acceso, "Telecamera della partita" = Prima
persona; Controlli → "Controlla un solo giocatore" = Sì), or start it once from Terminal:
`PES6_STEREO=sbs PES6_STEREOVIEW=1 PES6_CAM=player1st PES6_LOCK=0:auto "PES 6.app/Contents/MacOS/PES6"`.

- `PES6_STEREO=sbs` makes the side-by-side picture (docs/GAME_CAMERA.md §9); `PES6_STEREOVIEW=1` streams the
  presented picture (1920×1080 by default, `PES6_STEREOVIEW_SIZE=WxH`) to the phone. It needs the low-latency or the
  in-between-frames presenter and turns low latency on by itself when `PES6_INTERP` is off. Pictures without eye views
  (menus, movies, results) are sent flat (`SV_LAYOUT_MONO`) and shown as a screen in front of you.
- In first person (`PES6_CAM=player1st`, or "First person" in the game's camera menu) the head turns the view
  relative to the view's calm base direction, adding to the right stick (which looks around too); by default comfortably (`PES6_HEADLOOK=comfort`: half the head's turn, at most 45°,
  small movements ignored; `=free` 1:1, `=off`). The left stick is relative to the view (up = forward on the screen;
  `PES6_CAM_STICK=goal` = towards the goal you attack). `PES6_LOCK=0:auto` (panel "Control one player only") keeps
  you on one player. docs/GAME_CAMERA.md §11.
- Other cameras: the picture is streamed, the head pose is not used.
- When the Mac side stops (the game quits), the app drops the last picture and shows the alignment grid again.
- `PES6_STEREO_DEPTH` sets the depth; `PES6_STEREO_IPD=0.064` (a real eye distance) is worth trying in a viewer.

### With any side-by-side content

The library is independent of PES6: link `mac/build/libstereoview.a` (`make -C stereoview/mac`) and call

```c
#include "sv_sender.h"
sv_ctx *sv = sv_open(NULL);                              // USB; env SV_HOST=127.0.0.1 adds a TCP target (plain:
                                                         // the app only accepts plain links from itself / USB)
sv_send_frame_bgra(sv, pixels, w, h, stride, &pose);     // or sv_send_frame_pixbuf(sv, cvPixelBuffer, &pose)
sv_pose p; if (sv_get_head_pose(sv, &p)) sv_pose_yaw_pitch(&p, &yaw, &pitch);
```

Frameworks: CoreFoundation, CoreMedia, CoreVideo, VideoToolbox. The content must be half side-by-side (left eye in
the left half) or `layout = SV_LAYOUT_MONO` (shown as a flat virtual screen that stays put when the head turns);
`sv_set_layout(sv, SV_LAYOUT_MONO)` switches it for the next pictures (the switch starts with a keyframe whose CONFIG
carries the layout).

Version 2 additions (all optional, `sv_config` zero = as before): `sv_set_mode()` announces the content mode (and
whether the Mac takes input); `cfg.on_message` receives POINTER / KEY; `sv_get_hello2()` gives the device's drawing
size, scale and chosen mode; `sv_wants_frame()` says a keyframe is due (for senders that only send changes);
`cfg.transport = sv_wifi_transport(&w)` adds Wi-Fi (then also link `sv_wifi.c` and `sv_crypto.c`: no extra
frameworks, `libstereoview.a` has them). PES6 compiles only `sv_sender.c` + `usbmux.c`: USB only, unchanged.

## Tests without an iPhone

```sh
make -C stereoview/mac
stereoview/mac/build/sv_test recv --png /tmp/rx.png --yaw 30 &   # a fake phone on 127.0.0.1:41750
stereoview/mac/build/sv_test send --seconds 10                   # a test pattern; prints encode and end-to-end times
```

The iOS app also builds for Mac Catalyst (a desktop test bench with a fake head sweep; `SV_SNAPSHOT=/tmp/s.png`
saves the drawn screen; `SV_TEST_AUTOPAIR=1` accepts Wi-Fi pairings without asking, Catalyst only;
`SV_DEBUG_INPUT=1` logs gestures): run the `StereoView` scheme with "My Mac (Mac Catalyst)", then `sv_test send`.

Version 2 / stereoview-display without a device:

```sh
stereoview/mac/build/sv_test recv --screen 2048x1536@2 --input 0.5,0.5 &        # a fake iPad in Screen mode that
SV_HOST=127.0.0.1 stereoview/mac/build/stereoview-display --no-usb --no-wifi --demo -v --seconds 12
# taps, double-taps, drags, scrolls and presses 'a': the demo window logs the clicks, the key is caught and logged
system_profiler SPDisplaysDataType | grep -A3 StereoView   # while it runs: the display; after Ctrl-C: gone
```

With the Catalyst app instead of `sv_test recv`: the same with `SV_HOST=127.0.0.1` (plain, like USB), or without it
and `--pair` (Bonjour, handshake, sealed: the Catalyst app advertises itself like a device).

## Measured (loopback on the Mac, M-series, 1920×1080 at 60 fps, 6/12; v2 rows 6/12 too)

| path | encode | decode | end-to-end (send → on screen, via SHOWN) |
|---|---|---|---|
| `sv_test send` → `sv_test recv` (no display) | 6.5 ms | 1.6 ms | 11 ms avg |
| `sv_test send` → the app (Mac Catalyst, 60 Hz window) | 8.8 ms | 2.1 ms | 33 ms avg (26 ms in mono) |

The second includes waiting for the next display refresh and the GPU pass. The first second after connecting is
slower (encoder start, max ~560 ms). Not measured yet: the USB link and an iPhone's decoder and display.

stereoview-display, steady state (after the first ~5 s, whose start-up frames reach ~200 ms), screen update →
ScreenCaptureKit (its display time) + submit → on the receiver's screen (SHOWN):

| path | capture | submit → shown | total |
|---|---|---|---|
| virtual display 1278x588 HiDPI (2556x1176 px) → `sv_test recv` (decode only) | 0.5–1.5 ms | 12.7 ms | ~14 ms |
| virtual display 1280x590 HiDPI (2560x1180 px) → app (Catalyst, 60 Hz, Screen mode) | 0.3 ms | 23.8 ms | ~24 ms |
| the same over the Wi-Fi path (Bonjour, handshake, sealed; here through loopback) | 0.7 ms | 23.0 ms | ~24 ms |
| headset virtual screen 1920x1080 → app (Catalyst, lens pass) | — | 22.0 ms (run avg) | — |

Not measured: the real Wi-Fi and USB links and a device's decoder and display (expect a few ms more on USB, more and
less steady on Wi-Fi). ScreenCaptureKit's own compositing delay before its display time is not in the numbers.

## Design notes

- **Transport**: the phone listens; the Mac connects through `/var/run/usbmuxd` (`mac/usbmux.c`, the peertalk way:
  `ListDevices`, then `Connect` to the device's port; the socket then carries plain TCP). `SV_HOST` adds a TCP host.
- **Latency first**: H.264 with VideoToolbox's low-latency rate control, real time, no B-frames, keyframe every 2 s;
  at most 2 frames in the encoder, newer frames are dropped rather than queued; TCP_NODELAY; the phone decodes in
  real-time mode and draws the newest frame at the next refresh.
- **Lens correction**: one full-screen Metal pass; per pixel the tan-angle from the lens centre is scaled by
  `1 + k1 r² + k2 r⁴` (barrel pre-distortion for the viewer's pincushion lenses).
- **Head pose**: Core Motion device motion at 100 Hz, converted to x right / y up / −z forward, yaw recentred.
- **Virtual screen**: per pixel a ray from each eye (±IPD/2, rotated by the head pose) to the plane at the chosen
  distance: the screen stays put and has the parallax of its distance.
- **Virtual display**: `CGVirtualDisplay` (descriptor: max pixels = the mode's pixels, a physical size at 110 points
  per inch, else macOS picks a 1x mode), ScreenCaptureKit in 4:2:0 (what the encoder takes) with the cursor, frames
  only on change; input with `CGEventPost` at the HID level, mapped to the captured display's bounds (or the window's
  frame); HID usage → macOS key code table.
- **Transport v2**: Wi-Fi = the same TCP stream as USB, wrapped (see the protocol header). The Mac's
  `sv_wifi.c` browses Bonjour with `dns_sd` and keeps pairings in `~/Library/Application Support/StereoView/pairings`
  (mode 0600); the app keeps them in its own container.
- **Measuring**: the phone answers each shown frame with SHOWN; the Mac logs encode time and end-to-end time
  (`SV_VERBOSE=1`, PES6 does it by default).
