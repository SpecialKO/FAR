# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""ease_fit.py <watch.csv> <column> [--seconds 5.5] [--periods 1 6]

How fast a value closes the gap to where it is going after being pushed away once: the rate r in
a' = r (T - a).  Record the value with Special K's sk_watch (2 ms, a few seconds), write it once with
sk_write while that runs, save the watch, and give its CSV and the value's column (time is column 0).
The largest jump in the recording is taken as the push.

The target may sway (the Pod's hover does): T = c + A sin(wt + p), w searched over the periods given
in seconds; a still target fits with A near 0.  An ease that goes a share k of the way each frame at
60 FPS has r = -60 ln(1 - k), so 0.02 -> 1.212/s.  Fixed, r is the same at any frame rate; a
per-frame ease doubles it at 120 FPS.  Needs numpy.
"""
import argparse, csv, math

import numpy as np


def main ():
    ap = argparse.ArgumentParser (description = __doc__, formatter_class = argparse.RawDescriptionHelpFormatter)
    ap.add_argument ('csv')
    ap.add_argument ('column', type = int)
    ap.add_argument ('--seconds', type = float, default = 5.5, help = 'how much after the push to fit')
    ap.add_argument ('--periods', type = float, nargs = 2, default = (1.0, 6.0), help = "the shortest and longest period of the target's sway, in seconds")
    a = ap.parse_args ()

    rows = list (csv.reader (open (a.csv))) [1:]
    t = np.array ([float (r [0])        for r in rows])
    v = np.array ([float (r [a.column]) for r in rows])
    keep = [0] + [i for i in range (1, len (v)) if v [i] != v [i - 1]]      # one sample per frame: the changes
    t, v = t [keep], v [keep]
    k = int (np.argmax (np.abs (np.diff (v)))) + 1                         # the push
    t, v = t [k:] - t [k], v [k:]
    m = t < a.seconds
    t, v = t [m], v [m]
    if len (t) < 20:
        raise SystemExit ('Only %d frames after the push' % len (t))

    def solve (w, r):
        X = np.stack ([np.ones_like (t), np.sin (w * t), np.cos (w * t), np.exp (-r * t)], 1)
        c, *_ = np.linalg.lstsq (X, v, rcond = None)
        e = X @ c - v
        return float (e @ e), c

    def best_rate (w):                      # golden-section search in log r, 0.01 .. 100 per second
        lo, hi = math.log (0.01), math.log (100.0)
        for _ in range (60):
            x1, x2 = lo + (hi - lo) * 0.382, lo + (hi - lo) * 0.618
            if solve (w, math.exp (x1)) [0] < solve (w, math.exp (x2)) [0]: hi = x2
            else:                                                          lo = x1
        r = math.exp ((lo + hi) / 2)
        return solve (w, r) [0], r

    best = (float ('inf'), 0.0, 0.0)
    for w in np.arange (2 * math.pi / a.periods [1], 2 * math.pi / a.periods [0], 0.01):
        e, r = best_rate (w)
        if e < best [0]:
            best = (e, w, r)
    e, w, r = best
    _, c = solve (w, r)

    print ('%d frames over %.2f s (%.0f FPS): rate %.3f /s (%.4f of the way per 60 FPS frame), push %.3f, '
           'sway %.3f over %.2f s, rms %.4f' % (len (t), t [-1], len (t) / t [-1], r, 1 - math.exp (-r / 60), c [3],
           math.hypot (c [1], c [2]), 2 * math.pi / w, (e / len (t)) ** 0.5))


if __name__ == '__main__':
    main ()
