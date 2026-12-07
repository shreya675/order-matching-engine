#!/usr/bin/env bash
#
# Benchmarks several commits side by side.
#
# Each version is built from Git history with the same settings, the versions
# are run in turn for several rounds, and the median of each figure is
# reported. All versions must print the same event checksum.
#
#   bash bench/compare.sh                         # default versions, 5 rounds
#   ROUNDS=9 bash bench/compare.sh                # more rounds
#   bash bench/compare.sh old=abc1234 new=HEAD    # any commits
#
# The summary is also written to bench/results/comparison.md.

set -euo pipefail

# label=commit, oldest first. The first entry is the baseline.
DEFAULT_VERSIONS=(
    "baseline=e8b1dc4"
    "order-pool=0991e3c"
    "flat-index=3b333ee"
    "price-ladder=HEAD"
)

ROUNDS="${ROUNDS:-5}"
if [ "$#" -gt 0 ]; then
    VERSIONS=("$@")
else
    VERSIONS=("${DEFAULT_VERSIONS[@]}")
fi

cd "$(git rev-parse --show-toplevel)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "Building ${#VERSIONS[@]} versions in $WORK"
LABELS=()
for version in "${VERSIONS[@]}"; do
    label="${version%%=*}"
    commit="${version#*=}"
    LABELS+=("$label")

    # Build each version outside the working tree.
    mkdir -p "$WORK/$label/source"
    git archive "$commit" | tar -x -C "$WORK/$label/source"
    git rev-parse --short "$commit" > "$WORK/$label/commit"

    cmake -S "$WORK/$label/source" -B "$WORK/$label/build" \
        -DCMAKE_BUILD_TYPE=Release -DOME_BUILD_TESTS=OFF > "$WORK/$label/build.log" 2>&1 \
        && cmake --build "$WORK/$label/build" --target ome_bench >> "$WORK/$label/build.log" 2>&1 \
        || { echo "Build failed for $label ($commit):"; tail -20 "$WORK/$label/build.log"; exit 1; }
    echo "  built $label ($(cat "$WORK/$label/commit"))"
done

echo "Running $ROUNDS rounds"
for round in $(seq 1 "$ROUNDS"); do
    for label in "${LABELS[@]}"; do
        "$WORK/$label/build/ome_bench" --runs 3 > "$WORK/$label/round-$round.txt"
    done
    echo "  round $round of $ROUNDS done"
done

mkdir -p bench/results
python3 - "$WORK" "$ROUNDS" "${LABELS[@]}" <<'PYTHON' | tee bench/results/comparison.md
import glob
import os
import statistics
import subprocess
import sys

work, rounds, labels = sys.argv[1], sys.argv[2], sys.argv[3:]


def read_run(path):
    """Pulls the figures we report out of one ome_bench output file."""
    run = {}
    for line in open(path):
        words = line.split()
        if not words:
            continue
        if words[0] == "checksum":
            run["checksum"] = words[1]
        elif words[0] == "compiler":
            run["compiler"] = " ".join(words[1:])
        elif words[0] == "median":
            run["throughput"] = int(words[1].replace(",", ""))
        elif words[0] in ("all", "cancel", "modify") and len(words) >= 7:
            name = words[0]
            run[name + "_p50"] = int(words[2])
            if name == "all":
                run["p90"], run["p99"], run["p999"] = int(words[3]), int(words[4]), int(words[5])
    return run


results = {}
for label in labels:
    runs = [read_run(path) for path in sorted(glob.glob(os.path.join(work, label, "round-*.txt")))]
    commit = open(os.path.join(work, label, "commit")).read().strip()
    results[label] = (commit, runs)

checksums = {run["checksum"] for _, runs in results.values() for run in runs}
compiler = next(iter(results.values()))[1][0].get("compiler", "unknown")
try:
    cpu = subprocess.run(["lscpu"], capture_output=True, text=True).stdout
    cpu = next(line.split(":", 1)[1].strip() for line in cpu.splitlines() if "Model name" in line)
except Exception:
    cpu = "unknown"


def median(runs, key):
    return statistics.median(run[key] for run in runs)


print("# Benchmark comparison")
print()
print(f"Machine: {cpu}. Compiler: {compiler}. Release build, single thread.")
print(f"Each version was run {rounds} times in turn; every figure is the median across those rounds.")
print("Workload: 2,000,000 commands, book of about 10,000 orders, seed 42.")
print()
if len(checksums) == 1:
    print(f"All versions produced the same checksum (`{checksums.pop()}`), so they made exactly the same trades.")
else:
    print(f"WARNING: checksums differ between versions: {sorted(checksums)}")
print()
print("| Version | Commit | Commands per second | vs baseline | p50 | p90 | p99 | p99.9 | Cancel p50 | Modify p50 |")
print("|---|---|---|---|---|---|---|---|---|---|")
baseline = None
for label in labels:
    commit, runs = results[label]
    throughput = median(runs, "throughput")
    if baseline is None:
        baseline = throughput
    print(
        f"| {label} | `{commit}` | {throughput:,.0f} | {throughput / baseline:.2f}x "
        f"| {median(runs, 'all_p50'):.0f} ns | {median(runs, 'p90'):.0f} ns | {median(runs, 'p99'):.0f} ns "
        f"| {median(runs, 'p999'):.0f} ns | {median(runs, 'cancel_p50'):.0f} ns | {median(runs, 'modify_p50'):.0f} ns |"
    )
print()
print("Latencies are per command and include about 20 ns for reading the clock.")
PYTHON

echo
echo "Saved to bench/results/comparison.md"
