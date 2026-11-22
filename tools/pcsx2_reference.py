#!/usr/bin/env python3
"""Reference run on PCSX2 (user's own BIOS + disc): launch it with a private data directory, poll EE memory over
the PINE socket, write a timeline of overlay-slot contents and a few game words, then quit the emulator.

usage: pcsx2_reference.py <project_root> [seconds=70]
Needs PCSX2 to have been opened once by hand (macOS asks to confirm apps downloaded from the internet).
Writes work/pcsx2-data/reference_timeline.txt. Never leaves PCSX2 running."""
import sys, os, socket, struct, subprocess, time, glob, tempfile, signal
root = os.path.abspath(sys.argv[1]); secs = float(sys.argv[2]) if len(sys.argv) > 2 else 70
data = os.path.join(root, "work/pcsx2-data")
iso = glob.glob(os.path.join(root, "disc/*.iso"))[0]
exe = "/Applications/PCSX2.app/Contents/MacOS/PCSX2"
p = subprocess.Popen([exe, "-datapath", data, "-batch", "-fastboot", "-nofullscreen", iso],
                     stdout=open(os.path.join(data, "stdout.log"), "w"), stderr=subprocess.STDOUT)
def sock_path():
    for d in (os.environ.get("TMPDIR", ""), tempfile.gettempdir(), "/tmp"):
        for n in ("pcsx2.sock", "pcsx2.sock.28011"):
            q = os.path.join(d, n)
            if os.path.exists(q): return q
def rd32(s, addr):
    s.sendall(struct.pack("<IBI", 9, 2, addr))
    b = b""
    while len(b) < 9:
        c = s.recv(9 - len(b))
        if not c: raise IOError("closed")
        b += c
    ln, res, val = struct.unpack("<IBI", b)
    return val if res == 0 else None
out = open(os.path.join(data, "reference_timeline.txt"), "w")
def log(m):
    out.write(m + "\n"); out.flush(); print(m, flush=True)
t0 = time.time(); s = None; last = None
try:
    while time.time() - t0 < secs and p.poll() is None:
        if s is None:
            q = sock_path()
            if q:
                try:
                    s = socket.socket(socket.AF_UNIX); s.connect(q); log("%.1fs PINE connected %s" % (time.time() - t0, q))
                except OSError:
                    s = None
            time.sleep(0.25); continue
        try:
            n = rd32(s, 0x533030); tab = rd32(s, 0x533034); vb = rd32(s, 0x3E9830)
            row = []
            if n and tab and n <= 16 and 0x100000 <= tab < 0x2000000:
                for i in range(n):
                    base = rd32(s, tab + 16 * i); ident = rd32(s, tab + 16 * i + 8); st = rd32(s, tab + 16 * i + 12)
                    hdr = rd32(s, base) if base and base < 0x2000000 else 0
                    mw = rd32(s, base + 4) if hdr == 0x336F574D else None
                    row.append((ident, (st or 0) & 0xff, mw))
            # CRI ADXF partition table (5 pointers), game archive counts, main-loop wait mode
            parts = tuple(1 if rd32(s, 0x3785D8 + 4 * i) else 0 for i in range(5))
            cur = (tuple(row), parts)
            if cur != last:
                log("%.1fs vblank=%s slots(idx,state,mw_id)=%s adxf_partitions=%s" % (time.time() - t0, vb, row, parts)); last = cur
        except (OSError, struct.error) as e:
            log("%.1fs PINE error %r" % (time.time() - t0, e)); s = None
        time.sleep(0.1)
finally:
    if p.poll() is None:
        p.send_signal(signal.SIGTERM)
        try: p.wait(8)
        except subprocess.TimeoutExpired: p.kill()
    log("%.1fs PCSX2 stopped (exit %s)" % (time.time() - t0, p.poll()))
