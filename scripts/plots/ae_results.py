import csv
import math
from pathlib import Path
from statistics import mean


def read_csv(path):
    with path.open(newline='') as source:
        yield from csv.DictReader(source)


def memory_cost(row):
    value = float(row['mib_per_tib'])
    if not math.isfinite(value) or value <= 0:
        raise ValueError("Expected a positive LiFT memory cost")
    return value


def accuracy_rows(folder):
    if (folder / 'figure9.csv').is_file():
        for row in read_csv(folder / 'figure9.csv'):
            yield row['name'], row
        return

    paths = [folder / 'metrics.csv'] if (folder / 'metrics.csv').is_file() else sorted(folder.glob('*/metrics.csv'))
    for path in paths:
        for row in read_csv(path):
            label = row['tracker']
            if label.endswith('-Aligned'):
                row['tracker'] = label.removesuffix('-Aligned')
                row['budget'] = 'aligned'
            elif label.startswith(('Chunk ', 'LRU ')):
                row['tracker'] = label.split()[0]
                row['budget'] = str(math.ceil(int(row['budget_bytes']) * 256 / int(row['pages'])))
            yield path.parent.name, row

    if not paths:
        for path in sorted(folder.glob('*/*/metrics.csv')):
            if path.parent.name.isdigit():
                for row in read_csv(path):
                    yield path.parent.parent.name, row


def accuracy(folder):
    samples = {}
    families = {'alibaba': set(), 'tencent': set()}
    memory = {}
    for name, row in accuracy_rows(folder):
        if row['tracker'] == 'Accurate':
            continue
        group = {'A': 'alibaba', 'T': 'tencent'}.get(name[:1])
        if not group or not name[1:].isdigit():
            raise ValueError(f"Figure 9 requires cloud traces, got {name}")
        families[group].add(name)
        streams = int(row['streams'])
        method = row['tracker']
        if method == 'LiFT':
            key = method, streams
            memory.setdefault(streams, []).append(memory_cost(row))
        else:
            if streams != 2 or method not in ('Chunk', 'LRU'):
                raise ValueError(f"Unexpected configuration for {name}: {method}, {streams} streams")
            key = method, row['budget']
        values = samples.setdefault(key, {})
        if name in values:
            raise ValueError(f"Duplicate {name} {key}. Select one run per trace.")
        value = float(row['normalized_w1'])
        if not 0 <= value <= 1:
            raise ValueError(f"Invalid normalized W1 for {name} {key}")
        values[name] = value

    if 2 not in memory:
        raise ValueError("Expected figure9.csv or an accuracy run with metrics.csv")
    columns = []
    order = [(m, b) for m in ('Chunk', 'LRU') for b in ('64', '16', '4', 'aligned')]
    order += [('LiFT', n) for n in sorted(memory)]
    if set(samples) != set(order):
        raise ValueError(f"Unexpected or missing Figure 9 columns: {set(samples) ^ set(order)}")
    for method, setting in order:
        values = samples[method, setting]
        missing = families['alibaba'].union(families['tencent']) - values.keys()
        if missing:
            raise ValueError(f"Missing {method} {setting} for {sorted(missing)}")
        streams = setting if method == 'LiFT' else None
        label = setting
        if streams or setting == 'aligned':
            label = f"{mean(memory[streams or 2]):.2f}"
        column = dict(method=method, streams=streams, memory=label)
        for family, names in families.items():
            column[family] = [values[n] for n in sorted(names)]
        columns.append(column)
    print(f"Figure 9: {sum(map(len, families.values()))} traces, LiFT streams {sorted(memory)}")
    return columns


def placement(folder, policies):
    path = folder / 'summary.csv'
    if not path.is_file():
        raise ValueError(f'Missing {path}')
    with path.open(newline='') as source:
        header = next(csv.reader(source), [])
        if not {'name', 'policy', 'user_pages', 'gc_pages', 'waf', 'mib_per_tib'}.issubset(header):
            raise ValueError(f'Expected WAF or VM results in {path}')
        vm = 'bw_mib_s' in header
    manifest = Path(__file__).resolve().parents[2] / 'FEMU/benchmark/figure12.csv'
    workloads = {}
    for trace in read_csv(manifest):
        group, label = trace['group'], trace['trace_id']
        name = group[0] + label if group in ('Alibaba', 'Tencent') else label
        workloads[name] = group, label
    results = {}
    for row in read_csv(path):
        name = row['name']
        policy = row['policy']
        user, gc = int(row['user_pages']), int(row['gc_pages'])
        if user <= 0 or gc < 0 or abs(float(row['waf']) - (user + gc) / user) > 5.01e-7:
            raise ValueError(f'Invalid WAF for {name} {policy}')
        row['waf'] = (user + gc) / user
        if name not in workloads or policy not in policies:
            raise ValueError(f"Unknown workload or policy: {name} {policy}")
        if policy in results.setdefault(name, {}):
            raise ValueError(f"Duplicate result for {name} {policy}")
        results[name][policy] = row
    selected = [p for p in policies if any(p in trial for trial in results.values())]
    if not selected:
        raise ValueError(f"No results in {path}")
    data = {}
    peaks = []
    for name, (group, label) in workloads.items():
        if name not in results:
            continue
        trial = results[name]
        if set(selected) != trial.keys():
            raise ValueError(f"Missing policies for {name}: {set(selected) - trial.keys()}")
        if 'LiFT' in trial:
            peaks.append(memory_cost(trial['LiFT']))
        entry = dict(label=label)
        for metric, field in [('WAF', 'waf'), ('Bandwidth', 'bw_mib_s')]:
            if metric == 'Bandwidth' and not vm:
                continue
            values = [float(trial[p][field]) for p in selected]
            if any(not math.isfinite(v) or v <= 0 for v in values):
                raise ValueError(f"Invalid {metric} for {name}")
            entry[metric] = values
        data.setdefault(group.replace('DB-FS', 'DB/FS'), []).append(entry)
    if not peaks and any(p.endswith('-Aligned') for p in selected):
        raise ValueError("Missing LiFT memory for aligned policies")
    data['memory'] = mean(peaks) if peaks else None
    print(f"Figure 12: {len(results)} traces, {len(selected)} policies, {path.name}")
    return data, selected, vm
