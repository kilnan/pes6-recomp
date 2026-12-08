import sys
for n in sys.argv[1:]:
    t = {}
    for l in open(f'C:/pes6/work/win/runs/{n}f/times.txt'):
        a, b = l.split(); t[int(a)] = int(b)
    out = [n]
    for a, b in ((4000, 5400), (6400, 10000), (6400, 11600)):
        if a in t and b in t and t[b] > t[a]:
            out.append(f'{a}-{b}: {(b - a) / (t[b] - t[a]):.1f}')
        else:
            out.append(f'{a}-{b}: -')
    out.append(f'last {max(t)}')
    print('  '.join(out))
