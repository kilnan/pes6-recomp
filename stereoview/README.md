# StereoView

Stereo 3D from a Mac to an iPhone in a phone VR viewer (Cardboard style), over the USB cable. The Mac encodes the
picture with VideoToolbox and streams it; the iPhone app decodes it, corrects for the lenses and sends the head pose
back. First client: the PES6 port (`PES6_STEREOVIEW`). Version 1: no timewarp yet (each frame already carries the pose
it was rendered with, so it can be added).

```
stereoview/
  common/sv_protocol.h   the wire protocol (versioned, documented in the header)
  mac/                   libstereoview.a: sender library (C API, sv_sender.h) + usbmux client; sv_test (test tool)
  ios/                   the iPhone app (SwiftUI + Metal), StereoView.xcodeproj (from project.yml by xcodegen)
```

## Setup (once)

1. **Xcode account**: open Xcode → Settings → Accounts → `+` → Apple ID, sign in (a free Apple ID is enough).
2. **Open the app project**: `stereoview/ios/StereoView.xcodeproj`. Select the `StereoView` target → Signing &
   Capabilities → Team: your Apple ID (Personal Team). If Xcode says the bundle identifier is taken, change
   `it.paustian.stereoview` to something of your own.
3. **iPhone**: connect it with the cable, unlock it, answer **Trust** to "Trust this computer?".
   Turn on **Developer Mode**: Settings → Privacy & Security → Developer Mode → on, restart, confirm.
4. In Xcode pick your iPhone as the run destination (top bar) and press **Run** (⌘R).
   The first time iOS blocks the app: Settings → General → VPN & Device Management → your Apple ID → Trust.
5. **Free account**: the app stops opening after 7 days. Connect the phone and press Run again to re-sign it.

## Use

- Start the app on the iPhone (it keeps the screen awake), put the phone in the viewer, connect the cable to the Mac.
- No network setup: the Mac reaches the app through the USB cable (usbmuxd). The app waits on TCP port 41750.
- In the app: **double tap** = recentre the view (look straight ahead first); **long press** = settings.
- Settings: lens distance (IPD), screen-to-lens distance, distortion k1/k2 (Cardboard v2-like defaults 0.34/0.55),
  lens height, field of view per eye (90°), half side-by-side (squeezed) on/off, flat-screen size for mono content,
  pixel density. With no stream the app shows a grid through the lenses: adjust until its lines look straight.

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
sv_ctx *sv = sv_open(NULL);                              // USB; env SV_HOST=127.0.0.1 adds a TCP target
sv_send_frame_bgra(sv, pixels, w, h, stride, &pose);     // or sv_send_frame_pixbuf(sv, cvPixelBuffer, &pose)
sv_pose p; if (sv_get_head_pose(sv, &p)) sv_pose_yaw_pitch(&p, &yaw, &pitch);
```

Frameworks: CoreFoundation, CoreMedia, CoreVideo, VideoToolbox. The content must be half side-by-side (left eye in
the left half) or `layout = SV_LAYOUT_MONO` (shown as a flat virtual screen that stays put when the head turns);
`sv_set_layout(sv, SV_LAYOUT_MONO)` switches it for the next pictures (the switch starts with a keyframe whose CONFIG
carries the layout).
A screen/window mirroring tool is planned, not in this version.

## Tests without an iPhone

```sh
make -C stereoview/mac
stereoview/mac/build/sv_test recv --png /tmp/rx.png --yaw 30 &   # a fake phone on 127.0.0.1:41750
stereoview/mac/build/sv_test send --seconds 10                   # a test pattern; prints encode and end-to-end times
```

The iOS app also builds for Mac Catalyst (a desktop test bench with a fake head sweep; `SV_SNAPSHOT=/tmp/s.png`
saves the drawn screen): run the `StereoView` scheme with "My Mac (Mac Catalyst)", then `sv_test send`.

## Measured (loopback on the Mac, M-series, 1920×1080 at 60 fps, 6/12)

| path | encode | decode | end-to-end (send → on screen, via SHOWN) |
|---|---|---|---|
| `sv_test send` → `sv_test recv` (no display) | 6.5 ms | 1.6 ms | 11 ms avg |
| `sv_test send` → the app (Mac Catalyst, 60 Hz window) | 8.8 ms | 2.1 ms | 33 ms avg (26 ms in mono) |

The second includes waiting for the next display refresh and the GPU pass. The first second after connecting is
slower (encoder start, max ~560 ms). Not measured yet: the USB link and an iPhone's decoder and display.

## Design notes

- **Transport**: the phone listens; the Mac connects through `/var/run/usbmuxd` (`mac/usbmux.c`, the peertalk way:
  `ListDevices`, then `Connect` to the device's port; the socket then carries plain TCP). `SV_HOST` adds a TCP host.
- **Latency first**: H.264 with VideoToolbox's low-latency rate control, real time, no B-frames, keyframe every 2 s;
  at most 2 frames in the encoder, newer frames are dropped rather than queued; TCP_NODELAY; the phone decodes in
  real-time mode and draws the newest frame at the next refresh.
- **Lens correction**: one full-screen Metal pass; per pixel the tan-angle from the lens centre is scaled by
  `1 + k1 r² + k2 r⁴` (barrel pre-distortion for the viewer's pincushion lenses).
- **Head pose**: Core Motion device motion at 100 Hz, converted to x right / y up / −z forward, yaw recentred.
- **Measuring**: the phone answers each shown frame with SHOWN; the Mac logs encode time and end-to-end time
  (`SV_VERBOSE=1`, PES6 does it by default).
