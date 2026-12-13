#!/usr/bin/env bash
#
# Copyright (c) 2026 The TrueNorth developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
#
# Run every fuzz target on a few fixed inputs and compare the set of failing
# targets against a committed baseline.
#
# This is not fuzzing. It finds a target that fails on input as plain as an
# empty file, which is what a broken helper looks like: ConsumeTxDestination
# asserts that it has a case for every destination type, had one too few
# after P2QRH was added, and every target that called it aborted. Nothing ran
# the targets, so nothing noticed.
#
# The baseline works as test/ci-known-failing-suites.txt does: it is compared
# in both directions, so a new failure fails the run and so does a listed
# target that starts passing.
#
# Needs a fuzz binary that executes targets and was built without a fuzzing
# engine, so that it runs a target once per input file: configure a build
# directory of its own with -DBUILD_FOR_FUZZING=ON. The fuzz binary of an
# ordinary build only lists its targets and refuses to run them.

set -uo pipefail

FUZZ_BIN="${1:-build/bin/fuzz}"
BASELINE="${2:-test/ci-known-failing-fuzz-targets.txt}"
TARGET_TIMEOUT="${FUZZ_SMOKE_TIMEOUT:-300}"

if [ ! -x "$FUZZ_BIN" ]; then
    echo "error: fuzz binary not found or not executable: $FUZZ_BIN" >&2
    exit 2
fi
if [ ! -f "$BASELINE" ]; then
    echo "error: baseline not found: $BASELINE" >&2
    exit 2
fi

# The binary prints its targets and then aborts, by design.
mapfile -t targets < <(PRINT_ALL_FUZZ_TARGETS_AND_ABORT=1 "$FUZZ_BIN" 2>/dev/null | grep -E '^[a-z0-9_]+$' | sort)
if [ "${#targets[@]}" -eq 0 ]; then
    echo "error: no fuzz targets listed -- was the binary built with a fuzzing engine?" >&2
    exit 2
fi

# The fuzz binary of an ordinary build exits here with a message saying how
# it must be compiled. Report that once instead of as a failure per target.
if probe="$(FUZZ="${targets[0]}" "$FUZZ_BIN" </dev/null 2>&1)"; then :; else
    if grep -q 'Must compile with' <<<"$probe"; then
        echo "error: $FUZZ_BIN does not execute fuzz targets: $(head -1 <<<"$probe")" >&2
        exit 2
    fi
fi

work="$(mktemp -d)"
actual="$(mktemp)"
expected="$(mktemp)"
trap 'rm -rf "$work" "$actual" "$expected"' EXIT

# Fixed inputs: nothing, one zero byte, all ones, and every byte value in
# order, sixteen times over.
inputs="$work/inputs"
mkdir "$inputs"
: > "$inputs/empty"
printf '\000' > "$inputs/zero"
head -c 64 /dev/zero | tr '\000' '\377' > "$inputs/ones"
for _ in $(seq 16); do
    for byte in $(seq 0 255); do
        printf "\\$(printf '%03o' "$byte")"
    done
done > "$inputs/ramp"

pass=0
fail=0
for target in "${targets[@]}"; do
    if out="$(FUZZ="$target" timeout "$TARGET_TIMEOUT" "$FUZZ_BIN" "$inputs/empty" "$inputs/zero" "$inputs/ones" "$inputs/ramp" 2>&1)"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "$target" >> "$actual"
        printf '  %-44s %s\n' "$target" "$(grep -m1 -vE '^\s*$' <<<"$out" | cut -c1-110)"
    fi
done
sort -o "$actual" "$actual" 2>/dev/null || : > "$actual"

grep -vE '^\s*(#|$)' "$BASELINE" | sort > "$expected"

echo
echo "fuzz targets: $pass passed, $fail failed"

new_failures="$(comm -23 "$actual" "$expected")"
now_passing="$(comm -13 "$actual" "$expected")"

status=0
if [ -n "$new_failures" ]; then
    echo
    echo "REGRESSION -- these targets are failing and are not in the baseline:"
    sed 's/^/  /' <<<"$new_failures"
    status=1
fi
if [ -n "$now_passing" ]; then
    echo
    echo "These baseline targets now PASS. Remove them from $BASELINE:"
    sed 's/^/  /' <<<"$now_passing"
    status=1
fi
if [ "$status" -eq 0 ]; then
    echo "Failing set matches the baseline exactly."
fi
exit "$status"
