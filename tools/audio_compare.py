#!/usr/bin/env python3
"""Audio comparison for phase 3 (docs/IOP_AUDIO.md): WAV files, CRI streams and clip sequences.

  audio_compare.py summary <out.wav> [<stream.raw>]
      the lines the `audio` profile of port_check keeps (tools/port_check_audio.sh): RMS per second of the WAV
      (left/right, dBFS), sha of the stream, its length and RMS per second. Identical runs give identical lines.
  audio_compare.py wav <ref.wav> <run.wav> [--from S] [--to S]
      two WAVs of different paths (emulated / native): best lag (cross-correlation of 1 s windows), then per
      second after the lag: correlation, RMS of the difference in dB below the signal, samples equal; totals.
  audio_compare.py stream <ref.raw> <run.raw>
      two 48 kHz CRI streams in the AutoDMA layout (blocks of 256 left + 256 right halfwords: PS2X_SPU2_ADMA_DUMP of
      the emulated path, PES6_AUDIO_CRI_DUMP of ours): the non-silent stretches of each, matched in order, each pair
      aligned and compared (samples equal, max difference, correlation).
  audio_compare.py clips <ref log> <run log> [--tol N]
      the [pes6:clip] sequences (PES6_AUDIO_CLIPS=1): the same events in the same order, vblanks within N (default 2).
"""
import hashlib
import re
import sys
import wave

import numpy as np

RATE = 48000


def read_wav(path):
    with wave.open(path, 'rb') as w:
        n = w.getnframes()
        data = np.frombuffer(w.readframes(n), dtype='<i2')
    return data.reshape(-1, 2).astype(np.int32)


def read_stream(path):
    raw = np.fromfile(path, dtype='<i2')
    nblk = len(raw) // 512
    b = raw[:nblk * 512].reshape(nblk, 2, 256)
    return np.stack([b[:, 0, :].reshape(-1), b[:, 1, :].reshape(-1)], axis=1).astype(np.int32), raw[:nblk * 512]


def db(x):
    return 20.0 * np.log10(max(float(x), 1e-9) / 32768.0)


def rms_lines(tag, s):
    out = []
    for i in range(len(s) // RATE):
        seg = s[i * RATE:(i + 1) * RATE].astype(np.float64)
        l, r = np.sqrt(np.mean(seg[:, 0] ** 2)), np.sqrt(np.mean(seg[:, 1] ** 2))
        out.append('%s s%d %.1f %.1f' % (tag, i, db(l), db(r)))
    return out


def summary(wav, stream=None):
    s = read_wav(wav)
    print('wav %.2f s' % (len(s) / RATE))
    for line in rms_lines('wav', s):
        print(line)
    if stream:
        st, raw = read_stream(stream)
        print('stream %.2f s sha %s' % (len(st) / RATE, hashlib.sha1(raw.tobytes()).hexdigest()[:16]))
        for line in rms_lines('stream', st):
            print(line)


def best_lag(a, b, maxlag):
    """lag (samples) that b must be shifted by to match a, from the mono envelopes"""
    am, bm = a.mean(axis=1), b.mean(axis=1)
    n = min(len(am), len(bm))
    am, bm = am[:n] - am[:n].mean(), bm[:n] - bm[:n].mean()
    size = 1 << int(np.ceil(np.log2(2 * n)))
    c = np.fft.irfft(np.fft.rfft(am, size) * np.conj(np.fft.rfft(bm, size)), size)
    lags = np.concatenate([np.arange(0, maxlag + 1), np.arange(-maxlag, 0)])
    vals = np.concatenate([c[:maxlag + 1], c[-maxlag:]])
    return int(lags[np.argmax(vals)])


def compare_aligned(tag, a, b, per_second=True):
    n = min(len(a), len(b))
    a, b = a[:n].astype(np.float64), b[:n].astype(np.float64)
    tot_eq = 0
    worst = []
    for i in range(0, n, RATE):
        x, y = a[i:i + RATE], b[i:i + RATE]
        d = x - y
        sig = np.sqrt(np.mean(x ** 2))
        err = np.sqrt(np.mean(d ** 2))
        eq = int(np.sum(np.all(d == 0, axis=1)))
        tot_eq += eq
        xc = x.reshape(-1) - x.mean()
        yc = y.reshape(-1) - y.mean()
        den = np.sqrt(np.sum(xc ** 2) * np.sum(yc ** 2))
        corr = float(np.sum(xc * yc) / den) if den > 0 else (1.0 if err == 0 else 0.0)
        worst.append((corr, i // RATE))
        if per_second:
            print('%s s%d corr %.5f signal %.1f dB diff %.1f dB (%.1f dB below) equal %.1f%% maxdiff %d' % (
                tag, i // RATE, corr, db(sig), db(err), db(sig) - db(err) if err > 0 else 99.0, 100.0 * eq / len(x),
                int(np.max(np.abs(d))) if len(d) else 0))
    sig = np.sqrt(np.mean(a ** 2))
    err = np.sqrt(np.mean((a - b) ** 2))
    print('%s total: %.1f s, signal %.1f dB, difference %.1f dB (%.1f dB below), %.2f%% frames equal, max |diff| %d' % (
        tag, n / RATE, db(sig), db(err), db(sig) - db(err) if err > 0 else 99.0, 100.0 * tot_eq / max(n, 1),
        int(np.max(np.abs(a - b))) if n else 0))
    worst.sort()
    print('%s worst seconds (corr): %s' % (tag, ' '.join('s%d=%.4f' % (s, c) for c, s in worst[:5])))


def cmp_wav(ref, run, t0=0, t1=None):
    a, b = read_wav(ref), read_wav(run)
    if t1 is None:
        t1 = min(len(a), len(b)) / RATE
    a, b = a[int(t0 * RATE):int(t1 * RATE)], b[int(t0 * RATE):int(t1 * RATE)]
    lag = best_lag(a, b, RATE // 2)
    print('lag %d samples (%.2f ms): the run is %s' % (lag, 1000.0 * lag / RATE, 'late' if lag < 0 else 'early'))
    if lag >= 0:
        a2, b2 = a[lag:], b
    else:
        a2, b2 = a, b[-lag:]
    compare_aligned('wav', a2, b2)


def stretches(s, min_gap=RATE // 10):
    """[start, end) frames of the non-silent stretches (silence = all zero for at least min_gap frames)"""
    nz = np.any(s != 0, axis=1)
    idx = np.flatnonzero(nz)
    if len(idx) == 0:
        return []
    out, start, prev = [], idx[0], idx[0]
    for i in idx[1:]:
        if i - prev > min_gap:
            out.append((start, prev + 1))
            start = i
        prev = i
    out.append((start, prev + 1))
    return out


def cmp_stream(ref, run):
    a, _ = read_stream(ref)
    b, _ = read_stream(run)
    sa, sb = stretches(a), stretches(b)
    print('ref %.1f s, %d stretches; run %.1f s, %d stretches' % (len(a) / RATE, len(sa), len(b) / RATE, len(sb)))
    for k, ((a0, a1), (b0, b1)) in enumerate(zip(sa, sb)):
        x, y = a[a0:a1], b[b0:b1]
        n = min(len(x), len(y))
        lag = best_lag(x[:n], y[:n], 4096) if n > 8192 else 0
        if lag >= 0:
            x2, y2 = x[lag:], y
        else:
            x2, y2 = x, y[-lag:]
        n = min(len(x2), len(y2))
        d = x2[:n] - y2[:n]
        eq = 100.0 * np.mean(np.all(d == 0, axis=1)) if n else 0.0
        print('stretch %d: ref %.3f-%.3f s, run %.3f-%.3f s (start %+.1f ms), lag %d, %d frames: %.2f%% equal, max |diff| %d' % (
            k, a0 / RATE, a1 / RATE, b0 / RATE, b1 / RATE, 1000.0 * (b0 - a0) / RATE, lag, n, eq,
            int(np.max(np.abs(d))) if n else 0))
    if len(sa) != len(sb):
        print('DIFFERENT number of stretches')


def read_clips(path):
    ev = []
    for line in open(path, errors='replace'):
        m = re.search(r'\[pes6:clip\] vb(\d+) (.*)', line.strip())
        if m:
            ev.append((int(m.group(1)), m.group(2)))
    return ev


def cmp_clips(ref, run, tol=2):
    a, b = read_clips(ref), read_clips(run)
    print('ref %d events, run %d events' % (len(a), len(b)))
    bad, worst = 0, 0
    for i, (x, y) in enumerate(zip(a, b)):
        if x[1] != y[1] or abs(x[0] - y[0]) > tol:
            if bad < 10:
                print('event %d: ref vb%d %s | run vb%d %s' % (i, x[0], x[1], y[0], y[1]))
            bad += 1
        worst = max(worst, abs(x[0] - y[0]) if x[1] == y[1] else 0)
    if len(a) != len(b):
        print('DIFFERENT length; first extra: %s' % ((a if len(a) > len(b) else b)[min(len(a), len(b))],))
        bad += 1
    shifts = {}
    for x, y in zip(a, b):
        if x[1] == y[1]:
            shifts[y[0] - x[0]] = shifts.get(y[0] - x[0], 0) + 1
    print('vblank shifts (run - ref): %s' % ' '.join('%+d:%d' % (k, v) for k, v in sorted(shifts.items())))
    print('clips %s (tolerance %d vblanks, largest shift %d)' % ('SAME' if bad == 0 else 'DIFFERENT', tol, worst))
    return bad == 0


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    cmd = sys.argv[1]
    if cmd == 'summary':
        summary(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    elif cmd == 'wav':
        args = sys.argv[2:]
        t0 = float(args[args.index('--from') + 1]) if '--from' in args else 0
        t1 = float(args[args.index('--to') + 1]) if '--to' in args else None
        cmp_wav(args[0], args[1], t0, t1)
    elif cmd == 'stream':
        cmp_stream(sys.argv[2], sys.argv[3])
    elif cmd == 'clips':
        args = sys.argv[2:]
        tol = int(args[args.index('--tol') + 1]) if '--tol' in args else 2
        sys.exit(0 if cmp_clips(args[0], args[1], tol) else 1)
    else:
        print(__doc__)
        sys.exit(2)


if __name__ == '__main__':
    main()
