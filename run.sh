#!/bin/bash
set -e

apt-get update -qq
apt-get install -y -qq g++ python3-numpy python3-matplotlib

g++ -std=c++20 -O2 -Wall -Wextra -o c2c_bench main.cpp -lpthread

sudo ./c2c_bench 2>&1 | tee results.txt

python3 plot_heatmap.py

echo "Done: results.txt, c2c_heatmap.png"
