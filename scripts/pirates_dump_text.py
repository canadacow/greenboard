"""Dump every text string from the Pirates! disk images.

Encoding, as used throughout the game's data:

    0x81-0xFA   lowercase letter, value - 0x20
    0x20-0x7E   uppercase, digits and punctuation, plain ASCII
    0x0D        line break within a message
    0xFF        end of string
    0x00        padding

Event messages sit in fixed 256-byte slots, one message per slot, padded with
zeros. Name and menu tables are packed runs of 0xFF-terminated strings with no
padding. Both forms are covered by scanning for runs of encodable bytes.

A byte below 0x20 that is not 0x0D or 0xFF is a substitution placeholder: the
game splices in a name, town or number at display time. These are shown as
{NN} with the byte value.

Usage:
    python scripts/pirates_dump_text.py [disk.img ...]
"""

import os
import sys

MIN_RUN = 12          # shortest run reported, in characters
SECTOR = 512


def decode(buf, start):
    """Decode one string beginning at `start`.

    Returns (text, next_index) or None if `start` does not begin a plausible
    string. Stops at 0xFF, at a zero run, or at a byte that cannot appear in
    the encoding.
    """
    out = []
    i = start
    while i < len(buf):
        c = buf[i]
        if c == 0xFF:
            i += 1
            break
        if c == 0x00:
            break
        if c == 0x0D:
            out.append('\n')
        elif 0x81 <= c < 0xFB:
            v = c - 0x20
            if not (32 <= v < 127):
                return None
            out.append(chr(v))
        elif 32 <= c < 127:
            out.append(chr(c))
        elif c < 0x20:
            out.append('{%02X}' % c)      # runtime substitution
        else:
            return None
        i += 1
    return ''.join(out), i


def plausible(text):
    """True if `text` reads as game text rather than compressed bytes.

    Compressed picture data decodes into short runs of mixed-case letters with
    no word structure. Real strings are mostly letters and spaces, contain a
    space or newline, and do not mix cases within a word at high rates.
    """
    flat = text.replace('\n', ' ')
    body = flat.strip()
    if len(body) < MIN_RUN:
        return False
    letters = sum(1 for ch in body if ch.isalpha())
    spaces = sum(1 for ch in body if ch == ' ')
    if letters < len(body) * 0.6:
        return False
    if spaces == 0 and '\n' not in text:
        # A single unbroken token: only accept if it is all one case, which
        # covers the name and rank tables.
        core = ''.join(ch for ch in body if ch.isalpha())
        return core.isupper() or core.islower()
    # Reject strings whose words are mostly case-mixed noise.
    words = [w for w in flat.split() if any(c.isalpha() for c in w)]
    if not words:
        return False
    clean = sum(1 for w in words
                if w.isupper() or w.islower() or w.istitle()
                or w.strip('.,!?"&()').istitle())
    return clean >= len(words) * 0.7


def scan(buf):
    """Yield (offset, text) for every string in the image."""
    i = 0
    n = len(buf)
    while i < n:
        c = buf[i]
        # A string starts on an encodable, non-padding byte.
        if c in (0x00, 0xFF, 0xF6) or not (0x81 <= c < 0xFB or 32 <= c < 127):
            i += 1
            continue
        r = decode(buf, i)
        if r is None:
            i += 1
            continue
        text, nxt = r
        if plausible(text):
            yield i, text
            i = max(nxt, i + 1)
        else:
            i += 1


def main():
    paths = sys.argv[1:] or ['assets/pirates_1.img', 'assets/pirates_2.img']
    total = 0
    for path in paths:
        if not os.path.exists(path):
            print('missing: %s' % path)
            continue
        buf = open(path, 'rb').read()
        name = os.path.basename(path)
        print('=' * 72)
        print('%s  (%d bytes, %d sectors)' % (name, len(buf), len(buf) // SECTOR))
        print('=' * 72)
        count = 0
        for off, text in scan(buf):
            sec, within = divmod(off, SECTOR)
            cyl, rem = divmod(sec, 18)
            head, s = divmod(rem, 9)
            body = text.replace('\n', '\n' + ' ' * 34)
            print('%06X  sec %3d+%3d  c%2d h%d s%2d  %s'
                  % (off, sec, within, cyl, head, s + 1, body))
            count += 1
        print()
        print('%s: %d strings' % (name, count))
        print()
        total += count
    print('total: %d strings' % total)


if __name__ == '__main__':
    main()
