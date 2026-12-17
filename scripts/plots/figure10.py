import argparse
import csv
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import Patch
from matplotlib.ticker import FuncFormatter, MaxNLocator


SINGLE_COLUMN_IN = 89.0 / 25.4
ABSOLUTE_FIGURE_HEIGHT_IN = 1.50
INK = "#111111"
GRID = "#D9DEE5"
SIZE_COLORS = {
    8: "#E6F0FA",
    32: "#ADC9E6",
    128: "#4A86C4",
    512: "#1D3E6F",
}
MEMORY_COLOR = "#E65100"


def use_paper_style():
    matplotlib.rcParams.update({
        "font.family": "sans-serif",
        "font.sans-serif": ["Arial"],
        "font.size": 7.8,
        "text.color": "black",
        "axes.labelcolor": "black",
        "axes.titlecolor": "black",
        "axes.edgecolor": INK,
        "axes.linewidth": 0.8,
        "axes.labelsize": 7.8,
        "xtick.color": "black",
        "ytick.color": "black",
        "xtick.labelsize": 7.2,
        "ytick.labelsize": 7.2,
        "legend.fontsize": 7.4,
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
    axis.tick_params(
        axis="both", which="major", direction="in", length=3.0,
        width=0.8, pad=2.0, top=False, right=False,
        color="black", labelcolor="black",
    )
    axis.tick_params(axis="both", which="minor", bottom=False, left=False,
                     top=False, right=False)
    for spine in axis.spines.values():
        spine.set_visible(True)
        spine.set_color(INK)
        spine.set_linewidth(0.8)
    axis.grid(True, axis="y", which="major", color=GRID, linewidth=0.55, alpha=0.75)
    axis.set_axisbelow(True)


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


def plot_absolute(summary, streams, sizes, output, formats, dpi,
                  completed_cells, expected_cells):
    use_paper_style()
    fig, axis = plt.subplots(figsize=(SINGLE_COLUMN_IN, ABSOLUTE_FIGURE_HEIGHT_IN),
                             constrained_layout=False)
    centers = list(range(len(streams)))
    width = 0.205
    offsets = {size: (index - (len(sizes) - 1) / 2) * width
               for index, size in enumerate(sizes)}
    max_w1 = max(row["absolute_w1_gb_mean"] * 1024 for row in summary)
    for size_index, size in enumerate(sizes):
        heights = []
        for stream in streams:
            row = next(item for item in summary
                       if item["streams"] == stream and item["subsegment_mib"] == size)
            heights.append(row["absolute_w1_gb_mean"] * 1024)
        bars = axis.bar([center + offsets[size] for center in centers], heights,
                        width=width, color=SIZE_COLORS[size], edgecolor=INK,
                        linewidth=0.65, zorder=2)
        for stream, bar, value in zip(streams, bars, heights):
            label = f"{value:.2g}"
            arrow_label = stream in (2, 4) and size == 8
            axis.annotate(label, (bar.get_x() + bar.get_width() / 2, value),
                          xytext=(-3.0, 7.0) if arrow_label else (0, 1.5),
                          textcoords="offset points",
                          ha="center", va="bottom", fontsize=5.5, rotation=0,
                          color="black", zorder=5,
                          arrowprops={"arrowstyle": "->", "color": INK, "lw": 0.55,
                                      "shrinkA": 0, "shrinkB": 0} if arrow_label else None)

    locator = MaxNLocator(nbins=4, steps=[1, 2, 2.5, 5, 10])
    candidates = locator.tick_values(0, max_w1 * 1.10)
    upper = min(value for value in candidates if value >= max_w1 * 1.10)
    axis.set_ylim(0, upper)
    axis.set_yticks([value for value in candidates if 0 <= value <= upper])
    axis.yaxis.set_major_formatter(FuncFormatter(lambda value, _position: f"{value:g}"))
    axis.set_ylabel("Avg. W1 (MB)")
    axis.set_xlim(-0.52, len(streams) - 0.48)
    axis.set_xticks(centers)
    axis.set_xticklabels([f"{stream} streams" for stream in streams])
    axis.set_xlabel("Open Streams", labelpad=2.0)
    clean_axis(axis)

    memory_axis = axis.twinx()
    memory_by_stream = {}
    for center, stream in zip(centers, streams):
        values = [next(item for item in summary if item["streams"] == stream and
                       item["subsegment_mib"] == size)["memory_mean_mb_per_tb"]
                  for size in sizes]
        memory_by_stream[str(stream)] = {str(size): value for size, value in zip(sizes, values)}
        memory_axis.plot([center + offsets[size] for size in sizes], values,
                         color=MEMORY_COLOR, linewidth=0.75,
                         linestyle=(0, (4.5, 3.0)), marker="o", markersize=2.7,
                         markerfacecolor=MEMORY_COLOR, markeredgecolor="white",
                         markeredgewidth=0.45, alpha=0.92, zorder=3)
    memory_axis.set_ylim(0, 1.5)
    memory_axis.set_yticks([0.0, 0.5, 1.0, 1.5])
    memory_axis.yaxis.set_major_formatter(FuncFormatter(lambda value, _position: f"{value:.1f}"))
    memory_axis.set_ylabel("Avg. Memory (MB/TB)", labelpad=3.0)
    memory_axis.minorticks_off()
    memory_axis.tick_params(axis="y", which="major", direction="in", length=3.0,
                            width=0.8, pad=2.0, left=False, right=True,
                            color="black", labelcolor="black")
    for side in ("left", "top", "bottom"):
        memory_axis.spines[side].set_visible(False)
    memory_axis.spines["right"].set_color(INK)
    memory_axis.spines["right"].set_linewidth(0.8)

    handles = [Patch(facecolor=SIZE_COLORS[size], edgecolor=INK, linewidth=0.65,
                     label=f"{size} MB") for size in sizes]
    handles.append(Line2D([0], [0], color=MEMORY_COLOR, linewidth=0.75,
                          linestyle=(0, (4.5, 3.0)), marker="o", markersize=2.7,
                          markerfacecolor=MEMORY_COLOR, markeredgecolor="white",
                          markeredgewidth=0.45, label="Memory"))
    fig.legend(handles=handles, loc="upper center", bbox_to_anchor=(0.5, 0.965),
               ncol=len(handles), handlelength=1.15, columnspacing=0.55,
               handletextpad=0.32, fontsize=7.1)
    if completed_cells != expected_cells:
        fig.text(0.985, 0.875, f"Preview: {completed_cells}/{expected_cells} cells",
                 ha="right", va="bottom", fontsize=7.0, color="#555B61")
    fig.subplots_adjust(left=0.17, right=0.84, top=0.82, bottom=0.23)
    saved = save_outputs(fig, output, formats, dpi)
    warnings = readability_warnings(fig)
    plt.close(fig)
    return saved, warnings, memory_by_stream


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("results", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with (args.results / "summary.csv").open(newline="") as source:
        summary = [
            {"streams": int(row["streams"]),
             "subsegment_mib": int(row["subsegment_mib"]),
             "absolute_w1_gb_mean": float(row["w1_mib"]) / 1024,
             "memory_mean_mb_per_tb": float(row["mib_per_tib"])}
            for row in csv.DictReader(source)
        ]
    streams = (2, 4, 8)
    sizes = (8, 32, 128, 512)
    plot_absolute(summary, streams, sizes, args.output, ("pdf",), 600,
                  len(summary), len(streams) * len(sizes))
    print(args.output)


if __name__ == "__main__":
    main()
