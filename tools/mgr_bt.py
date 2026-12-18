"""Read one s2.85 BT log. A burst includes six follow-up frames per activity tail."""
import argparse
from collections import defaultdict
import math
from pathlib import Path
import re


def read(lines):
    episodes = defaultdict(list)
    done, invalid = set(), set()
    last = -1
    for line in lines:
        if '[BT] ' not in line:
            continue
        fields = dict(re.findall(r'(\w+)=(\S+)', line.split('[BT] ', 1)[1]))
        ep = int(fields.get('ep', fields.get('done', -1)))
        if ep < 0:
            continue
        if ep in done:
            raise SystemExit('Épisode répété. Fournir un seul journal.')
        try:
            arm = fields['arm']
            if arm not in ('A', 'B') or (episodes[ep] and arm != episodes[ep][0]['arm']):
                raise ValueError
            frame = int(fields['frame'])
            if 'done' in fields:
                done.add(ep)
                continue
            if frame <= last:
                raise ValueError
            last = frame
            row = {k: int(fields[k]) for k in
                   'calls step batches largest accepted held made pending deferred oversized changed'.split()}
            for k in 'work interval cut create peak batch s20 s21'.split():
                row[k] = float(fields[k])
                if not math.isfinite(row[k]) or row[k] < 0:
                    raise ValueError
            if row['peak'] > row['batch'] or row['batch'] > row['create']:
                raise ValueError
            episodes[ep].append(dict(row, frame=frame, arm=arm, ep=ep))
        except (KeyError, ValueError):
            invalid.add(ep)
    valid = {e: rows for e, rows in episodes.items() if e in done - invalid and rows}
    if not valid:
        raise SystemExit('Aucune séquence BT complète. Vérifier le TOML et attendre après la découpe.')
    print(f'{len(valid)} séquences complètes, {len(episodes)-len(valid)} exclues')
    return valid


def p95(rows, key):
    return sorted(r[key] for r in rows)[math.ceil(.95 * len(rows)) - 1]


def report(episodes):
    print('Série  bras  images  appels  reports BT  >20ms  max travail  max création isolée  max lot  attente estimée max')
    groups = defaultdict(list)
    for e, rows in sorted(episodes.items()):
        arm = rows[0]['arm']
        groups[arm].extend(rows)
        print(f"{e:5} {arm:>5} {len(rows):7} {sum(r['calls'] for r in rows):7}"
              f" {sum(r['changed'] for r in rows):11} {sum(r['work']>20 for r in rows):6}"
              f" {max(r['work'] for r in rows):12.3f} {max(r['peak'] for r in rows):19.3f}"
              f" {max(r['batch'] for r in rows):8.3f} {max(r['deferred'] for r in rows):12}")
    for arm, rows in sorted(groups.items()):
        peaks = [r for r in rows if r['calls']]
        print(f"{arm} sur {len(rows)} images enregistrées, p95 travail {p95(rows,'work'):.3f} ms,"
              f" intervalles >20 ms {sum(r['interval']>20 for r in rows)},"
              f" travail >=100 ms {sum(r['work']>=100 for r in rows)},"
              f" premiers lots hors budget {sum(r['oversized'] for r in rows)}")
        for r in sorted(peaks, key=lambda x: -x['create'])[:5]:
            print(' ', ' '.join(f'{k}={r[k]}' for k in
                  'ep frame work interval cut create peak step batch calls batches largest changed'.split()))
    if not groups.get('A') or not any(r['changed'] for r in groups.get('B', [])):
        print('Comparaison non concluante. Témoin absent ou aucun report spécifique à B.')
    print('Comparer les séries de charge similaire, y compris les images suivantes. Les durées se recouvrent.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=Path)
    args = parser.parse_args()
    with args.log.open(encoding='utf-8', errors='replace') as f:
        report(read(f))
