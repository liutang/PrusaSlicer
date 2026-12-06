import re, sys, collections, json
def analyze(fn):
    names = {}; L = open(fn, errors='ignore').read().split('\n')
    z = None; tool = None; obj = None; typ = None; h = None; curz = 0.0
    E = collections.defaultdict(float); N = collections.Counter(); Zs = collections.defaultdict(set)
    rows = []; leaks = 0; m600 = []; first_z = None
    for l in L:
        if l.startswith(';Z:'):
            z = float(l[3:]); first_z = first_z if first_z is not None else z
        m = re.match(r'^\s*(T\d+) S1', l)
        if m: tool = m.group(1); leaks += tool == 'T8'
        m = re.match(r'^M486 A(.*)', l)
        if m: names[len(names)] = m.group(1).strip()
        m = re.match(r'^M486 S(-?\d+)', l)
        if m: obj = int(m.group(1))
        if l.startswith(';TYPE:'): typ = l[6:]
        if l.startswith(';HEIGHT:'): h = float(l[8:])
        if l.startswith('M600'): m600.append((z, tool))
        m = re.search(r'SPIKE_SUBLAYER virtual=9 comp=(\d) z=([\d.]+)', l)
        if m: rows.append((z, int(m.group(1)), float(m.group(2))))
        m = re.match(r'^G1 [^;]*Z([\d.]+)', l)
        if m: curz = float(m.group(1))
        m = re.match(r'^G1 [^;]*[XY][^;]*E([\d.]+)', l)
        if m:
            k = (names.get(obj, obj), typ, tool)
            E[k] += float(m.group(1)); N[k] += 1; Zs[(z, k)].add((round(curz, 3), h))
    flips = sum(1 for i in range(1, len(rows)) if rows[i][0] == rows[i-1][0] and rows[i][2] < rows[i-1][2])
    return dict(E=E, N=N, Zs=Zs, rows=rows, flips=flips, leaks=leaks, m600=m600, first_z=first_z, names=names)
if __name__ == '__main__':
    r = analyze(sys.argv[1])
    print(sys.argv[1], 'passes', len(r['rows']), 'flips', r['flips'], 'T8', r['leaks'], 'objects', r['names'])
