from __future__ import annotations

import argparse
from ae_results import accuracy
import math
from collections import defaultdict
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple

import matplotlib as mpl
mpl.use("Agg")
import matplotlib.pyplot as plt
from cycler import cycler
from matplotlib import transforms
from matplotlib.patches import Patch, Rectangle
from matplotlib.ticker import AutoMinorLocator, FormatStrFormatter

Strategy = tuple[str, int, int | None]
WORKLOAD_ORDER = ("alibaba", "tencent")
WORKLOAD_LABELS = {"alibaba": "Alibaba", "tencent": "Tencent"}
WORKLOAD_COLORS = {"alibaba": "#D55E00", "tencent": "#0072B2"}
BOX_ALPHA = 0.84
BOX_WIDTH = 0.24
BOX_EDGE = "#000000"
BOX_ZORDER = 3.2
MEDIAN_ZORDER = 4.4
BOX_NODE_MARKER_SIZE = 9.0
BOX_NODE_COLLISION_SCALE = 1.15
BOX_NODE_X_SPACING = 0.038
ACCURACY_DEFAULT_GROUP_GAP = 0.35
ACCURACY_GROUP_GAPS = {
    ("Chunk", "LRU"): 0.05,
    ("LRU", "LiFT"): 0.35,
}
LIFT_ZOOM_INSET_X_PAD_LEFT = 0.39
LIFT_ZOOM_INSET_X_PAD_RIGHT = 0.43
LIFT_ZOOM_SELECTION_X_PAD = 0.42
LIFT_ZOOM_ARROW_EDGE_GAP = 0.058
LIFT_ZOOM_ARROW_MUTATION_SCALE = 8.5
LIFT_ZOOM_ARROW_COLOR = "#000000"
LIFT_ZOOM_ARROW_ALPHA = 0.82
LIFT_ZOOM_Y_STEP = 0.002
LIFT_ZOOM_INSET_Y = 0.405
LIFT_ZOOM_INSET_HEIGHT = 0.445
LIFT_ZOOM_LABEL_Y = 1.025
LIFT_ZOOM_SELECTION_Y_MIN = -0.106
LIFT_ZOOM_SELECTION_Y_MAX = 0.108
LIFT_SEPARATOR_LEFT_SHIFT = 0.20
WORKLOAD_BOX_OFFSETS = {
    "alibaba": -0.18,
    "tencent": 0.18,
}

ORIGINLAB_PALETTE = (
    "#1F1F1F",
    "#D62728",
    "#1F77B4",
    "#2CA02C",
    "#9467BD",
    "#FF7F0E",
    "#17BECF",
    "#7F7F7F",
)

def apply_style():
    family = ["Arial", "Liberation Sans", "Helvetica", "DejaVu Sans"]
    font_family = "sans"
    math_fontset = "dejavusans"
    base_font_size = 8.6
    grid = False
    color_cycle = ORIGINLAB_PALETTE

    mpl.rcParams.update(
        {
            "figure.dpi": 150,
            "figure.facecolor": "white",
            "savefig.dpi": 600,
            "savefig.facecolor": "white",
            "savefig.edgecolor": "white",
            "savefig.bbox": "tight",
            "savefig.pad_inches": 0.02,
            "font.family": font_family,
            "font.sans-serif": family,
            "font.serif": family,
            "font.size": base_font_size,
            "mathtext.fontset": math_fontset,
            "axes.facecolor": "white",
            "axes.edgecolor": "#1F1F1F",
            "axes.linewidth": 0.85,
            "axes.labelsize": base_font_size,
            "axes.labelpad": 3.0,
            "axes.titlesize": base_font_size,
            "axes.titlepad": 4.0,
            "axes.grid": grid,
            "axes.axisbelow": True,
            "axes.prop_cycle": cycler(color=list(color_cycle)),
            "grid.color": "#D8D8D8",
            "grid.linewidth": 0.45,
            "grid.linestyle": "-",
            "lines.linewidth": 1.35,
            "lines.markersize": 4.2,
            "lines.markeredgewidth": 0.7,
            "patch.linewidth": 0.8,
            "errorbar.capsize": 2.5,
            "xtick.direction": "in",
            "ytick.direction": "in",
            "xtick.top": True,
            "ytick.right": True,
            "xtick.major.size": 3.2,
            "ytick.major.size": 3.2,
            "xtick.minor.size": 1.8,
            "ytick.minor.size": 1.8,
            "xtick.major.width": 0.8,
            "ytick.major.width": 0.8,
            "xtick.minor.width": 0.65,
            "ytick.minor.width": 0.65,
            "xtick.labelsize": base_font_size - 0.6,
            "ytick.labelsize": base_font_size - 0.6,
            "xtick.minor.visible": True,
            "ytick.minor.visible": True,
            "legend.fontsize": base_font_size - 0.6,
            "legend.frameon": False,
            "legend.borderpad": 0.2,
            "legend.handlelength": 1.5,
            "legend.handletextpad": 0.45,
            "legend.labelspacing": 0.25,
            "pdf.fonttype": 42,
            "ps.fonttype": 42,
            "svg.fonttype": "none",
        }
    )


def style_axes(
    ax: plt.Axes,
    boxed: bool = True,
    minor_ticks: bool = True,
    grid: Optional[bool] = None,
) -> plt.Axes:
    for spine in ax.spines.values():
        spine.set_linewidth(0.85)
        spine.set_color("#1F1F1F")
        spine.set_visible(boxed)

    ax.tick_params(axis="both", which="both", direction="in", top=boxed, right=boxed)
    ax.tick_params(axis="both", which="major", length=3.2, width=0.8, pad=2.0)
    ax.tick_params(axis="both", which="minor", length=1.8, width=0.65)

    if minor_ticks:
        ax.minorticks_on()
    else:
        ax.minorticks_off()

    if grid is not None:
        ax.grid(grid, which="major", color="#D8D8D8", linewidth=0.45)

    return ax

def finite_values(values: Iterable[float]) -> List[float]:
    return [value for value in values if isinstance(value, (int, float)) and math.isfinite(value)]


def percentile(values: Sequence[float], ratio: float) -> float:
    if not values:
        return math.nan
    ordered = sorted(values)
    if ratio <= 0:
        return ordered[0]
    if ratio >= 1:
        return ordered[-1]
    position = (len(ordered) - 1) * ratio
    lower = int(position)
    upper = min(lower + 1, len(ordered) - 1)
    fraction = position - lower
    return ordered[lower] + (ordered[upper] - ordered[lower]) * fraction


def workload_offset(values_by_workload: Dict[str, Dict[Strategy, List[float]]], strategy: Strategy, workload: str) -> float:
    present = [
        candidate
        for candidate in WORKLOAD_ORDER
        if values_by_workload.get(candidate, {}).get(strategy)
    ]
    if len(present) <= 1:
        return 0.0
    return WORKLOAD_BOX_OFFSETS[workload]


def compact_accuracy_layout(
    strategies: Sequence[Strategy],
    labels: Sequence[str],
) -> Tuple[Dict[Strategy, float], List[float], List[str], List[float]]:
    positions: Dict[Strategy, float] = {}
    xticks: List[float] = []
    compact_labels: List[str] = []
    separators: List[float] = []

    current_x = 1.0
    previous_group: Optional[str] = None
    previous_x: Optional[float] = None

    for strategy, label in zip(strategies, labels):
        group_name = strategy[0]
        if previous_group is not None and group_name != previous_group:
            group_gap = ACCURACY_GROUP_GAPS.get((previous_group, group_name), ACCURACY_DEFAULT_GROUP_GAP)
            if previous_x is not None:
                separators.append((previous_x + current_x + group_gap) / 2.0)
            current_x += group_gap
        positions[strategy] = current_x
        xticks.append(current_x)
        compact_labels.append(label)
        previous_group = group_name
        previous_x = current_x
        current_x += 1.0

    return positions, xticks, compact_labels, separators


def draw_section_headers(ax: plt.Axes, strategies: Sequence[Strategy], positions: Dict[Strategy, float]) -> None:
    grouped_positions: Dict[str, List[float]] = defaultdict(list)
    for strategy in strategies:
        grouped_positions[strategy[0]].append(positions[strategy])

    y_label = 1.012
    for method, xs in grouped_positions.items():
        if not xs:
            continue
        center = (min(xs) + max(xs)) / 2.0
        ax.text(
            center,
            y_label,
            method,
            transform=ax.get_xaxis_transform(),
            ha="center",
            va="bottom",
            fontsize=7.8,
            fontweight="semibold",
            color="#000000",
            clip_on=False,
        )


def draw_lift_ms_labels(ax: plt.Axes, strategies: Sequence[Strategy], positions: Dict[Strategy, float]) -> None:
    lift_positions: List[float] = []
    for strategy in strategies:
        if strategy[0] != "LiFT":
            continue
        streams = strategy[2]
        if streams is None:
            continue
        ax.text(
            positions[strategy],
            0.025,
            f"{streams} streams" if sum(s[0] == "LiFT" for s in strategies) == 1 else f"{streams}",
            transform=ax.get_xaxis_transform(),
            ha="center",
            va="bottom",
            fontsize=7.2,
            color="#000000",
            clip_on=False,
        )
        lift_positions.append(positions[strategy])
    if len(lift_positions) > 1:
        ax.text(
            min(lift_positions) - 0.70,
            0.135,
            "Open Streams:",
            transform=ax.get_xaxis_transform(),
            ha="left",
            va="bottom",
            fontsize=7.2,
            color="#000000",
            clip_on=False,
        )


def boxplot_node_values(values: Sequence[float]) -> List[Tuple[int, float]]:
    ordered = sorted(finite_values(values))
    if not ordered:
        return []
    if len(ordered) == 1:
        return [(2, ordered[0])]
    q1 = percentile(ordered, 0.25)
    median = percentile(ordered, 0.50)
    q3 = percentile(ordered, 0.75)
    iqr = q3 - q1
    lower_bound = q1 - 1.5 * iqr
    upper_bound = q3 + 1.5 * iqr
    lower_whisker = min((value for value in ordered if value >= lower_bound), default=ordered[0])
    upper_whisker = max((value for value in ordered if value <= upper_bound), default=ordered[-1])
    return [
        (0, lower_whisker),
        (1, q1),
        (2, median),
        (3, q3),
        (4, upper_whisker),
    ]


def marker_collision_y_tolerance(axis: plt.Axes, marker_size: float = BOX_NODE_MARKER_SIZE) -> float:
    y_min, y_max = axis.get_ylim()
    axis_height = axis.bbox.height
    if axis_height <= 0 or not math.isfinite(y_min) or not math.isfinite(y_max):
        return 0.0
    marker_diameter_pixels = math.sqrt(marker_size) * axis.figure.dpi / 72.0
    return abs(y_max - y_min) * marker_diameter_pixels * BOX_NODE_COLLISION_SCALE / axis_height


def boxplot_node_offsets(nodes: Sequence[Tuple[int, float]], collision_y: float) -> List[float]:
    offsets = [0.0 for _ in nodes]
    if collision_y <= 0:
        return offsets

    indexed = [
        (index, node_order, value)
        for index, (node_order, value) in enumerate(nodes)
        if math.isfinite(value)
    ]
    indexed.sort(key=lambda item: (item[2], item[1]))

    cluster: List[Tuple[int, int, float]] = []

    def flush_cluster() -> None:
        if not cluster:
            return
        ordered = sorted(cluster, key=lambda item: item[1])
        count = len(ordered)
        for local_index, (original_index, _node_order, _value) in enumerate(ordered):
            offsets[original_index] = (local_index - (count - 1) / 2.0) * BOX_NODE_X_SPACING

    for item in indexed:
        if not cluster or item[2] - cluster[-1][2] <= collision_y:
            cluster.append(item)
            continue
        flush_cluster()
        cluster = [item]
    flush_cluster()
    return offsets


def draw_boxplot_node_markers(
    axis: plt.Axes,
    center: float,
    values: Sequence[float],
    color: str,
) -> None:
    nodes = boxplot_node_values(values)
    offsets = boxplot_node_offsets(nodes, marker_collision_y_tolerance(axis))
    points = [
        (center + offset, value)
        for offset, (_node_order, value) in zip(offsets, nodes)
        if math.isfinite(center + offset) and math.isfinite(value)
    ]
    if not points:
        return
    xs, ys = zip(*points)
    axis.scatter(
        xs,
        ys,
        marker="o",
        s=BOX_NODE_MARKER_SIZE,
        facecolors="white",
        edgecolors=color,
        linewidths=0.65,
        alpha=0.96,
        zorder=MEDIAN_ZORDER + 0.5,
        clip_on=False,
    )


def draw_boxplot_series(
    axis: plt.Axes,
    strategies: Sequence[Strategy],
    values_by_workload: Dict[str, Dict[Strategy, List[float]]],
    positions: Dict[Strategy, float],
    medianprops: Dict[str, object],
    whiskerprops: Dict[str, object],
    capprops: Dict[str, object],
    box_width: float = BOX_WIDTH,
) -> None:
    for workload in WORKLOAD_ORDER:
        workload_values = values_by_workload[workload]
        scheme_names = [scheme for scheme in strategies if workload_values[scheme]]
        if not scheme_names:
            continue
        box_data = [workload_values[scheme] for scheme in scheme_names]
        box_positions = [
            positions[scheme] + workload_offset(values_by_workload, scheme, workload)
            for scheme in scheme_names
        ]
        bplot = axis.boxplot(
            box_data,
            positions=box_positions,
            widths=box_width,
            patch_artist=True,
            showfliers=True,
            showmeans=False,
            medianprops=medianprops,
            whiskerprops=whiskerprops,
            capprops=capprops,
            flierprops={
                "marker": "x",
                "markersize": 3.1,
                "markeredgewidth": 0.75,
                "markeredgecolor": WORKLOAD_COLORS[workload],
                "alpha": 0.64,
                "linestyle": "none",
                "zorder": MEDIAN_ZORDER,
            },
            zorder=BOX_ZORDER,
        )
        for patch, scheme in zip(bplot["boxes"], scheme_names):
            patch.set_facecolor(WORKLOAD_COLORS[workload])
            patch.set_alpha(BOX_ALPHA)
            patch.set_edgecolor(BOX_EDGE)
            patch.set_linewidth(0.85)
            patch.set_zorder(BOX_ZORDER)
        for artist in bplot["whiskers"] + bplot["caps"]:
            artist.set_color(WORKLOAD_COLORS[workload])
            artist.set_linewidth(0.95)
            artist.set_zorder(BOX_ZORDER + 0.1)
        for median, scheme in zip(bplot["medians"], scheme_names):
            median.set_color(str(medianprops["color"]))
            median.set_linewidth(
                1.35 if scheme[0] == "LiFT" else float(medianprops["linewidth"])
            )
            median.set_zorder(MEDIAN_ZORDER)
        for flier in bplot["fliers"]:
            flier.set_zorder(MEDIAN_ZORDER)
        for center, values in zip(box_positions, box_data):
            draw_boxplot_node_markers(axis, center, values, WORKLOAD_COLORS[workload])


def configure_y_axis(axis: plt.Axes) -> None:
    axis.set_ylim(0.0, 1.0)
    axis.set_yticks([0.0, 0.25, 0.50, 0.75, 1.00])
    axis.yaxis.set_major_formatter(FormatStrFormatter("%.2f"))
    axis.yaxis.set_minor_locator(AutoMinorLocator(2))
    axis.set_ylabel(r"Normalized $W_1$ Distance")


def normalize_hidden_gridline_widths(axis: plt.Axes) -> None:
    for gridline in axis.get_xgridlines():
        gridline.set_linewidth(0.70)


def adjusted_separator_positions(
    separators: Sequence[float],
    strategies: Sequence[Strategy],
    positions: Dict[Strategy, float],
) -> List[float]:
    lift_positions = [
        positions[strategy]
        for strategy in strategies
        if strategy[0] == "LiFT"
    ]
    if not lift_positions:
        return list(separators)

    first_lift_x = min(lift_positions)
    lift_separator = max((separator for separator in separators if separator < first_lift_x), default=None)
    return [
        separator - LIFT_SEPARATOR_LEFT_SHIFT
        if lift_separator is not None and math.isclose(separator, lift_separator)
        else separator
        for separator in separators
    ]


def plot_x_limits(
    xticks: Sequence[float],
    strategies: Sequence[Strategy],
    positions: Dict[Strategy, float],
) -> Tuple[float, float]:
    return min(xticks) - 0.52, max(xticks) + 0.54


def lift_strategies_with_data(
    strategies: Sequence[Strategy],
    values_by_workload: Dict[str, Dict[Strategy, List[float]]],
) -> List[Strategy]:
    return [
        strategy
        for strategy in strategies
        if strategy[0] == "LiFT"
        and any(values_by_workload[workload][strategy] for workload in WORKLOAD_ORDER)
    ]


def strategy_values(
    strategies: Sequence[Strategy],
    values_by_workload: Dict[str, Dict[Strategy, List[float]]],
) -> List[float]:
    values: List[float] = []
    for workload in WORKLOAD_ORDER:
        for strategy in strategies:
            values.extend(finite_values(values_by_workload[workload][strategy]))
    return values


def lift_zoom_y_upper(values: Sequence[float]) -> float:
    max_value = max(finite_values(values), default=0.0)
    padded_upper = max(max_value * 1.10, LIFT_ZOOM_Y_STEP)
    initial_upper = math.ceil(padded_upper / LIFT_ZOOM_Y_STEP) * LIFT_ZOOM_Y_STEP
    major_step = max(
        LIFT_ZOOM_Y_STEP,
        math.ceil((initial_upper / 4.0) / LIFT_ZOOM_Y_STEP) * LIFT_ZOOM_Y_STEP,
    )
    return math.ceil(initial_upper / major_step) * major_step


def lift_zoom_yticks(y_upper: float) -> List[float]:
    major_step = max(
        LIFT_ZOOM_Y_STEP,
        math.ceil((y_upper / 4.0) / LIFT_ZOOM_Y_STEP) * LIFT_ZOOM_Y_STEP,
    )
    tick_count = int(round(y_upper / major_step))
    return [index * major_step for index in range(tick_count + 1)]


def draw_lift_zoom_callout(
    axis: plt.Axes,
    inset: plt.Axes,
    selection_x_left: float,
    selection_x_right: float,
    lift_strategies: Sequence[Strategy],
    positions: Dict[Strategy, float],
) -> None:
    label = inset.text(
        0.5,
        LIFT_ZOOM_LABEL_Y,
        "Zoomed View",
        transform=inset.transAxes,
        ha="center",
        va="bottom",
        fontsize=7.0,
        color="#000000",
        zorder=MEDIAN_ZORDER + 1.2,
        clip_on=False,
    )
    label.set_in_layout(False)

    selection_transform = transforms.blended_transform_factory(axis.transData, axis.transAxes)
    selection = Rectangle(
        (selection_x_left, LIFT_ZOOM_SELECTION_Y_MIN),
        selection_x_right - selection_x_left,
        LIFT_ZOOM_SELECTION_Y_MAX - LIFT_ZOOM_SELECTION_Y_MIN,
        transform=selection_transform,
        facecolor="#E5E7EB",
        edgecolor="none",
        linewidth=0.0,
        alpha=0.34,
        zorder=1.25,
        clip_on=False,
    )
    axis.add_patch(selection)

    ms8_strategy = next(
        (
            strategy
            for strategy in lift_strategies
            if strategy[2] == 8
        ),
        None,
    )
    arrow_x = (
        positions[ms8_strategy]
        if ms8_strategy is not None
        else (selection_x_left + selection_x_right) / 2.0
    )

    arrow_base_y = LIFT_ZOOM_SELECTION_Y_MAX + LIFT_ZOOM_ARROW_EDGE_GAP
    arrow_tip_y = LIFT_ZOOM_INSET_Y - LIFT_ZOOM_ARROW_EDGE_GAP
    arrow_coords = axis.get_xaxis_transform()
    arrow = axis.annotate(
        "",
        xy=(arrow_x, arrow_tip_y),
        xycoords=arrow_coords,
        xytext=(arrow_x, arrow_base_y),
        textcoords=arrow_coords,
        arrowprops={
            "arrowstyle": "->",
            "color": LIFT_ZOOM_ARROW_COLOR,
            "linewidth": 0.85,
            "alpha": LIFT_ZOOM_ARROW_ALPHA,
            "mutation_scale": LIFT_ZOOM_ARROW_MUTATION_SCALE,
            "shrinkA": 0.0,
            "shrinkB": 0.0,
        },
        annotation_clip=False,
    )
    arrow.set_in_layout(False)
    if arrow.arrow_patch is not None:
        arrow.arrow_patch.set_zorder(MEDIAN_ZORDER + 1.1)


def add_lift_zoom_inset(
    axis: plt.Axes,
    strategies: Sequence[Strategy],
    values_by_workload: Dict[str, Dict[Strategy, List[float]]],
    positions: Dict[Strategy, float],
    medianprops: Dict[str, object],
    whiskerprops: Dict[str, object],
    capprops: Dict[str, object],
) -> Optional[plt.Axes]:
    lift_strategies = lift_strategies_with_data(strategies, values_by_workload)
    lift_values = strategy_values(lift_strategies, values_by_workload)
    if len(lift_strategies) < 2 or not lift_values:
        return None

    first_lift_x = min(positions[strategy] for strategy in lift_strategies)
    last_lift_x = max(positions[strategy] for strategy in lift_strategies)
    inset_x_left_data = first_lift_x - LIFT_ZOOM_INSET_X_PAD_LEFT
    inset_x_right_data = last_lift_x + LIFT_ZOOM_INSET_X_PAD_RIGHT
    selection_x_left = first_lift_x - LIFT_ZOOM_SELECTION_X_PAD
    selection_x_right = last_lift_x + LIFT_ZOOM_SELECTION_X_PAD
    axis_x_left, axis_x_right = axis.get_xlim()
    axis_width = axis_x_right - axis_x_left
    if axis_width <= 0:
        return None

    inset_x = (inset_x_left_data - axis_x_left) / axis_width
    inset_width = (inset_x_right_data - inset_x_left_data) / axis_width
    inset = axis.inset_axes(
        [inset_x, LIFT_ZOOM_INSET_Y, inset_width, LIFT_ZOOM_INSET_HEIGHT],
        zorder=8,
    )
    inset.set_facecolor("white")
    inset.patch.set_alpha(0.97)
    y_upper = lift_zoom_y_upper(lift_values)
    inset.set_xlim(inset_x_left_data, inset_x_right_data)
    inset.set_ylim(0.0, y_upper)

    draw_boxplot_series(
        inset,
        lift_strategies,
        values_by_workload,
        positions,
        medianprops,
        whiskerprops,
        capprops,
        box_width=BOX_WIDTH * 0.92,
    )
    inset.set_xlim(inset_x_left_data, inset_x_right_data)
    inset.set_ylim(0.0, y_upper)
    inset.set_xticks([positions[strategy] for strategy in lift_strategies])
    inset.tick_params(axis="x", labelbottom=False, length=2.2, pad=1.0)
    inset.set_yticks(lift_zoom_yticks(y_upper))
    inset.yaxis.set_major_formatter(FormatStrFormatter("%.3f"))
    inset.yaxis.set_minor_locator(AutoMinorLocator(2))
    style_axes(inset, boxed=True, minor_ticks=False)
    inset.grid(True, axis="y", which="major", color="#D8DDE5", linewidth=0.70, alpha=0.64)
    normalize_hidden_gridline_widths(inset)
    inset.set_axisbelow(True)
    inset.tick_params(axis="both", which="both", top=False, right=False, direction="in", labelsize=6.6)
    inset.tick_params(axis="y", pad=1.2)
    for spine in inset.spines.values():
        spine.set_linewidth(0.72)
        spine.set_zorder(1.6)
    draw_lift_zoom_callout(
        axis,
        inset,
        selection_x_left,
        selection_x_right,
        lift_strategies,
        positions,
    )
    return inset



@mpl.rc_context()
def plot(columns, output):
    strategies = [(c["method"], i, c.get("streams")) for i, c in enumerate(columns)]
    if not strategies:
        raise ValueError("Expected at least one column")
    values_by_workload = {key: {} for key in WORKLOAD_ORDER}
    workload_case_counts = {}
    for key in WORKLOAD_ORDER:
        for i, column in enumerate(columns):
            values = [float(v) for v in column[key]]
            if not all(math.isfinite(v) for v in values):
                raise ValueError(f"Invalid values in {key}, column {i}")
            if len(values) != workload_case_counts.setdefault(key, len(values)):
                raise ValueError(f"Inconsistent workload counts for {key}")
            values_by_workload[key][strategies[i]] = values
    labels = [str(c["memory"]) for c in columns]
    if any(method == "LiFT" and streams is None for method, _, streams in strategies):
        raise ValueError("LiFT columns require a stream count")
    positions, xticks, labels, separators = compact_accuracy_layout(strategies, labels)
    mpl.rcdefaults()
    apply_style()
    fig, ax = plt.subplots(figsize=(183 / 25.4, 183 / 25.4 * 0.28), constrained_layout=False)
    fig.patch.set_facecolor("white")

    medianprops = {"color": "#000000", "linewidth": 1.15}
    whiskerprops = {"linewidth": 0.85, "color": "#5B6573"}
    capprops = {"linewidth": 0.85, "color": "#5B6573"}
    configure_y_axis(ax)

    draw_boxplot_series(
        ax,
        strategies,
        values_by_workload,
        positions,
        medianprops,
        whiskerprops,
        capprops,
    )

    for separator in adjusted_separator_positions(separators, strategies, positions):
        ax.axvline(separator, color="#C9CED6", linewidth=1.0, linestyle="--", zorder=0)

    ax.set_xticks(xticks)
    ax.set_xticklabels(labels)
    for label in ax.get_xticklabels():
        label.set_color("#000000")
    ax.set_xlim(*plot_x_limits(xticks, strategies, positions))
    configure_y_axis(ax)
    ax.set_xlabel("Memory Cost (MiB/TiB of Storage)")
    style_axes(ax, boxed=True, minor_ticks=False)
    ax.grid(True, axis="y", which="major", color="#D8DDE5", linewidth=0.70, alpha=0.68)
    normalize_hidden_gridline_widths(ax)
    ax.set_axisbelow(True)
    ax.tick_params(axis="both", which="both", top=False, right=False, direction="in")
    ax.tick_params(axis="x", pad=2.0, color="#000000", labelcolor="#000000")
    ax.tick_params(axis="y", pad=2.0)
    for label in ax.get_xticklabels():
        label.set_color("#000000")
        label.set_alpha(1.0)
    for spine in ax.spines.values():
        spine.set_zorder(1.6)
    for tick in list(ax.xaxis.get_major_ticks()) + list(ax.yaxis.get_major_ticks()):
        tick.tick1line.set_zorder(1.7)
        tick.tick2line.set_zorder(1.7)
    draw_lift_ms_labels(ax, strategies, positions)
    draw_section_headers(ax, strategies, positions)
    add_lift_zoom_inset(
        ax,
        strategies,
        values_by_workload,
        positions,
        medianprops,
        whiskerprops,
        capprops,
    )
    ax.set_xticklabels(labels, color="#000000")
    tick_labels = ax.get_xticklabels()
    for label in tick_labels:
        label.set_color("#000000")
        label.set_alpha(1.0)
        label.set_zorder(MEDIAN_ZORDER + 2.0)
    for index, (strategy, label) in enumerate(zip(strategies, labels)):
        if strategy[0] != "LiFT":
            continue
        tick_labels[index].set_visible(False)
        ax.text(
            positions[strategy],
            -0.030,
            label,
            transform=ax.get_xaxis_transform(),
            ha="center",
            va="top",
            fontsize=7.2,
            color="#000000",
            zorder=MEDIAN_ZORDER + 3.0,
            clip_on=False,
        )

    legend_handles: List[object] = [
        Patch(
            facecolor=WORKLOAD_COLORS[workload],
            edgecolor=BOX_EDGE,
            linewidth=0.9,
            alpha=BOX_ALPHA,
            label=f"{WORKLOAD_LABELS[workload]} ({workload_case_counts[workload]} workload{'s' if workload_case_counts[workload] != 1 else ''})",
        )
        for workload in WORKLOAD_ORDER
        if any(values_by_workload[workload][strategy] for strategy in strategies)
    ]
    fig.legend(
        handles=legend_handles,
        loc="upper center",
        bbox_to_anchor=(0.5, 0.985),
        ncol=len(legend_handles),
        frameon=False,
        handlelength=2.25,
        handleheight=1.15,
        handletextpad=0.60,
        columnspacing=1.12,
    )
    fig.subplots_adjust(left=0.072, right=0.996, top=0.80, bottom=0.22)

    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output, format="pdf", dpi=600, bbox_inches="tight", pad_inches=0.02)
    plt.close(fig)

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description='Figure 9 · Normalized W1 distance.')
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    plot(accuracy(args.input), args.output)
    print(args.output)
