#!/usr/bin/env python3
"""Check a QEMU screendump (PPM, P6) of the Xpi X server running Window Maker and userland/src/xpitest.c.

  check-xpi.py SCREEN.ppm [--gstest] [--window X,Y,W,H]

What the screen must show (docs/x11-gnustep-plan.md, phases 1 and 2):
- Window Maker's workspace background, solid (80, 80, 117) (its default WorkspaceBack, rgb:50/50/75, set by
  wmsetbg);
- the Dock's top tile at (w - 64, 0), 64x64, with the default IconBack, a diagonal gradient from rgb:a6/a6/b6 to
  rgb:51/55/61 (probed at its edges, clear of the Window Maker logo in the middle, which needs libtiff);
- xpitest's orange (255, 128, 0) window at (100, 100), 300x200;
- the X cursor (Window Maker's root cursor, black and white) at (812, 534), where three injected serial mouse
  reports of (100, 50) take it from the centre, and nothing left at the centre.
With --gstest (phase 3), also userland/src/gstest.m's GNUstep window: a 400x300 rectangle of (32, 160, 96)
(its content view; the label and button on it cover a little), anywhere on the screen, with Window Maker's title
bar above it.
With --window (GWorkspace's file viewer, its content as xwait reports it): the rectangle lies in the screen's
free upper right (clear of the centre, the pointer's end point, the Dock and the probes) and is drawn: at least
90% of its pixels are neither the background nor gstest's green.
The Clip (top left), GNUstep's main menus below it (x < 123, y < 281, over the orange window's top left corner)
and the bottom left corner (application icons) are not probed. Exits 1 and prints the
mismatches; a swapped red and blue channel is reported as such.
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
    root, orange = (80, 80, 117), (255, 128, 0)
    exact = {
        (200, 20): root, (w - 200, 20): root, (40, 600): root, (w - 20, h - 20): root, (600, 650): root,
        (99, 290): root, (400, 150): root,                        # just outside the window's left and right edges
        (100, 299): orange, (123, 100): orange, (399, 299): orange, (250, 200): orange,
    }
    # Dock tile gradient: light at the top left, dark at the bottom right (within a few levels of wraster's)
    near = {(w - 59, 5): (158, 158, 174), (w - 59, 25): (150, 153, 168), (w - 6, 58): (87, 91, 103)}
    bad = [(p, at(*p), c) for p, c in exact.items() if at(*p) != c]
    bad += [(p, at(*p), c) for p, c in near.items() if max(abs(a - b) for a, b in zip(at(*p), c)) > 12]
    for p, got, want in bad:
        print('pixel %s: got %s, want %s' % (p, got, want))
    if bad and all(got == want[::-1] for _, got, want in bad):
        print('red and blue are swapped')
    n = len(exact) + len(near)

    # the cursor: black and white pixels next to (812, 534), the root colour only at the centre
    box = [at(x, y) for x in range(806, 831) for y in range(528, 557)]
    black, white = box.count((0, 0, 0)), box.count((255, 255, 255))
    centre = [at(x, y) for x in range(w // 2 - 20, w // 2 + 20) for y in range(h // 2 - 20, h // 2 + 20)]
    cursor_ok = black >= 20 and white >= 20 and all(c == root for c in centre)
    print('cursor near (812, 534): %d black and %d white pixels; centre %s' %
          (black, white, 'clear' if all(c == root for c in centre) else 'not clear'))
    print('%dx%d screen: %d of %d probes match, cursor %s' %
          (w, h, n - len(bad), n, 'ok' if cursor_ok else 'MISSING'))
    gs_ok = True
    if '--gstest' in sys.argv[2:]:
        gs_ok = check_gstest(w, h, at, root)
    win_ok = True
    if '--window' in sys.argv[2:]:
        x, y, ww, wh = (int(v) for v in sys.argv[sys.argv.index('--window') + 1].split(','))
        win_ok = check_window(w, h, at, root, x, y, ww, wh)
    sys.exit(1 if bad or not cursor_ok or not gs_ok or not win_ok else 0)


def check_window(w, h, at, root, x, y, ww, wh):
    green = (32, 160, 96)
    inside = 0 <= x and 0 <= y and x + ww <= w and y + wh <= h and ww >= 100 and wh >= 100
    # the free area: right of the screen centre's box and of the orange window, above the pointer's end point,
    # left of the Dock column
    placed = inside and x >= 540 and y >= 40 and x + ww <= 950 and y + wh <= 520
    pts = [at(px, py) for py in range(y, y + wh) for px in range(x, x + ww)] if inside else []
    drawn = sum(1 for c in pts if c != root and c != green)
    ok = placed and pts and drawn >= 0.9 * len(pts)
    print('window at (%d, %d) %dx%d: %s, %d of %d pixels drawn: %s' %
          (x, y, ww, wh, 'in the free area' if placed else 'NOT in the free area', drawn, len(pts),
           'ok' if ok else 'WRONG'))
    return bool(ok)


def check_gstest(w, h, at, root):
    green = (32, 160, 96)
    pts = [(x, y) for y in range(h) for x in range(w) if at(x, y) == green]
    if not pts:
        print('gstest: no (32, 160, 96) pixels: window MISSING')
        return False
    x0, x1 = min(p[0] for p in pts), max(p[0] for p in pts)
    y0, y1 = min(p[1] for p in pts), max(p[1] for p in pts)
    bw, bh = x1 - x0 + 1, y1 - y0 + 1
    fill = len(pts) / float(bw * bh)
    size_ok = abs(bw - 400) <= 2 and abs(bh - 300) <= 2 and fill >= 0.8
    # Window Maker's title bar: the rows just above the content are neither the content nor the background, and
    # have light (title text) and dark pixels
    bar = [at(x, y) for y in range(max(0, y0 - 16), y0 - 2) for x in range(x0, x1 + 1)] if y0 > 16 else []
    foreign = [c for c in bar if c != green and c != root]
    light = sum(1 for c in foreign if min(c) >= 200)
    dark = sum(1 for c in foreign if max(c) <= 80)
    bar_ok = bool(bar) and len(foreign) >= 0.9 * len(bar) and light >= 10 and dark >= 10
    print('gstest: (32, 160, 96) rectangle at (%d, %d) %dx%d, %.0f%% filled; title bar: %d of %d pixels foreign, '
          '%d light, %d dark: window %s' % (x0, y0, bw, bh, 100 * fill, len(foreign), len(bar), light, dark,
                                            'ok' if size_ok and bar_ok else 'WRONG'))
    return size_ok and bar_ok


if __name__ == '__main__':
    main()
