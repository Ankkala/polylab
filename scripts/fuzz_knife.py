#!/usr/bin/env python3
"""Random knife cuts over a flat, mapped grid, one after another: lines that bend, cross the ones before, start at
their corners, and close.

    scripts/fuzz_knife.py build/plob [count] [seed]

Each cut either fails with a `topology` error or keeps the sheet whole: the same area, no face turned over
or without area, no two corners in one place, and every corner where it is on the picture. Prints the files
that don't, and keeps them. Crossings within the knife's 1 mm of an edge or of each other can leave two
corners 1 mm apart: one in a thousand."""
import os
import random
import subprocess
import sys
import tempfile


def point(r, border):
    q = r.choice([1, 0.5, 0.25, 0.1])
    c = lambda: round(round(r.uniform(-3, 3) / q) * q, 4)
    a, b = c(), c()
    return r.choice([[a, -3], [a, 3], [-3, a], [3, a]]) if border else [a, b]


def program(r):
    steps, corners = [], []
    for _ in range(r.randint(1, 5)):
        k, inside = r.random(), [point(r, False) for _ in range(r.randint(0, 4))]
        ends = lambda: r.choice(corners) if corners and r.random() < 0.5 else point(r, True)
        if k < 0.75:
            line = [ends()] + inside + [ends()]
        else:
            line = inside + [point(r, False), point(r, False)]
            line += [line[0]]
        corners += line
        steps.append('knife [%s]\n' % ', '.join('[%g, %g, 0]' % tuple(p) for p in line))
    return ("plob3d 0.1\ntexture 't', size: [64, 64]\nmaterial.define 'm', texture: 't'\n"
            "add.grid size: 6, divisions: %d, material: 'm'\nuv.fit pixels: [0, 0, 64, 64]\nselect.none\n%s"
            % (r.choice([1, 1, 2, 3]), ''.join(steps)))


def area(points):
    return sum(points[i - 1][0] * p[1] - p[0] * points[i - 1][1] for i, p in enumerate(points)) / 2


def problem(dump, messages):
    """What is wrong with the sheet a cut left, or ''."""
    at, faces, uvs = {}, [], []
    for line in dump.split('\n'):
        w = line.split()
        if line.startswith('v '):
            at[int(w[1])] = [float(x) for x in w[2:4]]
        elif line.startswith('f '):
            faces.append([at[int(x)] for x in w[2:] if x.isdigit()])
        elif line.startswith('  uv'):
            uvs.append([[float(x) for x in c.split(',')] for c in w[1:]])
    if abs(sum(map(area, faces)) - 36) > 1e-6:
        return 'the area is %g' % sum(map(area, faces))
    if any(area(f) <= 0 for f in faces):
        return 'a face without area or turned over'
    if any(abs(u - (x + 3) / 6) > 5e-4 or abs(v - (3 - y) / 6) > 5e-4 for f, c in zip(faces, uvs) for (x, y), (u, v) in zip(f, c)):
        return 'the picture moved'
    return next((m for m in messages.split('\n') if 'warning' in m), '')


def main():
    binary = sys.argv[1]
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 500
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    r, folder, whole, bad = random.Random(seed), tempfile.mkdtemp(prefix='knife'), 0, 0
    for i in range(count):
        path = os.path.join(folder, '%d_%d.plob' % (seed, i))
        with open(path, 'w') as f:
            f.write(program(r))
        try:
            p = subprocess.run([binary, 'dump', path, '--uv'], capture_output=True, text=True, timeout=10)
            errors = [m for m in p.stderr.split('\n') if ' error ' in m]
            what = 'crashed (%d)' % p.returncode if p.returncode < 0 else \
                '' if errors and '[topology]' in errors[0] else errors[0] if errors else problem(p.stdout, p.stderr)
            whole += not errors and not what
        except subprocess.TimeoutExpired:
            what = 'hangs'
        if what:
            bad += 1
            print('%s: %s' % (path, what))
        else:
            os.remove(path)
    print('knife fuzz: %d cuts, %d whole, %d refused, %d wrong' % (count, whole, count - whole - bad, bad))
    if not bad:
        os.rmdir(folder)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
