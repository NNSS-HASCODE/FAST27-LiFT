import csv
import sys
from pathlib import Path


def fail(message):
    sys.exit(f'Cannot collect results: {message}')


def read_csv(path):
    with Path(path).open(newline='') as f:
        return list(csv.DictReader(f))


def read_metrics(folder, pages, rates, streams=2):
    path = folder / ('all' if streams == 2 else 'lift')
    rows = read_csv(path / 'metrics.csv')
    curves = read_csv(path / 'quantiles.csv')
    reference = [int(q['ui_pages']) for q in curves if q['tracker'] == 'Accurate']
    expected = 2 + 2 * (len(rates) + 1) if streams == 2 else 2
    if len(rows) != expected or len(curves) != 100 * expected or len(reference) != 100:
        fail(f'Incomplete replay in {path}')
    for row in rows:
        if int(row['streams']) != streams or int(row['pages']) != pages or row['samples'] != rows[0]['samples']:
            fail(f'Inconsistent replay in {path}')

    if streams == 2:
        first = read_csv(folder / 'lift' / 'metrics.csv')
        if rows[:2] != first or curves[:200] != read_csv(folder / 'lift' / 'quantiles.csv'):
            fail(f'Accurate or LiFT changed between replays in {folder}')
        peak = first[1]['peak_bytes']
        if any(r['budget_bytes'] != peak for r in rows if r['budget'] == 'aligned'):
            fail(f'Incorrect matched budget in {folder}')
        rows.sort(key=lambda r: r['tracker'] == 'LRU')
    return rows, reference


def write_results(raw, records):
    labels = {(r['tracker'], r['budget']): (tracker_label(r), r['mib_per_tib']) for r in records}
    for filename in ('uid.csv', 'quantiles.csv'):
        with (raw / filename).open('w', newline='') as output:
            writer = csv.writer(output, lineterminator='\n')
            for group in (('Accurate', 'LiFT', 'Chunk'), ('LRU',)):
                with (raw / 'all' / filename).open(newline='') as source:
                    rows = csv.reader(source)
                    header = next(rows)
                    if 'Accurate' in group:
                        writer.writerow(['tracker', 'mib_per_tib', *header[2:]])
                    for method, budget, *values in rows:
                        if method in group:
                            writer.writerow([*labels[method, budget], *values])

    fields = ('tracker', 'peak_bytes', 'mib_per_tib', 'samples', 'fallback', 'capped',
              'w1_mib', 'normalized_w1', 'streams', 'budget_bytes', 'pages')
    with (raw / 'metrics.csv').open('w', newline='') as output:
        writer = csv.DictWriter(output, fields, lineterminator='\n')
        writer.writeheader()
        for r in records:
            row = {key: r[key] for key in fields}
            row['tracker'] = tracker_label(r)
            writer.writerow(row)


def tracker_label(row):
    if row['budget'] == 'aligned':
        return row['tracker'] + '-Aligned'
    if row['tracker'] == 'Chunk':
        return f"Chunk {int(row['chunk_pages']) * 4}KB"
    if row['tracker'] == 'LRU':
        coverage = 100 * int(row['lru_entries']) / int(row['pages'])
        return f"LRU {coverage:.4f}%"
    return row['tracker']


def ordered_rows(records):
    fixed = [r for r in records if r['tracker'] in ('Accurate', 'LiFT')]
    chunks = {r['budget']: r for r in records if r['tracker'] == 'Chunk'}
    lrus = {r['budget']: r for r in records if r['tracker'] == 'LRU'}
    for tier in chunks:
        if chunks[tier]['budget_bytes'] != lrus[tier]['budget_bytes']:
            fail(f'Chunk and LRU budgets differ for {tier}')

    tiers = sorted(chunks, key=lambda k: (int(chunks[k]['peak_bytes']), int(lrus[k]['peak_bytes'])),
                   reverse=True)
    return fixed + [chunks[k] for k in tiers] + [lrus[k] for k in tiers]


def summarize(raw, name, pages, rates):
    folder = raw.parent
    records, _ = read_metrics(raw, pages, rates)
    records = ordered_rows(records)
    accurate = records[0]
    write_results(raw, records)
    header = ('Tracker', 'Memory Cost (MiB)', 'Memory Cost (MiB/TiB)', 'W1 (MiB)')
    print(f"\n{name}  |  {int(accurate['samples']):,} overwrites  |  W1 vs Accurate (p1-p100)")
    print(f"{header[0]:<16} {header[1]:>17} {header[2]:>23} {header[3]:>14}")
    with (raw / 'summary.csv').open('w', newline='') as output:
        writer = csv.writer(output, lineterminator='\n')
        writer.writerow(header)
        for r in records:
            label = tracker_label(r)
            if r['budget'] in rates:
                rate = display = r['budget']
            else:
                rate = r['mib_per_tib']
                display = f"{float(rate):,.4f}"
            writer.writerow([label, f"{float(r['peak_mib']):.6f}", f"{float(rate):.6f}",
                             f"{float(r['w1_mib']):.6f}"])
            print(f"{label:<16} {float(r['peak_mib']):>17,.6f} {display:>23} "
                  f"{float(r['w1_mib']):>14,.2f}")
    for filename in ('uid.csv', 'quantiles.csv', 'metrics.csv', 'summary.csv'):
        (raw / filename).replace(folder / filename)
    print(f"\nResults: {folder}")
    print("Files: summary.csv, metrics.csv, uid.csv, quantiles.csv")


def summarize_batch(folder, manifest, rates):
    fields = ('name', 'tracker', 'budget', 'streams', 'pages', 'samples', 'w1_mib',
              'normalized_w1', 'peak_bytes', 'mib_per_tib')
    table = []
    for trace in read_csv(manifest):
        name = trace['group'][0] + trace['trace_id']
        pages = int(trace['logical_pages'])
        for streams in (2, 4, 8, 16, 32):
            path = folder / name / str(streams)
            records, quantiles = read_metrics(path, pages, rates, streams)
            accurate = records[0]
            if streams == 2:
                reference = quantiles, accurate['samples']
            elif (quantiles, accurate['samples']) != reference:
                fail(f'Accurate reference changed in {path}')
            for row in records:
                if row['tracker'] != 'Accurate':
                    table.append(dict(row, name=name))
    with (folder / 'figure9.csv').open('w', newline='') as f:
        writer = csv.DictWriter(f, fields, extrasaction='ignore', lineterminator='\n')
        writer.writeheader()
        writer.writerows(table)
    print(f"{len(table)} measurements saved to {folder / 'figure9.csv'}")


if __name__ == '__main__':
    if sys.argv[1] == '--batch':
        summarize_batch(Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4:])
    else:
        summarize(Path(sys.argv[1]), sys.argv[2], int(sys.argv[3]), sys.argv[4:])
