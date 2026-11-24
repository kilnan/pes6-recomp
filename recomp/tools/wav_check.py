#!/usr/bin/env python3
"""Check a WAV written by the SPU2 emulation (PS2X_WAV_OUT): levels per second, silence/noise heuristics, and a
spectrogram PNG next to it.

usage: wav_check.py <file.wav> [png]   (png defaults to <file>.png)

Per-second line: RMS and peak in dBFS, spectral flatness (near 1 = white noise, near 0 = tonal/structured) and the
spectral centroid. Summary: share of silent seconds, of noise-like seconds, clipping, and L/R correlation.
"""
import sys
import wave

import numpy as np


def main():
    path = sys.argv[1]
    png = sys.argv[2] if len(sys.argv) > 2 else path.rsplit('.', 1)[0] + '.png'
    with wave.open(path, 'rb') as w:
        rate, ch, width = w.getframerate(), w.getnchannels(), w.getsampwidth()
        raw = w.readframes(w.getnframes())
    x = np.frombuffer(raw, dtype='<i2').astype(np.float32) / 32768.0
    if ch == 2:
        x = x[: len(x) // 2 * 2].reshape(-1, 2)
    else:
        x = x.reshape(-1, 1)
    n = len(x)
    print(f'{path}: {n / rate:.1f} s, {rate} Hz, {ch} ch')
    mono = x.mean(axis=1)
    silent = noisy = 0
    secs = n // rate
    for s in range(secs):
        seg = mono[s * rate:(s + 1) * rate]
        rms = np.sqrt(np.mean(seg ** 2)) + 1e-12
        peak = np.max(np.abs(x[s * rate:(s + 1) * rate])) + 1e-12
        spec = np.abs(np.fft.rfft(seg * np.hanning(len(seg)))) + 1e-12
        flat = np.exp(np.mean(np.log(spec))) / np.mean(spec)
        cent = np.sum(spec * np.arange(len(spec))) / np.sum(spec) * rate / len(seg)
        db = 20 * np.log10(rms)
        tag = ''
        if db < -60:
            silent += 1
            tag = 'silent'
        elif flat > 0.5:
            noisy += 1
            tag = 'NOISE?'
        print(f'  {s:4d}s rms {db:6.1f} dB  peak {20 * np.log10(peak):6.1f} dB  flatness {flat:.3f}  centroid {cent:6.0f} Hz  {tag}')
    clip = np.mean(np.abs(x) >= 0.999) * 100
    corr = np.corrcoef(x[:, 0], x[:, 1])[0, 1] if ch == 2 and np.std(x[:, 0]) > 0 and np.std(x[:, 1]) > 0 else float('nan')
    print(f'summary: {secs} s, silent {silent}, noise-like {noisy}, clipped samples {clip:.3f}%, L/R correlation {corr:.2f}')
    try:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(2, 1, figsize=(14, 7), sharex=True, gridspec_kw={'height_ratios': [1, 3]})
        t = np.arange(n) / rate
        step = max(1, n // 20000)
        ax[0].plot(t[::step], mono[::step], lw=0.4)
        ax[0].set_ylabel('level')
        ax[1].specgram(mono, NFFT=2048, Fs=rate, noverlap=1024, cmap='magma', vmin=-140)
        ax[1].set_ylabel('Hz')
        ax[1].set_xlabel('s')
        fig.tight_layout()
        fig.savefig(png, dpi=80)
        print('spectrogram:', png)
    except Exception as e:  # matplotlib missing
        print('no spectrogram:', e)


if __name__ == '__main__':
    main()
