from __future__ import annotations

import argparse
from ae_results import placement
import math
from pathlib import Path

from matplotlib import font_manager
from reportlab.lib.colors import HexColor
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen import canvas


FONT = "Sans"
FONT_BOLD = "Sans-Bold"
EMPHASIS_FONT = "Sans-Semibold"
TEXT = HexColor("#000000")
GRID = HexColor("#D9DEE5")
EDGE = HexColor("#111111")
SCHEMES = (
    ("NoSep", "No Separation", "#BAB0AC"),
    ("Accurate", "Accurate", "#8C6BB1"),
    ("Chunk64", "Chunk 64 MiB", "#D27D2D"),
    ("Chunk16", "Chunk 16 MiB", "#F0B44D"),
    ("Chunk-Aligned", "Chunk", "#F9E2A0"),
    ("LRU64", "LRU 64 MiB", "#34699A"),
    ("LRU16", "LRU 16 MiB", "#7CA4C8"),
    ("LRU-Aligned", "LRU", "#C1D6E8"),
    ("LiFT", "LiFT", "#32D74B"),
)
PAGE_WIDTH = 508.0
PAGE_HEIGHT = 155.0
PLOT_LEFT = 34.0
TICK_LABEL_PAD = 3.0
COLUMN_TICK_CLEARANCE = 3.0
WORKLOAD_LABEL_GAP = 5.0
WORKLOAD_EDGE_PAD = 1.0
PANEL_Y = ((85.0, 125.0), (35.0, 75.0))
AXIS_LABEL_X = 8.0
AXIS_LABEL_LINE_GAP = 9.0
BAR_FILL = 0.90
TICK_SIZE = 8.0
WORKLOAD_SIZE = 8.0
AXIS_SIZE = 8.2
LEGEND_SIZE = 9.3


def draw_series_rect(c: canvas.Canvas, x: float, y: float, width: float,
                     height: float, strategy: str, color: str, *, edge_width: float = 0.25) -> None:
    c.setFillColor(HexColor(color))
    c.rect(x, y, width, height, fill=1, stroke=0)
    c.setStrokeColor(EDGE)
    c.setLineWidth(edge_width)
    c.rect(x, y, width, height, fill=0, stroke=1)


def text(c: canvas.Canvas, x: float, y: float, value: str, size: float, *, bold: bool = False, anchor: str = "center", font: str | None = None) -> None:
    c.setFillColor(TEXT)
    c.setFont(font or (FONT_BOLD if bold else FONT), size)
    if anchor == "left":
        c.drawString(x, y, value)
    elif anchor == "right":
        c.drawRightString(x, y, value)
    else:
        c.drawCentredString(x, y, value)


def panel_scale(metric: str, group_name: str):
    if metric == "WAF":
        if group_name == "Alibaba":
            return 0.0, 2.6, [0.0, 0.5, 1.0, 1.5, 2.0, 2.5]
        if group_name == "Tencent":
            return 0.0, 2.1, [0.0, 0.5, 1.0, 1.5, 2.0]
        return 0.0, 7.0, [0.0, 2.0, 4.0, 6.0]
    if metric == "Bandwidth":
        if group_name == "DB/FS":
            return 0.0, 450.0, [0.0, 100.0, 200.0, 300.0, 400.0]
        if group_name == "Alibaba":
            return 0.0, 1200.0, [0.0, 400.0, 800.0, 1200.0]
        return 0.0, 1400.0, [0.0, 400.0, 800.0, 1200.0]
    raise ValueError(f"unknown metric: {metric}")


def axis_multiplier(metric: str) -> float:
    return 1.0 if metric == "WAF" else 100.0


def tick_label(metric: str, value: float) -> str:
    if metric == "WAF":
        return f"{value:.1f}"
    return f"{value / axis_multiplier(metric):g}"


def register_fonts() -> None:
    family = ["Arial", "Liberation Sans", "Helvetica", "DejaVu Sans"]
    for name, weight in ((FONT, "normal"), (FONT_BOLD, "bold"), (EMPHASIS_FONT, "semibold")):
        prop = font_manager.FontProperties(family=family, weight=weight)
        pdfmetrics.registerFont(TTFont(name, font_manager.findfont(prop)))


def panel_bounds(groups, width) -> list[tuple[float, float]]:
    gaps = [
        TICK_LABEL_PAD + COLUMN_TICK_CLEARANCE + pdfmetrics.stringWidth("100", FONT, TICK_SIZE)
        for name, _workloads in groups[1:]
    ]
    minimum_steps = []
    for _name, workloads in groups:
        widths = [pdfmetrics.stringWidth(w, FONT, WORKLOAD_SIZE) for w in workloads]
        minimum_steps.append(max(
            max(widths) + 2 * WORKLOAD_EDGE_PAD,
            max(((left + right) / 2 + WORKLOAD_LABEL_GAP for left, right in zip(widths, widths[1:])), default=0),
        ))
    available = width - 4.0 - PLOT_LEFT - sum(gaps)
    if sum(len(workloads) * step for (_name, workloads), step in zip(groups, minimum_steps)) > available:
        raise ValueError("workload labels do not fit the requested figure width")
    low, high = 0.0, available
    for _ in range(60):
        step = (low + high) / 2
        used = sum(len(workloads) * max(step, minimum) for (_name, workloads), minimum in zip(groups, minimum_steps))
        if used <= available:
            low = step
        else:
            high = step
    bounds = []
    left = PLOT_LEFT
    for index, ((_name, workloads), minimum) in enumerate(zip(groups, minimum_steps)):
        right = left + len(workloads) * max(low, minimum)
        bounds.append((left, right))
        if index < len(gaps):
            left = right + gaps[index]
    return bounds


def draw_panel(
    c: canvas.Canvas,
    *,
    x0: float,
    x1: float,
    bottom: float,
    top: float,
    group_name: str,
    workloads: tuple[str, ...],
    metric: str,
    ylabel: tuple[str, ...] | None,
    show_workload_labels: bool,
    schemes,
    rows: dict[tuple[str, str, str], dict[str, float]],
) -> None:
    lower, upper, tick_values = panel_scale(metric, group_name)
    peak = max(rows[group_name, w, p][metric] for w in workloads for p, _, _ in schemes)
    if peak > upper:
        step = tick_values[1]
        while peak > step * 6:
            step *= 2
        upper = math.ceil(peak / step) * step
        tick_values = [i * step for i in range(round(upper / step) + 1)]
    def transform(value):
        return (value - lower) / (upper - lower)

    height = top - bottom
    c.setStrokeColor(GRID)
    c.setLineWidth(0.43)
    for tick in tick_values:
        y = bottom + transform(tick) * height
        c.line(x0, y, x1, y)
        text(c, x0 - TICK_LABEL_PAD, y - 2.7, tick_label(metric, tick), TICK_SIZE, anchor="right")
    if ylabel:
        c.saveState()
        c.translate(AXIS_LABEL_X, (bottom + top) / 2)
        c.rotate(90)
        for line_index, line in enumerate(ylabel):
            text(c, 0, -line_index * AXIS_LABEL_LINE_GAP, line, AXIS_SIZE,
                 font=EMPHASIS_FONT if line_index == 0 else FONT)
        c.restoreState()

    group_step = (x1 - x0) / len(workloads)
    bar_width = min(42 if len(workloads) > 1 else 95, group_step * BAR_FILL) / len(schemes)
    total_width = len(schemes) * bar_width
    for index, workload in enumerate(workloads):
        center = x0 + (index + 0.5) * group_step
        start = center - total_width / 2
        for scheme_index, (strategy, _label, color) in enumerate(schemes):
            value = rows[(group_name, workload, strategy)][metric]
            if not lower <= value <= upper:
                raise ValueError(f"{metric} value outside plotted range: {workload}/{strategy}={value}")
            y = bottom + transform(value) * height
            draw_series_rect(c, start + scheme_index * bar_width, bottom,
                             bar_width, y - bottom, strategy, color)
        if show_workload_labels:
            text(c, center, bottom - 9.0, workload, WORKLOAD_SIZE)
    c.setStrokeColor(EDGE)
    c.setLineWidth(0.6)
    c.rect(x0, bottom, x1 - x0, height, fill=0, stroke=1)


def draw_legend(c: canvas.Canvas, schemes, width_pt, lift_memory_mb, font=EMPHASIS_FONT):
    swatch_width, swatch_height = 10.5, 7.5
    text_gap, item_gap = 3.0, 8.0
    entries = []
    widths = []
    for strategy, label, color in schemes:
        if strategy in ("LiFT", "Chunk-Aligned", "LRU-Aligned"):
            lines = [label, f"{lift_memory_mb:.2f} MiB"]
        else:
            lines = label.split(" ", 1) if label.startswith(("Chunk ", "LRU ")) else [label]
        entries.append((lines, strategy, color))
        text_width = max(
            pdfmetrics.stringWidth(line, font, LEGEND_SIZE)
            for line in lines
        )
        widths.append(swatch_width + text_gap + text_width)
    total_width = sum(widths) + item_gap * (len(entries) - 1)
    if total_width > width_pt - 8 and len(entries) > 1:
        item_gap = (width_pt - 8 - sum(widths)) / (len(entries) - 1)
        if item_gap < 1 and font == EMPHASIS_FONT:
            return draw_legend(c, schemes, width_pt, lift_memory_mb, FONT)
        if item_gap < 1:
            raise ValueError("Legend too wide. Install Arial or Liberation Sans.")
        total_width = width_pt - 8
    x = (width_pt - total_width) / 2
    for (lines, strategy, color), width in zip(entries, widths):
        draw_series_rect(c, x, 135.0, swatch_width, swatch_height,
                         strategy, color, edge_width=0.35)
        baselines = (141.5, 131.5) if len(lines) > 1 else (136.5,)
        text_center = x + swatch_width + text_gap + (width - swatch_width - text_gap) / 2
        for line, baseline in zip(lines, baselines):
            text(c, text_center, baseline, line, LEGEND_SIZE, font=font)
        x += width + item_gap


def plot(data, output, schemes=SCHEMES, vm=True):
    groups = []
    rows = {}
    for family in ("Alibaba", "Tencent", "DB/FS"):
        if not data.get(family):
            continue
        labels = []
        for entry in data[family]:
            label = str(entry["label"])
            if label in labels:
                raise ValueError(f"Duplicate label in {family}: {label}")
            labels.append(label)
            for metric in (("WAF", "Bandwidth") if vm else ("WAF",)):
                for (strategy, _, _), v in zip(schemes, entry[metric], strict=True):
                    rows.setdefault((family, label, strategy), {})[metric] = float(v)
        if not labels:
            raise ValueError(f"Empty group: {family}")
        groups.append((family, tuple(labels)))
    lift_memory_mb = data["memory"]
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    register_fonts()
    count = sum(len(labels) for _, labels in groups)
    width = min(PAGE_WIDTH, max(252, 76 + 48 * len(schemes), 48 * count))
    shift = 0 if vm else 50
    c = canvas.Canvas(
        str(output), pagesize=(width, 138 - shift), pageCompression=1,
        initialFontName=FONT, initialFontSize=TICK_SIZE,
    )
    c.translate(0, -12 - shift)
    c.setFillColor(HexColor("#FFFFFF"))
    c.rect(0, 0, width, PAGE_HEIGHT, fill=1, stroke=0)
    draw_legend(c, schemes, width, lift_memory_mb)
    bounds = panel_bounds(groups, width)
    for (group_name, _workloads), (x0, x1) in zip(groups, bounds):
        text(c, (x0 + x1) / 2, 13.5 + shift, group_name, 9.5, bold=True)

    rowspecs = (
        ("WAF", ("WAF",)),
        ("Bandwidth", ("Bandwidth", "(×100 MiB/s)")),
    )
    if not vm:
        rowspecs = rowspecs[:1]
    for row_index, (metric, ylabel) in enumerate(rowspecs):
        bottom, top = PANEL_Y[row_index]
        for col_index, ((group_name, workloads), (x0, x1)) in enumerate(zip(groups, bounds)):
            draw_panel(
                c,
                x0=x0,
                x1=x1,
                bottom=bottom,
                top=top,
                group_name=group_name,
                workloads=workloads,
                metric=metric,
                ylabel=ylabel if col_index == 0 else None,
                show_workload_labels=row_index == len(rowspecs) - 1,
                schemes=schemes, rows=rows,
            )
    c.showPage()
    c.save()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description='Figure 12 · WAF and write bandwidth.')
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    data, selected, vm = placement(args.input, [s[0] for s in SCHEMES])
    plot(data, args.output, [s for s in SCHEMES if s[0] in selected], vm)
    print(args.output)
