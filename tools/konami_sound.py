#!/usr/bin/env python3
"""The sound data AUDIO.IRX (Konami's driver on the IOP, RPC 0x770) receives from the EE (docs/IOP_AUDIO.md §10).

Input: the files written by PES6_IOP_PROBE_DUMP=<dir> (one per SIF DMA of SoundUpload, sceSifSetDma from 0x255BF8).
Three kinds of data travel that way:
  - HD, Sony's standard sound bank header ("IECS" = "SCEI" chunks read as little-endian words: Vers, Head, Vagi,
    Smpl, Sset, Prog): instruments and the place/rate of each sample in the BD;
  - BD, the PS-ADPCM samples, sent in 32 KB pieces through the IOP buffer 0x16AF80 and then with sceSdVoiceTrans to
    the SPU2's RAM (commands 0x21 size, 0x23 go, 0x1B/0x1C status);
  - SdDt, Konami's sound table: an "sdtr" chunk with one 32-byte entry per sound, "tmid" (a KDT1 sequence follows)
    or "tvag" (a sample played directly, three parameter bytes).

  konami_sound.py <file|dir> [...]   summary of every HD and SdDt found (BD pieces are only counted)
  konami_sound.py --tracks <file>    the KDT1 sequences of an SdDt file, track by track, as bytes
"""
import os
import struct
import sys


def u32(d, o):
    return struct.unpack_from('<I', d, o)[0]


def u16(d, o):
    return struct.unpack_from('<H', d, o)[0]


def parse_hd(d):
    out = []
    vers = u32(d, 8)
    head = 0x10
    assert d[head:head + 8] == b'IECSdaeH', 'no Head chunk'
    hd_size, bd_size = u32(d, head + 0x0C), u32(d, head + 0x10)
    prog, sset, smpl, vagi = (u32(d, head + 0x14 + 4 * i) for i in range(4))
    out.append('HD: version chunk size %d, HD %d bytes, BD %d bytes; Prog @0x%x Sset @0x%x Smpl @0x%x Vagi @0x%x' %
               (vers, hd_size, bd_size, prog, sset, smpl, vagi))
    if d[vagi:vagi + 8] == b'IECSigaV':
        n = u32(d, vagi + 12) + 1
        rates = []
        for i in range(n):
            e = vagi + u32(d, vagi + 16 + 4 * i)
            off, rate, loop = u32(d, e), u16(d, e + 4), d[e + 6]
            rates.append('%d:0x%x/%dHz%s' % (i, off, rate, '/loop' if loop else ''))
        out.append('  Vagi %d samples: %s' % (n, ' '.join(rates)))
    for name, at, tag in (('Smpl', smpl, b'IECSlpmS'), ('Sset', sset, b'IECStesS'), ('Prog', prog, b'IECSgorP')):
        if at and at < len(d) and d[at:at + 8] == tag:
            out.append('  %s: %d entries (chunk %d bytes)' % (name, u32(d, at + 12) + 1, u32(d, at + 8)))
    return out


def kdt1(d, o):
    """KDT1 header: 'KDT1', size after the first 8 bytes, ticks per quarter note, tracks, then one u16 length per
    track and the tracks back to back (size checked)"""
    assert d[o:o + 4] == b'KDT1'
    size, tpq, ntr = u32(d, o + 4), u32(d, o + 8), u32(d, o + 12)
    lens = [u16(d, o + 16 + 2 * i) for i in range(ntr)]
    hdr = 16 + 2 * ntr
    tracks, at = [], o + hdr
    for n in lens:
        tracks.append(d[at:at + n])
        at += n
    return size, tpq, lens, tracks, (hdr + sum(lens)) == size


def parse_sddt(d, show_tracks=False):
    out = []
    assert d[0:4] == b'SdDt' and d[8:12] == b'sdtr'
    total = u32(d, 12)
    at, end, n, kinds = 16, 16 + total, 0, {}
    while at + 32 <= min(end, len(d)):
        tag = d[at:at + 4]
        if tag not in (b'tmid', b'tvag'):
            break
        length, index = u32(d, at + 4), u32(d, at + 8)
        kinds[tag] = kinds.get(tag, 0) + 1
        if tag == b'tmid':
            size, tpq, lens, tracks, ok = kdt1(d, at + 32)
            line = '  #%d tmid KDT1 %d bytes, %d ticks/quarter, %d tracks %s%s, first bytes of track 0: %s' % (
                index, size, tpq, len(lens), lens, '' if ok else ' (sizes do not add up)', tracks[0][:12].hex(' '))
            out.append(line)
            if show_tracks:
                for t, tr in enumerate(tracks):
                    out.append('     track %d: %s' % (t, tr.hex(' ')))
            at += 8 + length
        else:
            out.append('  #%d tvag params %s' % (index, d[at + 16:at + 19].hex(' ')))
            at += 32
        n += 1
    out.insert(0, 'SdDt: sdtr %d bytes, %d sounds (%s)' % (total, n, ', '.join('%s %d' % (k.decode(), v) for k, v in kinds.items())))
    return out


def main():
    args = sys.argv[1:]
    show = False
    if args and args[0] == '--tracks':
        show, args = True, args[1:]
    if not args:
        print(__doc__)
        sys.exit(2)
    files = []
    for a in args:
        files += sorted(os.path.join(a, f) for f in os.listdir(a)) if os.path.isdir(a) else [a]
    bd = 0
    for f in files:
        d = open(f, 'rb').read()
        if d[:8] == b'IECSsreV':
            print('%s: %s' % (os.path.basename(f), '\n'.join(parse_hd(d))))
        elif d[:4] == b'SdDt':
            print('%s: %s' % (os.path.basename(f), '\n'.join(parse_sddt(d, show))))
        else:
            bd += len(d)
    if bd:
        print('other pieces (BD sample data): %d bytes' % bd)


if __name__ == '__main__':
    main()
