#!/usr/bin/env python3
"""Convert a polylab v1 .poly script to PLOB3D 0.1 (best effort).

Mechanical changes: the version line; `deg:` options and record fields become `degrees:`;
radian trigonometry becomes degree trigonometry (sin(radians(x)) -> sind(x), atan2(...) in
degrees(...) -> atan2d(...)); materialab `bind` lines become `material.define` with a flat color;
operations outside PLOB3D 0.1 (vertex paint, objects, baking, shots, snapshots, uv.pack/extend)
are commented out with a note. Run: convert_v1.py IN.poly > OUT.plob
"""
import re
import sys

DROP = ('paint.', 'object ', 'bake ', 'bake\n', 'shot ', 'snapshot ', 'uv.pack', 'uv.extend', 'uv.unwrap')

# rough colors for v1 material bindings (linear-ish 0..1)
COLORS = {
    'wood': (0.55, 0.38, 0.22), 'darkwood': (0.3, 0.19, 0.11), 'iron': (0.25, 0.25, 0.27),
    'brass': (0.72, 0.52, 0.25), 'paint': (0.6, 0.62, 0.6), 'stone': (0.45, 0.45, 0.47),
    'metal': (0.6, 0.6, 0.62), 'cushion': (0.55, 0.15, 0.12), 'glass': (0.6, 0.75, 0.8),
}


def matching(s, i):
    """Index of the parenthesis closing the one at s[i]."""
    depth = 0
    for j in range(i, len(s)):
        if s[j] == '(':
            depth += 1
        elif s[j] == ')':
            depth -= 1
            if depth == 0:
                return j
    return -1


def unwrap(line, outer, inner, new):
    """outer(inner(args)) -> new(args)"""
    pat = re.compile(r'\b' + outer + r'\(' + inner + r'\(')
    while True:
        m = pat.search(line)
        if not m:
            return line
        o = m.start() + len(outer)
        close = matching(line, o)
        line = line[:m.start()] + new + '(' + line[m.end():close] + line[close + 1:]


def wrap_call(line, name, new, pre, post):
    """name(args) -> new(pre(args)post)"""
    pat = re.compile(r'(?<![\w.])' + name + r'\(')
    pos = 0
    while True:
        m = pat.search(line, pos)
        if not m:
            return line
        o = m.end() - 1
        close = matching(line, o)
        inner = line[o + 1:close]
        rep = new + '(' + pre + '(' + inner + ')' + post + ')'
        line = line[:m.start()] + rep + line[close + 1:]
        pos = m.start() + len(rep)


def fix_trig(line):
    for f in ('sin', 'cos', 'tan'):
        line = unwrap(line, f, 'radians', f + 'd')
    for f in ('atan2', 'atan', 'asin', 'acos'):
        line = unwrap(line, 'degrees', f, f + 'd')
    for f in ('sin', 'cos', 'tan'):
        line = wrap_call(line, f, f + 'd', '', ' * 180 / PI')
    line = wrap_call(line, 'radians', '', '', ' * PI / 180')
    return line


def convert(src):
    out = ['plob3d 0.1']
    lines = src.split('\n')
    i = 0
    while i < len(lines):
        line = lines[i]
        stripped = line.lstrip()
        # join continuation lines of a dropped statement
        if stripped.startswith(DROP) or stripped.startswith('bind '):
            stmt = [line]
            depth = line.count('[') + line.count('{') + line.count('(') - line.count(']') - line.count('}') - line.count(')')
            while (depth > 0 or stmt[-1].rstrip().endswith(',')) and i + 1 < len(lines):
                i += 1
                stmt.append(lines[i])
                depth += lines[i].count('[') + lines[i].count('{') + lines[i].count('(') - lines[i].count(']') - lines[i].count('}') - lines[i].count(')')
            if stripped.startswith('bind '):
                m = re.match(r"\s*bind\s+'([^']+)'", line)
                name = m.group(1) if m else 'material'
                col = re.search(r"color:\s*\[([^\]]+)\]", ' '.join(stmt))
                if col:
                    rgb = col.group(1)
                else:
                    base = next((k for k in COLORS if k in name), None)
                    r, g, b = COLORS.get(base, (0.7, 0.7, 0.7))
                    rgb = f'{r}, {g}, {b}'
                out.append(f"material.define '{name}', color: [{rgb}]")
            else:
                out.extend('# (v1 only) ' + s for s in stmt)
            i += 1
            continue
        if False and re.match(r'\s*expect apart:', line):
            stmt = [line]
            while stmt[-1].rstrip().endswith(',') and i + 1 < len(lines):
                i += 1
                stmt.append(lines[i])
            out.extend('# (v1 only) ' + s for s in stmt)
            i += 1
            continue
        line = re.sub(r'\bdeg:', 'degrees:', line)
        line = fix_trig(line)
        line = line.replace('.sharpness', '.angle')
        line = line.replace('uv.follow', 'uv.box  # v1: uv.follow')
        out.append(line)
        i += 1
    return '\n'.join(out)


if __name__ == '__main__':
    with open(sys.argv[1]) as f:
        sys.stdout.write(convert(f.read()))
