#!/usr/bin/env python3
import numpy as np
import matplotlib.pyplot as plt

def parse_matrix(lines, start_idx):
    header = lines[start_idx].strip().split(',')
    cpus = [int(x) for x in header[1:]]
    n = len(cpus)
    matrix = np.zeros((n, n))
    for i in range(n):
        row = lines[start_idx + 1 + i].strip().split(',')
        for j in range(n):
            val = row[j + 1]
            matrix[i, j] = float(val) if val != '-' else np.nan
    return cpus, matrix

def find_matrix(lines, name):
    for i, line in enumerate(lines):
        if line.strip() == name:
            return parse_matrix(lines, i + 1)
    return None, None

def plot_heatmap(ax, cpus, matrix, title):
    mask = np.isnan(matrix)
    masked = np.ma.masked_where(mask, matrix)
    ax.imshow(masked, cmap='RdYlGn_r', aspect='equal')
    ax.set_xticks(range(len(cpus)))
    ax.set_yticks(range(len(cpus)))
    ax.set_xticklabels([f'cpu{c}' for c in cpus])
    ax.set_yticklabels([f'cpu{c}' for c in cpus])
    ax.set_xlabel('Receiver')
    ax.set_ylabel('Sender')
    ax.set_title(title)
    for i in range(len(cpus)):
        for j in range(len(cpus)):
            if not mask[i, j]:
                ax.text(j, i, f'{matrix[i,j]:.0f}', ha='center', va='center', fontsize=9)
            else:
                ax.text(j, i, '-', ha='center', va='center', fontsize=9, color='gray')

def main():
    with open('results.txt', 'r') as f:
        lines = f.readlines()
    matrices = {
        '1CL median ns': None,
        '1CL p90 ns': None,
        '1CL p95 ns': None,
        '2CL median ns': None,
        '2CL p90 ns': None,
        '2CL p95 ns': None,
    }
    for name in matrices:
        cpus, mat = find_matrix(lines, name)
        if mat is not None:
            matrices[name] = (cpus, mat)
    fig, axes = plt.subplots(2, 3, figsize=(14, 9))
    fig.suptitle('Core-to-Core Latency (ns)', fontsize=14, fontweight='bold')
    plot_order = [
        ('1CL median ns', 0, 0),
        ('1CL p90 ns', 0, 1),
        ('1CL p95 ns', 0, 2),
        ('2CL median ns', 1, 0),
        ('2CL p90 ns', 1, 1),
        ('2CL p95 ns', 1, 2),
    ]
    for name, row, col in plot_order:
        if matrices[name]:
            cpus, mat = matrices[name]
            plot_heatmap(axes[row, col], cpus, mat, name)
    plt.tight_layout()
    plt.savefig('c2c_heatmap.png', dpi=150, bbox_inches='tight')
    print('Saved: c2c_heatmap.png')

if __name__ == '__main__':
    main()
