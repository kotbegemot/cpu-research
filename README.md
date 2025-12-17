# Core-to-Core Latency Benchmark

Measuring data transfer latency between CPU cores via cache coherency protocol.

## What is measured

- **1CL** — single cache line transfer (64 bytes)
- **2CL** — two cache lines transfer (128 bytes), latency until both are visible

Hot cache scenario (data in sender's L1/L2).

## Metrics

- median (p50)
- p90
- p95

Unit: nanoseconds.

## Requirements

- Linux x86_64
- CPU with Invariant TSC
- Root privileges (for `mlockall` and `SCHED_FIFO`)
- CPU governor: `performance`

## Build

```bash
g++ -std=c++20 -O2 -Wall -Wextra -o c2c_bench main.cpp -lpthread
```

## Usage

```bash
# Set governor
sudo cpupower frequency-set -g performance

# Run with default parameters (500k iter, 100k warmup)
sudo ./c2c_bench

# Custom parameters
sudo ./c2c_bench --warmup 50000 --iters 100000
```

## Output

```
online=8 nosmt=4 tsc_ghz=3.6000 warmup=100000 iters=500000

1CL median ns
cpu,0,1,2,3
0,-,51.67,47.50,55.00
1,52.50,-,55.00,55.83
2,54.17,51.67,-,61.67
3,53.33,51.67,54.17,-
...
```

CSV matrices: row = sender, column = receiver.

## Visualization

```bash
python3 plot_heatmap.py
```

Requires: `numpy`, `matplotlib`

## Automated run

```bash
./run.sh
```

Installs dependencies, builds, runs benchmark and generates heatmap.

## Technical details

| Parameter | Value |
|-----------|-------|
| Language | C++20 |
| Dependencies | STL + POSIX only |
| SMT/HT | Automatically excluded |
| TSC calibration | Not required (single-socket) |
| Memory | mmap + mlockall |
| Priority | SCHED_FIFO (50) |

## Typical results

| CPU | 1CL median | 2CL median |
|-----|------------|------------|
| Xeon E3-1280v2 | 50-60 ns | 60-70 ns |

## Heatmap example

![Core-to-Core Latency Heatmap](c2c_heatmap.png)

## Benchmark runs example

| Pair | Run 1 | Run 2 | Run 3 | Run 4 | Run 5 | Avg  |
|------|-------|-------|-------|-------|-------|------|
| 0→1  | 51.67 | 53.33 | 56.67 | 55.00 | 52.50 | 53.8 |
| 0→2  | 53.33 | 55.83 | 59.17 | 52.50 | 50.00 | 54.2 |
| 1→0  | 55.83 | 57.50 | 55.83 | 57.50 | 52.50 | 55.8 |
| 2→1  | 50.83 | 58.33 | 58.33 | 49.17 | 54.17 | 54.2 |
| 3→2  | 51.67 | 60.83 | 55.00 | 53.33 | 54.17 | 55.0 |