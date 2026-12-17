import argparse
import csv
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from statistics import mean
from typing import NamedTuple


ROOT = Path(__file__).resolve().parents[1]
SIMULATOR = ROOT / 'accuracy/lfs_simulator'
STREAMS = (2, 4, 8)
SIZES = (8, 32, 128, 512)
USER_STAGES = ('start', 'offset', 'subsegment')
GC_STAGES = tuple(f'gc{i}' for i in range(6))


class Configuration(NamedTuple):
    stage: str
    streams: int = 2
    segment_mib: int = 1024
    subsegment_mib: int = 32
    ui_mode: str = 'subsegment'
    gc_depth: int = 3
    ui_filter: str = 'all'


def read_csv(path):
    with path.open(newline='') as source:
        return list(csv.DictReader(source))


def write_csv(path, rows):
    with path.open('w', newline='') as out:
        writer = csv.DictWriter(out, list(rows[0]), lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def cohort(figure):
    segment, streams = (8192, 8) if figure == 10 else (1024, 2)
    size = segment * 256
    workloads = {}
    for row in read_csv(ROOT / 'scripts/figure9.csv'):
        pages = int(row['logical_pages'])
        physical = (115 * pages + 100 * size - 1) // (100 * size)
        prefill = (pages + size - 1) // size
        if physical - prefill > streams + 3:
            workloads[row['group'][0] + row['trace_id']] = row
    return workloads


def configurations(figure):
    if figure == 10:
        return [Configuration('gc3', streams, 8192, size, ui_filter='nonreset')
                for streams in STREAMS for size in SIZES]

    user = [
        Configuration('start', subsegment_mib=1024, ui_mode='slta', gc_depth=0, ui_filter='user'),
        Configuration('offset', subsegment_mib=1024, ui_mode='offset', gc_depth=0, ui_filter='user'),
        Configuration('subsegment', gc_depth=0, ui_filter='user'),
    ]
    return user + [Configuration(stage, gc_depth=depth) for depth, stage in enumerate(GC_STAGES)]


def run_case(args, name, row, cfg):
    case = f's{cfg.streams}-{cfg.subsegment_mib}MiB' if args.figure == 10 else cfg.stage
    folder = args.root / name / case
    metrics = folder / 'metrics.csv'
    quantiles = folder / 'quantiles.csv'
    pages = int(row['logical_pages'])
    if not metrics.is_file() or not quantiles.is_file():
        print(f'{name}  {case}  {cfg.ui_mode}  GC depth {cfg.gc_depth}', flush=True)
        folder.mkdir(parents=True, exist_ok=True)
        with (folder / 'run.log').open('w') as log:
            subprocess.run([SIMULATOR, '--trace', args.trace_home / row['trace_path'],
                            '--format', row['trace_type'], '--pages', str(pages),
                            '--tracker', 'lift', '--output-mode', 'summary',
                            '--streams', str(cfg.streams), '--segment-mib', str(cfg.segment_mib),
                            '--subsegment-mib', str(cfg.subsegment_mib), '--ui-mode', cfg.ui_mode,
                            '--gc-depth', str(cfg.gc_depth), '--gc-policy', 'cost-benefit',
                            '--ui-filter', cfg.ui_filter, '--output', folder], stdout=log, check=True)

    accurate, lift = read_csv(metrics)
    curves = read_csv(quantiles)
    reference = [int(r['ui_pages']) for r in curves if r['tracker'] == 'Accurate']
    estimate = [int(r['ui_pages']) for r in curves if r['tracker'] == 'LiFT']
    if len(reference) != 100 or len(estimate) != 100 or accurate['samples'] != lift['samples']:
        raise ValueError(f'Unpaired UI distributions in {folder}')
    if args.figure == 10:
        scores = dict(w1_mib=float(lift['histogram_w1_mib']), w1_p100_mib=lift['w1_mib'])
    else:
        scores = dict(w1_mib=lift['w1_mib'])
    return dict(name=name, **cfg._asdict(), pages=pages, user_pages=lift['user_pages'],
                gc_pages=lift['gc_pages'], samples=lift['samples'], fallback=lift['fallback'],
                capped=lift['capped'], excluded_missing=lift.get('excluded_missing', 0),
                excluded_over_cap=lift.get('excluded_over_cap', 0), **scores,
                peak_bytes=lift['peak_bytes'], mib_per_tib=lift['mib_per_tib'])


def summarize(figure, records, names):
    fields = ('w1_mib', 'w1_p100_mib', 'mib_per_tib') if figure == 10 else ('w1_mib', 'mib_per_tib')
    summary = []
    for cfg in configurations(figure):
        group = [r for r in records if r['stage'] == cfg.stage and r['streams'] == cfg.streams
                 and r['subsegment_mib'] == cfg.subsegment_mib]
        if len(group) != len(names) or {r['name'] for r in group} != set(names):
            raise ValueError(f'Unpaired workloads for {cfg.stage}')
        averages = {field: mean(float(r[field]) for r in group) for field in fields}
        summary.append(dict(streams=cfg.streams, subsegment_mib=cfg.subsegment_mib,
                            stage=cfg.stage, workloads=len(group), **averages))
    return summary


def main():
    parser = argparse.ArgumentParser(description='LiFT sensitivity and design breakdown')
    parser.add_argument('figure', type=int, choices=(10, 11))
    parser.add_argument('--trace-home', type=Path, default=os.getenv('TRACES', '/mnt/data'))
    parser.add_argument('--id', help='Run one trace, e.g. A771 or A470')
    parser.add_argument('--preview', action='store_true')
    args = parser.parse_args()
    jobs = int(os.getenv('JOBS', '10'))
    if jobs < 1:
        parser.error('JOBS must be positive')
    workloads = cohort(args.figure)
    if args.id:
        if args.id not in workloads:
            parser.error(f'{args.id} is outside the Figure {args.figure} cohort')
        workloads = {args.id: workloads[args.id]}
    args.root = ROOT / 'results' / f'figure{args.figure}'
    folder = args.root / args.id if args.id else args.root
    configs = configurations(args.figure)
    unit = 'trace' if len(workloads) == 1 else 'traces'
    print(f'{len(workloads)} {unit} | {len(configs)} runs per trace | JOBS={jobs}', flush=True)
    ordered = sorted(workloads, key=lambda k: -int(workloads[k]['input_bytes']))
    for name in ordered:
        trace = args.trace_home / workloads[name]['trace_path']
        if not trace.is_file():
            parser.error(f'Missing trace: {trace}')
    if args.preview:
        print(' '.join(ordered))
        return
    if not os.access(SIMULATOR, os.X_OK):
        parser.error("Run 'bash scripts/build_accuracy.sh' first.")

    def run_trace(name):
        rows = [run_case(args, name, workloads[name], cfg) for cfg in configs]
        if args.figure == 11:
            writes = {(r['user_pages'], r['gc_pages']) for r in rows}
            if len(writes) != 1:
                raise ValueError(f'Inconsistent replay for {name}')
            for stages in (USER_STAGES, GC_STAGES):
                if len({r['samples'] for r in rows if r['stage'] in stages}) != 1:
                    raise ValueError(f'Unpaired UI distributions for {name}')
        return rows

    with ThreadPoolExecutor(jobs) as pool:
        records = [r for rows in pool.map(run_trace, ordered) for r in rows]
    summary = summarize(args.figure, records, workloads)
    write_csv(folder / f'figure{args.figure}.csv', records)
    write_csv(folder / 'summary.csv', summary)
    print(f'Results: {folder}')


if __name__ == '__main__':
    main()
