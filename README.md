# Artifact for "LiFT: Explicit-Tracking-Free Data Lifetime Inference for Log-Structured Storage" (FAST '27)

This repository contains the artifact for our USENIX FAST '27 paper, *"LiFT: Explicit-Tracking-Free Data Lifetime Inference for Log-Structured Storage,"* including the source code, evaluation scripts, and instructions for building and running the experiments. For any questions during artifact evaluation, please contact us via HotCRP.

## 1. Overview

This artifact implements LiFT for both UI-tracking accuracy analysis and end-to-end SSD FTL evaluation:

- **Standalone UI-Tracking Simulator**: A trace-driven [log-structured storage (LSS) simulator](accuracy/lfs_simulator.cc) that evaluates the UI-distribution tracking accuracy (in Wasserstein-1 distance) and tracking-memory overhead of LiFT against Accurate, Chunk, and LRU baselines across memory budgets and open stream counts.
- **LiFT-Integrated SSD FTL (FEMU)**: An integration of [LiFT](FEMU/hw/femu/tracker/tracker.c) into an SSD [flash translation layer (FTL)](FEMU/hw/femu/bbssd/ftl.c) with a lightweight lifetime-aware placement policy ([K-means based hot/cold separation](FEMU/hw/femu/classifier/classifier.c)), implemented in the FEMU SSD emulator to evaluate GC-induced write amplification (WAF) and end-to-end I/O performance.

## 2. System Environment & Workloads

### System Requirements

- **OS**: x86-64 Linux, tested on Ubuntu 22.04 (Linux 6.8).
- **CPU**: 16 hardware threads with KVM support (`/dev/kvm` access).
- **Memory**: 64 GiB for VM evaluation (16 GiB for accuracy evaluation).
- **Disk**: Approximately 290 GiB in total (277 GiB for evaluation traces and 13 GiB for the writable guest `qcow2` image).

### Workloads for Evaluation

The original cloud traces are available from [Alibaba Traces](https://github.com/alibaba/block-traces) and [Tencent Traces](https://iotta.snia.org/traces/parallel/27917). After splitting the traces by volume, our dataset contains 1,000 Alibaba traces and 4,933 Tencent traces, about 841 GiB in total.

From these traces, we filter 231 workloads with sufficient write activity (149 Alibaba and 82 Tencent traces) for Figure 9. For convenience, we provide the 11 workloads used in Figure 12 on [Zenodo](https://zenodo.org/records/25276398). These include 4 Alibaba traces, 3 Tencent traces, and 4 database and file-system workloads.

## 3. For AE Reviewers

We provide reviewers with a preconfigured evaluation server containing all required traces, software dependencies, and the FEMU guest image. Please contact us via HotCRP for access. All commands below should be run from `/home/fast27ae/FAST27-LiFT-AE`.

### Main Claims

This artifact evaluates LiFT as a standalone UI-tracking component (§5, Figure 9) and integrated into an SSD flash translation layer (FTL) with lightweight lifetime-aware placement (§6.1, Figure 12):

1. **High tracking accuracy with sub-MiB/TiB memory (§5.2, Figure 9).** Across 2–32 open streams, LiFT closely approaches `Accurate` UI tracking (`W1` distance) with sub-MiB/TiB memory, outperforming `Chunk` and `LRU` even at 64 MiB/TiB.
2. **Improvements in GC efficiency and I/O performance (§6.1, Figure 12).** In FEMU's SSD FTL, LiFT closely matches `Accurate` in WAF and I/O performance with over three orders of magnitude less memory. It consistently outperforms `No Separation`, and on average surpasses `Chunk` and `LRU` even at 64 MiB/TiB.

### Evaluation Roadmap

- **Functional**: Build both components and verify basic functionality in [3.1.1](#311-quick-functionality-check-13-minutes) and [3.2.1](#321-quick-vm-check-2030-minutes).
- **Results Reproduced**: Run the full evaluations in [3.1.2](#312-evaluate-all-traces-68-hours), [3.1.3](#313-sensitivity-and-design-breakdown-study-34-hours), and [3.2.2](#322-evaluate-all-traces-23-days) to reproduce Figures 9–12.

### 3.1 Accuracy Evaluation

#### 3.1.1 Quick Functionality Check (1–3 minutes)

Build the simulator and compare UI distributions against Accurate on A470 with two open streams.

```bash
bash scripts/build_accuracy.sh
bash scripts/accuracy_evaluate.sh /mnt/data/alibaba/470.csv
```

The script reports the peak tracking memory and `W1` distance from `Accurate` for all 10 trackers, saving the results to `results/accuracy/A470/summary.csv`. `LiFT` achieves sub-MiB/TiB memory overhead with a significantly lower `W1` distance than `Chunk` and `LRU`.

#### 3.1.2 Evaluate All Traces (6–8 hours)

Reproduce Figure 9 across all 231 traces. This script compares all trackers and evaluates LiFT with 2, 4, 8, 16, and 32 open streams.

```bash
bash scripts/figure9.sh --trace-home /mnt/data
```

After the evaluation finishes, generate Figure 9:

```bash
bash scripts/plot9.sh
```

The plot is saved to `results/figure9/accuracy.pdf`.

#### 3.1.3 Sensitivity and Design Breakdown Study (3-4 hours)

**Anchoring Granularity**

Evaluate LiFT's sensitivity to subsegment sizes of 8, 32, 128, and 512 MiB across 2, 4, and 8 open streams using 12 traces.

```bash
bash scripts/figure10.sh --trace-home /mnt/data
bash scripts/plot10.sh
```

The plot is saved to `results/figure10/granularity.pdf`.

**Design Breakdown**

Evaluate LiFT across 223 traces to quantify the contributions of individual user-segment UI reconstruction mechanisms and the accuracy–memory trade-off across 0 to 5 generations of GC inheritance.

```bash
bash scripts/figure11.sh --trace-home /mnt/data
bash scripts/plot11.sh
```

The plot is saved to `results/figure11/breakdown.pdf`.

### 3.2 Improvements in GC Efficiency and I/O Performance

#### 3.2.1 Quick VM Check (20–30 minutes)

Build FEMU and compare Accurate with LiFT on A470. The script starts and stops a separate VM for each tracker.

The [patched fio 3.41](FEMU/benchmark/fio/replay.patch) must be installed in the VM guest (already pre-installed in the provided guest image).

```bash
bash scripts/build_vm.sh
bash scripts/vm_evaluate.sh /mnt/data/alibaba/470.csv
```

The script reports the WAF and I/O performance of the `Accurate` and `LiFT` trackers.

#### 3.2.2 Evaluate All Traces (2–3 days)

Run the Figure 12 evaluation in FEMU across all 11 workloads, testing `No Separation` and all eight trackers sequentially (one VM at a time).

```bash
bash scripts/figure12.sh --trace-home /mnt/data
```

Generate Figure 12 (`results/figure12/performance.pdf`):

```bash
bash scripts/plot12.sh
```
