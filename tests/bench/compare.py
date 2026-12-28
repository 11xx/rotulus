#!/usr/bin/env python3
"""Runs one or two builds of a benchmark, alternating sample by sample, and prints one table.

usage: compare.py [--rounds N] [--rows TEXT] NAME=PROGRAM [NAME=PROGRAM]
"""

import argparse
import os
import re
import statistics
import subprocess


class Build:
    def __init__(self, spec):
        self.name, path = spec.split("=", 1)
        self.process = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.metrics = self.read()
        self.rows = []
        while name := self.read(blank=True):
            self.rows.append(name)
        self.samples = {row: [] for row in self.rows}

    def read(self, blank=False):
        line = self.process.stdout.readline()
        if not line or not (blank or line.strip()):
            raise SystemExit(f"{self.name}: benchmark stopped")
        return line.strip()

    def sample(self, row):
        self.process.stdin.write(f"{self.rows.index(row)}\n")
        self.process.stdin.flush()
        self.samples[row].append([float(value) for value in self.read().split()])


def p95(values):
    return sorted(values)[min(len(values) - 1, int(len(values) * 0.95))]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=15)
    parser.add_argument("--rows", default="", help="only rows whose name matches this expression")
    parser.add_argument("builds", nargs="+")
    args = parser.parse_args()
    load = [os.getloadavg()[0]]
    builds = [Build(spec) for spec in args.builds]
    rows = [row for row in builds[0].rows if re.search(args.rows, row) and all(row in b.rows for b in builds)]
    for turn in range(args.rounds):
        for row in rows:
            for build in builds if turn % 2 == 0 else reversed(builds):
                build.sample(row)
    load.append(os.getloadavg()[0])

    metrics = builds[0].metrics.split()
    print(f"load {load[0]:.1f} to {load[1]:.1f}, {args.rounds} rounds, median (95th percentile for time)")
    print(f"{'row':<24}{'build':<8}{metrics[0] + ' (p95)':>20}" + "".join(f"{m:>11}" for m in metrics[1:]))
    for row in rows:
        for build in builds:
            columns = list(zip(*build.samples[row]))
            wall = f"{statistics.median(columns[0]):.2f} ({p95(columns[0]):.2f})"
            rest = "".join(f"{statistics.median(c):>11.2f}" for c in columns[1:])
            print(f"{row:<24}{build.name:<8}{wall:>20}{rest}")


main()
