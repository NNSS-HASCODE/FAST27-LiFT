import argparse
import csv
import json
import re
import sys
from pathlib import Path
from itertools import groupby
from statistics import mean

POLICIES = ('LiFT', 'NoSep', 'Accurate', 'Chunk64', 'Chunk16', 'LRU64', 'LRU16',
            'Chunk-Aligned', 'LRU-Aligned')


def fail(message):
    sys.exit(f'Cannot collect results: {message}')


def write_csv(path, rows):
    if not rows:
        fail(f'No measurements for {path}')
    with Path(path).open('w', newline='') as f:
        w = csv.DictWriter(f, list(rows[0]), lineterminator='\n')
        w.writeheader()
        w.writerows(rows)


def read_csv(path):
    with Path(path).open(newline='') as f:
        return list(csv.DictReader(f))


def one(text, label):
    lines = [line.split(label, 1)[1] for line in text.splitlines() if label in line]
    if len(lines) != 1:
        fail(f'Expected exactly one {label} report')
    return dict(pair.split('=', 1) for pair in lines[0].split())


def parse_ftl(log, row, policy, peak, layout):
    text = log.read_text(errors='replace')
    method = policy
    if policy.startswith('Chunk'):
        method = 'Chunk'
    elif policy.startswith('LRU'):
        method = 'LRU'

    device = one(text, 'FTL layout: ')
    if device['policy'] != method or int(device['logical_pages']) != row['logical_pages']:
        fail(f'Unexpected workload or tracker in {log}')
    if (int(device['segment_pages']) != layout['segment_mib'] * 256 or
            int(device['subsegments']) != layout['segment_mib'] // layout['subsegment_mib'] or
            int(device['op_percent']) != layout['op_percent'] or
            int(device['gc_policy']) != int(layout['gc_policy'] == 'greedy')):
        fail(f'Device settings changed in {log}')

    writes = one(text, 'FTL writes: ')
    user = int(writes['user'])
    gc = int(writes['gc'])
    if user <= 0 or user + gc != int(writes['total']):
        fail(f'Incomplete write counts in {log}')

    memory = {}
    cost = 0
    if method != 'NoSep':
        memory = one(text, method + ' memory: ')
        cost = int(memory['peak_bytes'])
        if policy.endswith('-Aligned') and int(memory['budget_bytes']) != peak:
            fail(f'Incorrect aligned budget in {log}')
    return dict(name=row['name'], policy=policy, user=user, gc=gc, waf=(user + gc) / user,
                chunk_pages=int(memory.get('chunk_pages', 0)), entries=int(memory.get('entries', 0)),
                logical_pages=row['logical_pages'],
                peak_bytes=cost, peak_mib=cost / 1048576, mib_per_tib=cost * 256 / row['logical_pages'])


def waf_summary(rows, output):
    for name, group in groupby(rows, key=lambda r: r['name']):
        cases = list(group)
        print(f"\n{name}  |  {cases[0]['user']:,} measured user write pages")
        print(f"{'Tracker':<16} {'Memory Cost (MiB)':>17} {'Memory Cost (MiB/TiB)':>23} {'WAF':>12}")
        for r in cases:
            label = r['policy']
            if label in ('Chunk64', 'Chunk16'):
                label = f"Chunk {r['chunk_pages'] * 4}KB"
            elif label in ('LRU64', 'LRU16'):
                label = f"LRU {100 * r['entries'] / r['logical_pages']:.4f}%"
            rate = f"{r['mib_per_tib']:,.4f}"
            if r['policy'].endswith(('64', '16')):
                rate = r['policy'][-2:]
            print(f"{label:<16} {r['peak_mib']:>17.6f} {rate:>23} {r['waf']:>12.6f}")
    print(f"\nResults: {output / 'summary.csv'}")


def vm_summary(rows, gains, output):
    print(f"\n{'Trace':<12} {'Tracker':<14} {'WAF':>10} {'Write BW (MiB/s)':>18} {'Write P99 (ms)':>16}")
    for r in rows:
        print(f"{r['name']:<12} {r['policy']:<14} {r['waf']:>10.6f} "
              f"{r['bw_mib_s']:>18.2f} {r['p99_ms']:>16.3f}")
    if gains:
        print(f"\n{'LiFT vs':<16} {'WAF reduction':>15} {'Write BW gain':>16} {'P99 reduction':>16}")
        for g in gains:
            print(f"{g['baseline']:<16} {g['waf_reduction_pct']:>+14.2f}% "
                  f"{g['bandwidth_gain_pct']:>+15.2f}% {g['p99_reduction_pct']:>+15.2f}%")
    print(f"\nResults: {output / 'summary.csv'}")
    if gains:
        print(f"Gains:   {output / 'gains.csv'}")


def summarize(rows, output, vm=False):
    if not vm:
        order = ('NoSep', 'Accurate', 'LiFT', 'Chunk64', 'Chunk16', 'Chunk-Aligned',
                 'LRU64', 'LRU16', 'LRU-Aligned')
        rows = [r for _, group in groupby(rows, key=lambda r: r['name'])
                for r in sorted(group, key=lambda r: order.index(r['policy']))]
    table = []
    for r in rows:
        row = dict(name=r['name'], policy=r['policy'], user_pages=r['user'], gc_pages=r['gc'])
        for key in ('waf', 'peak_mib', 'mib_per_tib'):
            row[key] = f"{r[key]:.6f}"
        if vm:
            row['bw_mib_s'] = f"{r['bw_mib_s']:.6f}"
            row['p99_ms'] = f"{r['p99_ms']:.6f}"
        table.append(row)
    write_csv(output / 'summary.csv', table)
    if not vm:
        waf_summary(rows, output)
        return
    lift = {r['name']: r for r in rows if r['policy'] == 'LiFT'}
    gains = []
    for p in POLICIES:
        if not lift or p == 'LiFT':
            continue
        subset = [r for r in rows if r['policy'] == p]
        if not subset:
            continue
        if len(subset) != len(lift):
            fail(f'Incomplete comparison for {p}')
        result = dict(baseline=p, workloads=len(subset))
        for field, key, scale in [('waf', 'waf_reduction_pct', -100),
                                  ('bw_mib_s', 'bandwidth_gain_pct', 100),
                                  ('p99_ms', 'p99_reduction_pct', -100)]:
            result[key] = scale * mean(lift[r['name']][field] / r[field] - 1 for r in subset)
        gains.append(result)
    if gains:
        write_csv(output / 'gains.csv', gains)
    vm_summary(rows, gains, output)


def parse_vm(folder, row, policy, peak, layout):
    for name in ('guest.log', 'fio.json'):
        if not (folder / name).is_file():
            fail(f'Missing {folder / name}')
    v = parse_ftl(folder / 'femu.log', row, policy, peak, layout)
    trace = (folder / 'guest.log').read_text(errors='replace')
    matches = re.findall(r'TRACE_RESULT reads=(\d+) writes=(\d+) skipped=(\d+) clipped=(\d+) pages=(\d+)', trace)
    if len(matches) != (2 if row['warm_lines'] else 1):
        fail(f'Missing replay window in {folder}')
    reads, writes, skipped, clipped, pages = map(int, matches[-1])
    if reads + writes + skipped != row['measure_lines']:
        fail(f'Measurement window mismatch in {folder}')
    if row['warm_lines'] and sum(map(int, matches[0][:3])) != row['warm_lines']:
        fail(f'Warmup mismatch in {folder}')
    if pages != v['user']:
        fail(f'Guest/FTL write volume mismatch in {folder}')
    fio = json.loads((folder / 'fio.json').read_text())
    if len(fio.get('jobs', [])) != 1:
        fail(f'Expected one fio job in {folder}')
    job, = fio['jobs']
    wr = job['write']
    if not writes or not wr['clat_ns'].get('percentile'):
        fail(f'No measured write latencies in {folder}')
    if (job['error'] or wr['total_ios'] != writes or job['read']['total_ios'] != reads
            or wr['clat_ns']['N'] != writes or not wr['bw_bytes']
            or any(job[d][k] for d in ('read', 'write') for k in ('short_ios', 'drop_ios'))):
        fail(f'Incomplete fio replay in {folder}')
    v.update(bw_mib_s=wr['bw_bytes'] / 1048576,
             p99_ms=wr['clat_ns']['percentile']['99.000000'] / 1e6,
             reads=reads, writes=writes, skipped=skipped, clipped=clipped)
    return v


def parse_userspace(log, row, policy, peak, layout):
    v = parse_ftl(log, row, policy, peak, layout)
    text = log.read_text()
    for phase in ('warm', 'measure'):
        win = one(text, f'WINDOW phase={phase} ')
        if (sum(int(win[k]) for k in ('reads', 'writes', 'skipped')) != row[phase + '_lines']
                or (phase == 'measure' and int(win['pages']) != v['user'])):
            fail(f'Incomplete {phase} window in {log}')
        for key in ('reads', 'writes', 'skipped', 'clipped', 'pages'):
            v[phase + '_' + key] = int(win[key])
    return v


def collect_ftl(args, rows):
    results = []
    vm = args.mode == 'vm'
    layout = dict(segment_mib=args.segment_mib, subsegment_mib=args.subsegment_mib,
                  gc_policy=args.gc_policy, op_percent=args.op_percent)
    for row in rows:
        if args.check_case and row['name'] != args.check_case[0]:
            continue
        case_root = args.output if len(rows) == 1 else args.output / row['name']
        peak = None
        counts = set()
        for policy in args.policies:
            if vm:
                folder = case_root / policy
                v = parse_vm(folder, row, policy, peak, layout)
                fields = ('user', 'reads', 'writes', 'skipped', 'clipped')
            else:
                log = case_root / 'logs' / (policy + '.log')
                v = parse_userspace(log, row, policy, peak, layout)
                fields = ('warm_reads', 'warm_writes', 'warm_skipped', 'warm_clipped', 'warm_pages',
                          'measure_reads', 'measure_writes', 'measure_skipped', 'measure_clipped', 'measure_pages')
            counts.add(tuple(v[k] for k in fields))
            if len(counts) != 1:
                fail(f"Different I/O counts for {row['name']}")
            if policy == 'LiFT':
                peak = v['peak_bytes']
            if args.check_case and policy == args.check_case[1]:
                return
            results.append(v)
    if args.check_case:
        fail('Unknown trace or policy')
    with (args.output / 'config.txt').open('w') as f:
        print(f"Mode: {args.mode}", file=f)
        print("Trackers:", *args.policies, file=f)
        print(f"Segment: {args.segment_mib} MiB", file=f)
        print(f"Subsegment: {args.subsegment_mib} MiB", file=f)
        print(f"Overprovisioning: {args.op_percent}%", file=f)
        print(f"GC: {args.gc_policy}", file=f)
        if args.numa:
            print(f"NUMA node: {args.numa}", file=f)
        for row in rows:
            print(f"\nTrace: {row['name']} ({row['group']})", file=f)
            print(f"Logical capacity: {row['logical_pages'] // 262144} GiB", file=f)
            print(f"Warmup requests: {row['warm_lines']}", file=f)
            print(f"Measured requests: {row['measure_lines']}", file=f)
    summarize(results, args.output, vm)


def read_config(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def main():
    cli = argparse.ArgumentParser(description='Validate completed measurements and write CSV tables. Uses only the standard library.')
    cli.add_argument('output', type=Path)
    cli.add_argument('--check-case', nargs=2, metavar=('TRACE', 'POLICY'))
    args = cli.parse_args()
    folder = args.output / '.state'
    for file in ('run.conf', 'inputs.csv'):
        if not (folder / file).is_file():
            fail(f'Missing {folder / file}')
    settings = read_config(folder / 'run.conf')
    rows = read_csv(folder / 'inputs.csv')
    if not rows or len({r['name'] for r in rows}) != len(rows):
        fail('Expected unique workload names in the input manifest')
    for row in rows:
        if not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]*', row['name']):
            fail('Invalid workload ID')
        for k in ('logical_pages', 'warm_lines', 'measure_lines'):
            row[k] = int(row[k])
    args.mode = settings['mode']
    args.numa = settings.get('numa')
    args.segment_mib = int(settings['segment_mib'])
    args.subsegment_mib = int(settings['subsegment_mib'])
    args.gc_policy = settings['gc_policy']
    if args.mode in ('userspace', 'vm'):
        args.op_percent = int(settings['op_percent'])
        args.policies = settings['policies'].split(',')
        names = set(args.policies)
        if not names or len(names) != len(args.policies) or not names.issubset(POLICIES):
            fail('Invalid policy list')
        collect_ftl(args, rows)
    else:
        fail('Unknown experiment mode')


if __name__ == '__main__':
    main()
