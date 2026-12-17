import argparse
import csv
import math
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import Patch
from matplotlib.ticker import FuncFormatter, MaxNLocator


LEFT_LABELS = ("sLTA", "+ eLTA", "+ Subseg.")
RIGHT_LABELS = ("None", "1", "2", "3", "4", "5")
INK = "#111111"
GRID = "#D9DEE5"
ACCURACY_COLOR = "#ADC9E6"
MEMORY_COLOR = "#E65100"
SINGLE_COLUMN_IN = 89.0 / 25.4
ABSOLUTE_FIGURE_HEIGHT_IN = 1.55


def use_paper_style(base_font_size=8.0):
    matplotlib.rcParams.update({
        "font.family": "sans-serif",
        "font.sans-serif": ["Arial"],
        "font.size": base_font_size,
        "text.color": "black",
        "axes.labelcolor": "black",
        "axes.titlecolor": "black",
        "axes.edgecolor": INK,
        "axes.linewidth": 0.8,
        "axes.labelsize": base_font_size,
        "axes.titlesize": base_font_size,
        "xtick.color": "black",
        "ytick.color": "black",
        "xtick.labelsize": base_font_size - 0.6,
        "ytick.labelsize": base_font_size - 0.6,
        "legend.fontsize": base_font_size - 0.8,
        "legend.frameon": False,
        "mathtext.fontset": "custom",
        "mathtext.rm": "Arial",
        "mathtext.it": "Arial:italic",
        "mathtext.bf": "Arial:bold",
        "pdf.fonttype": 42,
        "ps.fonttype": 42,
        "savefig.dpi": 600,
        "savefig.facecolor": "white",
    })


def clean_axis(axis):
    axis.minorticks_off()
    axis.tick_params(axis="both", which="major", direction="in", length=3.0,
                     width=0.8, pad=2.0, top=False, right=False,
                     color="black", labelcolor="black")
    axis.tick_params(axis="both", which="minor", bottom=False, left=False,
                     top=False, right=False)
    for spine in axis.spines.values():
        spine.set_visible(True)
        spine.set_color(INK)
        spine.set_linewidth(0.8)


def save_outputs(fig, output, formats, dpi):
    paths = []
    for fmt in formats:
        path = output.with_suffix(f".{fmt}")
        fig.savefig(path, format=fmt, dpi=dpi, bbox_inches="tight", pad_inches=0.01)
        paths.append(path)
    return paths


def readability_warnings(fig):
    return sorted({
        f"Text below 7 pt: {text.get_text()!r} is {text.get_fontsize():g} pt"
        for text in fig.findobj(matplotlib.text.Text)
        if text.get_text() and text.get_fontsize() < 7.0
    })


def linear_axis(axis, values, *, nbins=4):
    maximum = max(values)
    if maximum <= 0:
        raise RuntimeError("cannot construct a linear W1 axis without positive values")
    locator = MaxNLocator(nbins=nbins, steps=[1, 2, 2.5, 5, 10])
    candidates = locator.tick_values(0, maximum * 1.08)
    upper = min(value for value in candidates if value >= maximum * 1.08)
    ticks = [value for value in candidates if 0 <= value <= upper]
    axis.set_ylim(0, upper)
    axis.set_yticks(ticks)
    axis.yaxis.set_major_formatter(FuncFormatter(lambda value, _position: f"{value:g}"))


def absolute_label(value_mib):
    if value_mib >= 1024:
        return f"{value_mib / 1024:.2f} GB"
    if value_mib >= 1:
        return f"{value_mib:.1f} MB"
    return f"{value_mib * 1024:.2f} KB"


def plot_components_absolute_223(data, output, formats, dpi):
    use_paper_style(base_font_size=7.8)
    fig, axes = plt.subplots(
        1, 2, figsize=(SINGLE_COLUMN_IN, ABSOLUTE_FIGURE_HEIGHT_IN),
        gridspec_kw={"width_ratios": [0.84, 1.16]}, constrained_layout=False,
    )
    left, right = axes
    x_left = [0.0, 1.15, 2.30]
    left_values = [value / 1024 for value in data["user"]]
    left.bar(x_left, left_values, width=0.48, color=ACCURACY_COLOR,
             edgecolor=INK, linewidth=0.65, zorder=2)
    left.set_xlim(-0.58, 2.88)
    left.set_xticks([x_left[0], x_left[1] - 0.10, x_left[2]])
    left.set_xticklabels(LEFT_LABELS, fontsize=5.8)
    left.set_xlabel("(a) User-segment Recon.", labelpad=3.0,
                     fontsize=7.2, fontweight="semibold")
    left.xaxis.set_label_coords(-0.08, -0.18)
    left.xaxis.label.set_horizontalalignment("left")
    left.set_ylabel("Avg. W1 (GB)", labelpad=1.0)
    left.yaxis.set_label_coords(-0.18, 0.50)
    linear_axis(left, left_values)
    left.annotate(absolute_label(data["user"][2]), xy=(x_left[2], left_values[2]),
                  xytext=(x_left[2], 0.12), textcoords="data", ha="center", va="center",
                  fontsize=6.4, color=INK,
                  arrowprops={"arrowstyle": "-", "color": INK, "lw": 0.55,
                              "shrinkA": 1.0, "shrinkB": 0.0}, zorder=4)
    clean_axis(left)
    left.grid(True, axis="y", which="major", color=GRID, linewidth=0.55, alpha=0.75)
    left.set_axisbelow(True)

    x_right = list(range(6))
    right_values = [value / 1024 for value in data["global"]]
    right.bar(x_right, right_values, width=0.56, color=ACCURACY_COLOR,
              edgecolor=INK, linewidth=0.65, zorder=2)
    right.set_xlim(-0.65, x_right[-1] + 0.28)
    right.set_xticks(x_right)
    right.set_xticklabels(RIGHT_LABELS, fontsize=7.0)
    right.set_xlabel("(b) GC Inheritance Generation", labelpad=3.0,
                      fontsize=7.2, fontweight="semibold")
    right.xaxis.set_label_coords(0.0, -0.18)
    right.xaxis.label.set_horizontalalignment("left")
    linear_axis(right, right_values)
    memory_upper = math.ceil(max(data["memory"]) * 1.14 / 0.2) * 0.2
    shade_top = max(4.5, right.get_ylim()[1] * 0.28)
    right.axvspan(0.5, right.get_xlim()[1], ymin=0,
                  ymax=shade_top / right.get_ylim()[1],
                  color="#DDEFE4", alpha=0.72, linewidth=0, zorder=0)
    right.text((0.5 + right.get_xlim()[1]) / 2, shade_top * 0.91, "W1 (MB)",
               ha="center", va="top", fontsize=6.4, color="#29663E",
               fontweight="semibold", zorder=4)
    label_y = (shade_top * 0.61, shade_top * 0.40,
               shade_top * 0.23, shade_top * 0.23, shade_top * 0.23)
    for index, (value, y) in enumerate(zip(data["global"][1:], label_y), start=1):
        label = f"{value / 1024:.2f} GB" if value >= 1024 else f"{value:.1f}"
        right.text(index, y, label,
                   ha="center", va="center",
                   fontsize=5.2, color="#29663E", zorder=4)
    clean_axis(right)
    right.grid(True, axis="y", which="major", color=GRID, linewidth=0.55, alpha=0.75)
    right.set_axisbelow(True)

    memory_axis = right.twinx()
    memory_axis.plot(x_right, data["memory"], color=MEMORY_COLOR, linewidth=0.85,
                     linestyle=(0, (4.5, 3.0)), marker="o", markersize=3.0,
                     markerfacecolor=MEMORY_COLOR, markeredgecolor="white",
                     markeredgewidth=0.45, alpha=0.92, zorder=3)
    memory_axis.set_ylim(0, memory_upper)
    memory_axis.set_yticks([
        round(index * 0.2, 1)
        for index in range(int(round(memory_upper / 0.2)) + 1)
    ])
    memory_axis.yaxis.set_major_formatter(FuncFormatter(lambda value, _position: f"{value:.1f}"))
    memory_axis.set_ylabel("Avg. Memory (MB/TB)", labelpad=3.0, fontsize=7.0)
    memory_axis.minorticks_off()
    memory_axis.tick_params(axis="y", which="major", direction="in", length=3.0,
                            width=0.8, pad=2.0, left=False, right=True,
                            color="black", labelcolor="black")
    for side in ("left", "top", "bottom"):
        memory_axis.spines[side].set_visible(False)
    memory_axis.spines["right"].set_color(INK)
    memory_axis.spines["right"].set_linewidth(0.8)

    handles = [
        Patch(facecolor=ACCURACY_COLOR, edgecolor=INK, linewidth=0.65, label="Accuracy"),
        Line2D([0], [0], color=MEMORY_COLOR, linewidth=0.85,
               linestyle=(0, (4.5, 3.0)), marker="o", markersize=3.0,
               markerfacecolor=MEMORY_COLOR, markeredgecolor="white",
               markeredgewidth=0.45, label="Memory"),
    ]
    fig.legend(handles=handles, loc="upper center", bbox_to_anchor=(0.5, 0.975),
               ncol=2, handlelength=1.45, columnspacing=1.2,
               handletextpad=0.4, fontsize=7.2)
    fig.subplots_adjust(left=0.14, right=0.85, top=0.82, bottom=0.30, wspace=0.15)
    saved = save_outputs(fig, output, formats, dpi)
    warnings = readability_warnings(fig)
    plt.close(fig)
    return saved, warnings


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("results", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with (args.results / "summary.csv").open(newline="") as source:
        rows = {row["stage"]: row for row in csv.DictReader(source)}
    data = {
        "user": [float(rows[k]["w1_mib"]) for k in ("start", "offset", "subsegment")],
        "global": [float(rows[f"gc{i}"]["w1_mib"]) for i in range(6)],
        "memory": [float(rows[f"gc{i}"]["mib_per_tib"]) for i in range(6)],
    }
    plot_components_absolute_223(data, args.output, ("pdf",), 600)
    print(args.output)


if __name__ == "__main__":
    main()
