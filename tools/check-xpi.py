#!/usr/bin/env python3
"""Check a QEMU screendump (PPM, P6) of the Xpi X server running userland/src/xpitest.c.

  check-xpi.py SCREEN.ppm

xpitest paints the root window teal (0, 128, 128) and maps an orange (255, 128, 0) window at (100, 100),
300x200. Probes avoid the screen centre and (812, 534), where the X cursor is before and after the injected
pointer motion. Exits 1 and prints the mismatches; a swapped red and blue channel is reported as such.
"""
import sys


def read_ppm(path):
    d = open(path, 'rb').read()
    parts = d.split(None, 4)
    assert parts[0] == b'P6' and parts[3] == b'255', 'not an 8-bit P6 PPM'
    w, h = int(parts[1]), int(parts[2])
    return w, h, parts[4][:w * h * 3]


def main():
    w, h, px = read_ppm(sys.argv[1])
    at = lambda x, y: tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3])
    teal, orange = (0, 128, 128), (255, 128, 0)
    expect = {
        (20, 20): teal, (w - 20, 20): teal, (20, h - 20): teal, (w - 20, h - 20): teal, (600, 650): teal,
        (99, 150): teal, (400, 150): teal,                        # just outside the window's left and right edges
        (100, 100): orange, (399, 299): orange, (250, 200): orange,
    }
    bad = [(p, at(*p), c) for p, c in expect.items() if at(*p) != c]
    for p, got, want in bad:
        print('pixel %s: got %s, want %s' % (p, got, want))
    if bad and all(got == want[::-1] for _, got, want in bad):
        print('red and blue are swapped')
    print('%dx%d screen: %d of %d probes match' % (w, h, len(expect) - len(bad), len(expect)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
