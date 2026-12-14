#!/usr/bin/env python3
"""Offline, read-only diff of the story-flag words of two Skyward Sword HD saves (wiiking2.sav).

    story-diff.py BEFORE.sav AFTER.sav [--slot N | --slot-a N --slot-b M] [--defs LOG ...]

Prints every story bit that differs, by word and bit. The save holds no story IDs: the id -> word/bit
table lives in the game, so IDs are printed only when --defs names a log that holds the output of the
debug dev command 'storydump defs' (docs/debug-switches.md). That log is local, game-derived data and
is never committed. Without --defs the word/bit lines are still exact.

Both files are opened for reading only; this tool has no output file and writes nothing but stdout.
Work on copies anyway. It sees saved flags only: save after the event you want to catch.

Layout (SSHD 1.0.0, little-endian): size 0x1DE20, magic "PROJ"; four slots of 0x53C0 at 0x20 (0-2 the
manual files, 3 the autosave); story flags are u16[128] at slot+0x8E4; new_file byte at slot+0x53AD;
slot checksum u32 at slot+0x53BC = CRC-32 over slot[0:0x53BC] + extra[k] + meta[k].
Exit status: 0 no difference, 1 differences, 2 unusable input.
"""
import argparse
import re
import struct
import sys
import zlib

FILE_SIZE = 0x1DE20
MAGIC = b'PROJ'
SLOTS = 4
SLOT_BASE, SLOT_SIZE, SLOT_BODY = 0x20, 0x53C0, 0x53BC
EXTRA_BASE, EXTRA_SIZE = 0x14FB0, 0x2238
META_BASE, META_SIZE = 0x1D9B0, 0x118
OFF_STORY, STORY_WORDS, OFF_NEW_FILE = 0x08E4, 128, 0x53AD
SLOT_NAMES = ('file 1', 'file 2', 'file 3', 'autosave')
DEF_TOKEN = re.compile(r'(?<![\w:./])(\d+):(\d+)\.(\d+)/(\d+)(?![\w:./])')


class SaveError(Exception):
    pass


def load(path):
    with open(path, 'rb') as source:  # read-only by construction
        data = source.read(FILE_SIZE + 1)
    if len(data) != FILE_SIZE:
        raise SaveError(f'{path}: not a wiiking2.sav (size is not {FILE_SIZE:#x})')
    if data[:4] != MAGIC:
        raise SaveError(f'{path}: not a wiiking2.sav (magic {data[:4]!r})')
    return data


def slot_off(k):
    return SLOT_BASE + k * SLOT_SIZE


def crc_ok(d, k):
    s, e, m = slot_off(k), EXTRA_BASE + k * EXTRA_SIZE, META_BASE + k * META_SIZE
    c = zlib.crc32(d[s:s + SLOT_BODY])
    c = zlib.crc32(d[e:e + EXTRA_SIZE], c)
    c = zlib.crc32(d[m:m + META_SIZE], c)
    return c == struct.unpack_from('<I', d, s + SLOT_BODY)[0]


def populated(d, k):
    return d[slot_off(k) + OFF_NEW_FILE] == 0


def story_words(d, k):
    return struct.unpack_from(f'<{STORY_WORDS}H', d, slot_off(k) + OFF_STORY)


def load_defs(paths):
    """{(word, bit): [(id, width), ...]} for every bit an id covers, from 'storydump defs' log text."""
    seen, cover = {}, {}
    for path in paths:
        with open(path, 'r', errors='replace') as source:
            for line in source:
                if 'storydump defs' not in line:
                    continue
                for token in DEF_TOKEN.finditer(line):
                    i, word, shift, width = map(int, token.groups())
                    if seen.setdefault(i, (word, shift, width)) != (word, shift, width):
                        raise SaveError(f'{path}: story id {i} has two different definitions')
    outside = 0
    for i in sorted(seen):
        word, shift, width = seen[i]
        if word >= STORY_WORDS or shift + width > 16:  # the engine refuses these too
            outside += 1
            continue
        for bit in range(shift, shift + width):
            cover.setdefault((word, bit), []).append((i, width))
    return cover, len(seen), outside


def diff(a, b):
    """[(word, bit, old, new)] sorted by word then bit."""
    out = []
    for word, (x, y) in enumerate(zip(a, b)):
        changed = x ^ y
        for bit in range(16):
            if changed >> bit & 1:
                out.append((word, bit, x >> bit & 1, y >> bit & 1))
    return out


def name(cover, word, bit):
    if cover is None:
        return ''
    owners = cover.get((word, bit))
    if not owners:
        return '  no story id'
    return '  ' + ', '.join(f'story id {i}' if width == 1 else f'story id {i} (not boolean, {width} bits wide)'
                            for i, width in owners)


def main(argv=None):
    p = argparse.ArgumentParser(description='Read-only story-flag diff of two wiiking2.sav files.')
    p.add_argument('before')
    p.add_argument('after')
    p.add_argument('--slot', type=int, choices=range(SLOTS), help='compare only this slot (0-2 files, 3 autosave)')
    p.add_argument('--slot-a', type=int, choices=range(SLOTS), help='slot of BEFORE (with --slot-b)')
    p.add_argument('--slot-b', type=int, choices=range(SLOTS), help='slot of AFTER (with --slot-a)')
    p.add_argument('--defs', action='append', default=[], metavar='LOG',
                   help="log holding 'storydump defs' output, to name story IDs (repeatable)")
    args = p.parse_args(argv)
    if (args.slot_a is None) != (args.slot_b is None) or (args.slot is not None and args.slot_a is not None):
        p.error('use --slot N, or --slot-a N together with --slot-b M')
    try:
        a, b = load(args.before), load(args.after)
        cover = None
        if args.defs:
            cover, count, outside = load_defs(args.defs)
            if not count:
                raise SaveError("--defs: no 'storydump defs' lines found")
            print(f'definitions: {count} story ids' + ('' if count == 1202 else ' (incomplete, expected 1202)')
                  + (f', {outside} outside the story words' if outside else ''))
    except (OSError, SaveError) as error:
        print(f'story-diff: {error}', file=sys.stderr)
        return 2
    if args.slot_a is not None:
        pairs = [(args.slot_a, args.slot_b)]
    elif args.slot is not None:
        pairs = [(args.slot, args.slot)]
    else:
        pairs = [(k, k) for k in range(SLOTS)]
    total = 0
    for ka, kb in pairs:
        label = f'slot {ka} ({SLOT_NAMES[ka]})' if ka == kb else f'slot {ka} ({SLOT_NAMES[ka]}) -> slot {kb} ({SLOT_NAMES[kb]})'
        notes = [f'{side} {what}' for side, d, k in (('before', a, ka), ('after', b, kb))
                 for what, bad in (('is empty', not populated(d, k)), ('has a bad checksum', not crc_ok(d, k))) if bad]
        if len(pairs) > 1 and not populated(a, ka) and not populated(b, kb):
            print(f'{label}: skipped, empty in both')
            continue
        changes = diff(story_words(a, ka), story_words(b, kb))
        total += len(changes)
        print(f'{label}: {len(changes)} story bit(s) differ' + (f' [warning: {"; ".join(notes)}]' if notes else ''))
        for word, bit, old, new in changes:
            print(f'  word {word:3d} bit {bit:2d}  {old} -> {new}{name(cover, word, bit)}')
        if cover is not None:
            for kind, want in (('set', 1), ('cleared', 0)):
                ids = sorted({i for word, bit, _, new in changes if new == want
                              for i, width in cover.get((word, bit), ()) if width == 1})
                if ids:
                    print(f'  {kind}: {" ".join(map(str, ids))}')
    print('no story flag differences' if not total else f'total: {total} story bit(s) differ')
    return 1 if total else 0


if __name__ == '__main__':
    sys.exit(main())
