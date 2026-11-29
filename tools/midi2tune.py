#!/usr/bin/env python3
"""
Turn national-anthem MIDI files into tiny two-voice chiptune tables.

For each file: parse every track (own minimal SMF reader, no dependencies),
drop drums (channel 10), then take the "skyline" (highest sounding note) as
the melody and the lowest sounding note below middle C as the bass. Both are
cut to the first MAX_S seconds and stored as (midi note, duration in 10 ms)
byte pairs; note 0 is a rest. That's ~2 bytes per note: an anthem is <1 KB.

Usage: midi2tune.py --dir anthems --out-c anthems.c --out-h anthems.h us gb de ...

Source MIDIs: "National anthems of the world" by Maicarons, CC BY 4.0
(https://github.com/Maicarons/openttd-national-anthem-1 .. -6).
Changes: reduced to melody + bass, shortened, re-voiced as chiptune.
"""
import argparse
import os
import struct

MAX_S = 34.0          # seconds of each anthem kept
TICK_MS = 10          # duration unit
MAX_EV = 220          # events per voice


def read_vlq(d, i):
    v = 0
    while True:
        b = d[i]
        i += 1
        v = (v << 7) | (b & 0x7F)
        if not b & 0x80:
            return v, i


def parse_midi(path):
    d = open(path, 'rb').read()
    if d[:4] != b'MThd':
        raise ValueError('not a MIDI file')
    hl = struct.unpack('>I', d[4:8])[0]
    fmt, ntrk, div = struct.unpack('>HHH', d[8:14])
    if div & 0x8000:
        raise ValueError('SMPTE timing not supported')
    i = 8 + hl
    events = []   # (tick, kind, a, b) kind: 'on','off','tempo'
    for trk in range(ntrk):
        if d[i:i + 4] != b'MTrk':
            break
        ln = struct.unpack('>I', d[i + 4:i + 8])[0]
        j, end = i + 8, i + 8 + ln
        t, run = 0, 0
        while j < end:
            dt, j = read_vlq(d, j)
            t += dt
            st = d[j]
            if st & 0x80:
                j += 1
                if st < 0xF0:
                    run = st
            else:
                st = run
            if st == 0xFF:
                typ = d[j]
                ml, j = read_vlq(d, j + 1)
                if typ == 0x51 and ml == 3:
                    events.append((t, 'tempo', (d[j] << 16) | (d[j + 1] << 8) | d[j + 2], 0))
                j += ml
            elif st in (0xF0, 0xF7):
                ml, j = read_vlq(d, j)
                j += ml
            else:
                hi, ch = st & 0xF0, st & 0x0F
                if hi in (0xC0, 0xD0):
                    j += 1
                    continue
                a, b = d[j], d[j + 1]
                j += 2
                if ch == 9:
                    continue   # drums
                if hi == 0x90 and b > 0:
                    events.append((t, 'on', a, (trk, ch)))
                elif hi == 0x80 or (hi == 0x90 and b == 0):
                    events.append((t, 'off', a, (trk, ch)))
        i = end
    # ticks -> seconds through the tempo map
    events.sort(key=lambda e: (e[0], 0 if e[1] == 'tempo' else (1 if e[1] == 'off' else 2)))
    tempo, last_t, last_s = 500000, 0, 0.0
    notes, open_ = [], {}
    for t, kind, a, b in events:
        s = last_s + (t - last_t) * tempo / 1e6 / div
        last_t, last_s = t, s
        if kind == 'tempo':
            tempo = a
        elif kind == 'on':
            open_.setdefault((b, a), []).append(s)
        else:
            k = (b, a)
            if open_.get(k):
                s0 = open_[k].pop(0)
                if s - s0 > 0.03:
                    notes.append((s0, s, a, b))
    return notes


def voice(notes, pick, lo=0, hi=127):
    """Monophonic line: at each moment, the note chosen by `pick` (max / min)."""
    cand = [n for n in notes if lo <= n[2] <= hi]
    if not cand:
        return []
    t0 = min(n[0] for n in notes)
    steps = int(MAX_S * 1000 / TICK_MS)
    line = [0] * steps
    for k in range(steps):
        tm = t0 + k * TICK_MS / 1000.0
        best = 0
        for s0, s1, p, _ in cand:
            if s0 <= tm < s1 - 0.012:   # tiny gap so repeated notes re-articulate
                if best == 0 or (p > best if pick == 'max' else p < best):
                    best = p
        line[k] = best
    # run-length into (note, ticks) with ticks <= 255
    out, cur, n = [], line[0], 0
    for p in line[1:] + [-1]:
        if p == cur and n < 254:
            n += 1
        else:
            out.append((cur, n + 1))
            cur, n = p, 0
    while out and out[-1][0] == 0:
        out.pop()
    # end on a phrase: cut at MAX_EV, then back up to the last long note
    if len(out) > MAX_EV:
        out = out[:MAX_EV]
        for k in range(len(out) - 1, MAX_EV // 2, -1):
            if out[k][1] >= 40 and out[k][0]:
                out = out[:k + 1]
                break
    return out


def shift(v, centre):
    """Move a line by whole octaves so its median note sits near `centre`."""
    ps = sorted(p for p, _ in v if p)
    if not ps:
        return v
    k = round((centre - ps[len(ps) // 2]) / 12.0) * 12
    return [(p + k if p else 0, d) for p, d in v]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dir', required=True)
    ap.add_argument('--out-c', required=True)
    ap.add_argument('--out-h', required=True)
    ap.add_argument('codes', nargs='+')
    a = ap.parse_args()

    body, table, total = [], [], 0
    for code in a.codes:
        notes = parse_midi(os.path.join(a.dir, code + '.mid'))
        # The files double one harmonised arrangement on several tracks (some
        # transposed by octaves): use the busiest track, lowest-pitched on ties.
        groups = {}
        for n in notes:
            groups.setdefault(n[3], []).append(n)
        key = max(groups, key=lambda k: (len(groups[k]), -sorted(x[2] for x in groups[k])[len(groups[k]) // 2]))
        notes = groups[key]
        mel = shift(voice(notes, 'max'), 72)
        bas = shift(voice(notes, 'min', hi=127), 45)
        # bass runs only as long as the melody
        mel_len = sum(d for _, d in mel)
        acc, cut = 0, []
        for p, d in bas:
            if acc >= mel_len:
                break
            cut.append((p, min(d, mel_len - acc)))
            acc += d
        bas = cut
        for name, v in (('mel', mel), ('bas', bas)):
            flat = ', '.join(f'{p},{d}' for p, d in v) or '0,1'
            body.append(f'static const uint8_t {code}_{name}[] = {{{flat}}};')
            total += 2 * max(1, len(v))
        table.append(f'    {{"{code}", {code}_mel, {max(1, len(mel))}, {code}_bas, {max(1, len(bas))}}},')

    with open(a.out_h, 'w') as f:
        f.write('#pragma once\n/* Generated by tools/midi2tune.py - do not edit. */\n#include <stdint.h>\n\n'
                'typedef struct {\n    const char *code;\n    const uint8_t *mel;   /* (midi note, 10 ms ticks) pairs, note 0 = rest */\n'
                '    int nmel;\n    const uint8_t *bas;\n    int nbas;\n} anthem_t;\n\n'
                f'#define ANTHEM_COUNT {len(a.codes)}\nextern const anthem_t g_anthems[ANTHEM_COUNT];\n'
                'const anthem_t *anthem_find(const char *code);\n')
    with open(a.out_c, 'w') as f:
        f.write('/* Generated by tools/midi2tune.py - do not edit.\n'
                ' * Melodies from "National anthems of the world" MIDI collection by Maicarons, CC BY 4.0,\n'
                ' * reduced to melody + bass and shortened. */\n#include <string.h>\n#include "anthems.h"\n\n')
        f.write('\n'.join(body) + '\n\nconst anthem_t g_anthems[ANTHEM_COUNT] = {\n' + '\n'.join(table) + '\n};\n\n')
        f.write('const anthem_t *anthem_find(const char *code)\n{\n    for (int i = 0; i < ANTHEM_COUNT; i++) {\n'
                '        if (!strcmp(g_anthems[i].code, code)) {\n            return &g_anthems[i];\n        }\n    }\n'
                '    return NULL;\n}\n')
    print(f'midi2tune: {len(a.codes)} anthems, {total} bytes of note data')


if __name__ == '__main__':
    main()
