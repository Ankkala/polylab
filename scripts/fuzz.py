#!/usr/bin/env python3
"""Random-program fuzzer: generates PLOB3D files from random operation sequences and runs them
through a plob binary (build it with -fsanitize=address,undefined). Any crash, sanitizer report
or timeout is a bug; errors reported as diagnostics are fine.

    scripts/fuzz.py BINARY [COUNT] [SEED]
"""
import os
import random
import subprocess
import sys
import tempfile

PRIMS = [
    "add.cube size: {s3}, at: {p}, divisions: {d}",
    "add.cube at: {p}",
    "add.plane size: {s2}, at: {p}",
    "add.grid divisions: {d2}, at: {p}",
    "add.cylinder segments: {seg}, cap: '{cap}', at: {p}, axis: '{ax}'",
    "add.cone segments: {seg}, radiusTop: {r0}, at: {p}",
    "add.uvSphere segments: {seg}, rings: {rings}, at: {p}",
    "add.quadSphere divisions: {d}, at: {p}",
    "add.torus at: {p}",
    "add.circle segments: {seg}, at: {p}",
]
SELECT = [
    "select.all", "select.none", "select.invert", "select.linked", "select.grow", "select.shrink",
    "select.faces '{dir}', allowEmpty: true",
    "select.faces where: f => f.{c} > {v}, allowEmpty: true",
    "select.faces near: {p}",
    "select.edges where: e => e.{c} > {v}, allowEmpty: true",
    "select.edges axis: '{ax}', allowEmpty: true",
    "select.edges boundary: true, allowEmpty: true",
    "select.verts where: v => v.{c} < {v}, allowEmpty: true",
    "select.mode '{mode}'",
    "select.all '{mode}'",
    "select.boundary",
    "select.loop near: {p}",
    "select.ring near: {p}",
    "select.last 'sides'",
]
OPS = [
    "extrude {f}", "extrude {f}, mode: '{emode}'", "extrude {p}", "inset {fs}", "inset {fs}, individual: true",
    "inset {fs}, depth: {f}", "loopCut {ax}: {v}", "loopCut near: {p}, cuts: {n}", "loopCut {ax}: [{v}, {v2}], selected: true",
    "subdivide {n}", "bevel {fs}", "bevel {fs}, segments: {n}", "bevel {fs}, angle: 30", "bridge", "fill", "gridFill",
    "delete", "delete '{only}'", "dissolve", "merge", "merge 'first'", "collapse", "weld 0.01", "duplicate", "flip",
    "triangulate", "poke {f}", "circularize", "spin 'z', {deg}, steps: {n}", "mirror '{ax}'", "mirror '{ax}', selected: true",
    "array count: {n}, offset: {p}", "array count: {n}, rotate: {{ axis: 'z', degrees: {deg} }}", "solidify {fs}",
    "subsurf", "twist {deg}", "taper {fs}", "bend {deg}, toward: '+x'", "move {p}", "move {p}, falloff: 0.5",
    "scale {f}", "scale {s3}, pivot: 'individual'", "rotate '{dir}', {deg}", "rotate {p}, {deg}, pivot: 'bounds'",
    "align {ax}: {v}", "push {f}", "randomize 0.05", "moveTo 'cursor'", "drag [{p}, {s3}]", "cursorToSelected", "smooth angle: 30",
    "flat", "markSharp", "crease", "material 'm{n}'", "tag 't{n}'", "uv.box", "uv.planar", "uv.cylinder",
    "bisect {ax}: {v}", "bisect {ax}: {v}, clear: 'inner'",
    "uv.rotate {deg}, individual: true", "uv.scale {f}, pivot: 'bounds'", "symmetrize '-{ax}'", "symmetrize '+{ax}', at: {v}, selected: true",
]


def rnd(r):
    num = lambda lo, hi: round(r.uniform(lo, hi), 3)
    vec = lambda lo, hi: f"[{num(lo, hi)}, {num(lo, hi)}, {num(lo, hi)}]"
    return {
        's3': vec(0.1, 2), 's2': f"[{num(0.1, 2)}, {num(0.1, 2)}]", 'p': vec(-1.5, 1.5), 'd': r.randint(1, 3),
        'd2': f"[{r.randint(1, 4)}, {r.randint(1, 4)}]", 'seg': r.choice([3, 4, 6, 8, 12]),
        'cap': r.choice(['ngon', 'fan', 'none', 'quads', 'grid']), 'ax': r.choice('xyz'), 'r0': r.choice([0, 0.2]),
        'rings': r.randint(2, 6), 'dir': r.choice(['+x', '-x', '+y', '-y', '+z', '-z']), 'c': r.choice('xyz'),
        'v': num(-1, 1), 'v2': num(-1, 1), 'mode': r.choice(['face', 'edge', 'vert']), 'f': num(-0.5, 0.5),
        'fs': num(0.01, 0.3), 'emode': r.choice(['region', 'normals', 'individual']), 'n': r.randint(1, 4),
        'only': r.choice(['faces', 'edges', 'verts']), 'deg': r.choice([15, 45, 90, 180, 360, -30]),
    }


def program(r):
    """Start from real geometry; mostly select something sensible right before each operation,
    so programs get deep into the operations instead of stopping at the first step."""
    lines = ['plob3d 0.1', r.choice(PRIMS).format(**rnd(r))]
    for _ in range(r.randint(3, 30)):
        k = r.random()
        if k < 0.12:
            lines.append(r.choice(PRIMS).format(**rnd(r)))
            continue
        if k < 0.75:
            lines.append(r.choice(["select.all", "select.faces '{dir}', allowEmpty: true", "select.linked",
                                   "select.faces where: f => f.{c} > {v}, allowEmpty: true"] + SELECT).format(**rnd(r)))
        lines.append(r.choice(OPS).format(**rnd(r)))
    return '\n'.join(lines) + '\n'


def main():
    binary = sys.argv[1]
    count = int(sys.argv[2]) if len(sys.argv) > 2 else 500
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    r = random.Random(seed)
    bad = 0
    ok = 0
    steps = 0
    with tempfile.TemporaryDirectory() as d:
        for i in range(count):
            src = program(r)
            path = os.path.join(d, f'f{i}.plob')
            with open(path, 'w') as f:
                f.write(src)
            try:
                p = subprocess.run([binary, 'check', path], capture_output=True, text=True, timeout=30)
            except subprocess.TimeoutExpired:
                print(f'--- TIMEOUT (case {i})\n{src}')
                bad += 1
                continue
            ok += p.returncode == 0
            for line in p.stdout.splitlines():
                if 'steps ' in line and '/' in line:
                    try:
                        steps += int(line.split('steps ')[1].split('/')[0])
                    except ValueError:
                        pass
            if p.returncode not in (0, 1) or 'Sanitizer' in p.stderr or 'runtime error' in p.stderr:
                print(f'--- CRASH rc={p.returncode} (case {i})\n{src}\n{p.stderr[-3000:]}')
                bad += 1
                if bad >= 5:
                    break
    print(f'fuzz: {count} programs ({ok} ran to the end, {steps} steps run), {bad} failures')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
