"""Summarise one s2.84 BS console log, optionally restricting the block range."""
import argparse
from collections import Counter, defaultdict
from pathlib import Path
import re


def report(lines, start=0, stop=None):
    groups = defaultdict(list)
    targets = defaultdict(Counter)
    peaks = []
    memory = Counter()
    seen = set()
    context = None
    gpu = []
    player = []
    dropped = 0
    gpu_n = player_n = job_n = 0
    job_group = None
    detail = defaultdict(lambda: defaultdict(Counter))
    for line in lines:
        # Async reports have their own windows, independent of BS block IDs.
        m = re.search(r'GPU profile: ([\d.]+) ms per frame over (\d+) frames', line)
        if m:
            gpu_n = int(m[2])
            gpu.append((float(m[1]), gpu_n))
        elif gpu_n:
            part = re.match(r'\s+([\d.]+) ms  (.+)', line)
            if part:
                label = part[2].split('  (')[0].strip()
                detail['GPU'][label].update(n=gpu_n, ms=gpu_n * float(part[1]))
            else:
                gpu_n = 0
        m = re.search(r'\[BP\] Pl0000 .*? (\d+) timed, .*?mean ([\d.]+) ms', line)
        if m:
            player_n = int(m[1])
            player.append((float(m[2]), player_n))
        m = re.search(r'\[BP\] (\w+) inclusive .*?mean/player ([\d.]+) ms', line)
        if m and player_n:
            detail['Pl0000'][m[1]].update(n=player_n, ms=player_n * float(m[2]))
        m = re.search(r'\[jobs\] (usual|long): (\d+) frames', line)
        if m:
            job_group, job_n = m[1], int(m[2])
        m = re.search(r'\[jobs\]\s+([A-F0-9]{8}): .*?wall ([\d.]+).*?wait ([\d.]+)', line)
        if m and job_n:
            detail[job_group][m[1]].update(n=job_n, ms=job_n * float(m[2]), wait=job_n * float(m[3]))
        if '[BS] ' not in line:
            continue
        row = dict(re.findall(r'(\w+)=([^\s]+)', line.split('[BS] ', 1)[1]))
        try:
            if 'block' in row:
                context = None
                b = int(row['block'])
                if b < start or (stop is not None and b >= stop):
                    continue
                if b in seen:
                    raise SystemExit('Plusieurs sessions détectées. Utiliser un seul log.')
                phase = row['phase']
                stats = {k: float(row[k]) for k in
                         'n gaps samples avg p95 max late slow wait workerCpu physics objects lock'.split()}
                if stats['n'] + stats['gaps'] + stats['samples'] != 118:
                    raise ValueError
                # Reject only the corrupt counter. A wrapped u64 tick delta
                # produces trillions of ms per frame in BS log 134, block 70.
                if not 0 <= stats['workerCpu'] < 1e9:
                    print(f"Bloc {b} : workerCpu aberrant exclu de la moyenne CPUw")
                    del stats['workerCpu']
                seen.add(b)
                context = (b, phase)
                groups[phase].append(stats)
            elif context is None:
                continue
            elif 'site' in row:
                total, hits, lost = (int(row[k]) for k in ('total', 'hits', 'lost'))
                counts = targets[row['site']]
                counts['total'] += total
                counts['lost'] += lost
                counts['top_' + row['top']] += hits
            elif row.get('delta') == '0':
                peaks.append((float(row['work']), context, line.split('[BS] ', 1)[1].strip()))
            elif 'memcpy' in row or 'creates' in row:
                memory.update({k: int(v) for k, v in row.items()})
        except (KeyError, ValueError):
            dropped += 1
    if not groups:
        raise SystemExit('Aucun bloc BS complet dans cette sélection.')
    print(f'{len(seen)} blocs, {max(seen)-min(seen)+1-len(seen)} manquants, {dropped} lignes invalides')
    print('Phase      blocs images écarts sondes  moy.ms   >16,67   >20   attente   CPUw   phys    obj')
    for phase, rows in sorted(groups.items()):
        def total(k):
            return int(sum(r[k] for r in rows))
        n = total('n')
        def mean(k):
            count = sum(r['n'] for r in rows if k in r)
            return sum(r[k] * r['n'] for r in rows if k in r) / count if count else float('nan')
        print(f"{phase:10} {len(rows):5} {n:6} {total('gaps'):6} {total('samples'):6} "
              f"{mean('avg'):7.3f} {total('late'):8} {total('slow'):5} {mean('wait'):9.3f} "
              f"{mean('workerCpu'):6.2f} {mean('physics'):6.2f} {mean('objects'):6.2f}")
        if phase == 'physics':
            print(f"  Acquisition cumulée du verrou Havok par image {mean('lock'):.3f} ms")
    if len(groups) < 7:
        print('Rotation incomplète dans la sélection.')
    print('Compteurs des blocs entiers', dict(memory))
    print('Pires images par bloc, jusqu’à 10 exemples')
    for _, (b, phase), text in sorted(peaks, reverse=True)[:10]:
        print(b, phase, text)
    print('Sites les plus fréquents, part minimale de la cible indiquée et pertes')
    for site, c in sorted(targets.items(), key=lambda x: -x[1]['total'])[:20]:
        key = max((k for k in c if k.startswith('top_')), key=c.get)
        if c['total']:
            print(f"{site} {c['total']:9} {key[4:]} >={100*c[key]/c['total']:.2f}% perdus={c['lost']}")
    for title, pairs in [('GPU', gpu), ('Pl0000', player)]:
        n = sum(count for _, count in pairs)
        print(title, 'sur le log entier', f'{sum(x*k for x,k in pairs)/n:.3f} ms (n={n})'
              if n else 'aucune mesure exploitable')

    for title, entries in sorted(detail.items()):
        print(title, 'sur le log entier, moyennes sur les rapports contenant la ligne')
        rows = sorted(entries.items(), key=lambda item: -item[1]['ms'])
        for name, c in rows[:8]:
            if c['n']:
                extra = f" attente={c['wait']/c['n']:.3f}" if 'wait' in c else ''
                print(f"  {name} {c['ms']/c['n']:.3f} ms{extra} n={c['n']}")


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    parser.add_argument('--start', type=int, default=0)
    parser.add_argument('--stop', type=int, help='exclusive')
    args = parser.parse_args()
    with args.log.open(encoding='utf-8', errors='replace') as f:
        report(f, args.start, args.stop)
