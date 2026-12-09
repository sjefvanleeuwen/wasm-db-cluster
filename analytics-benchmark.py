#!/usr/bin/env python3
"""Reproduce the native temporal aggregation comparison on Linux."""
import argparse
import json
import math
import os
import platform
import sqlite3
import statistics
import subprocess
import tempfile
import time
from pathlib import Path


def fixture(exe, database, rows):
    subprocess.run([exe, database, "init"], check=True, capture_output=True)
    with sqlite3.connect(database) as db:
        db.execute("INSERT INTO temporal_transactions VALUES(1,1,1000,0)")
        db.executemany(
            "INSERT INTO temporal_versions "
            "(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) "
            "VALUES('samples',?,?,?,1,NULL,?)",
            (
                (
                    f"{i:06}", (i % 7) * 5, (i % 7) * 5 + 60,
                    json.dumps({"bucket": i % 32, "amount": i % 101}),
                )
                for i in range(rows)
            ),
        )


def measure(command):
    with tempfile.TemporaryFile() as output, tempfile.TemporaryFile() as errors:
        start = time.perf_counter()
        with subprocess.Popen(command, stdout=output, stderr=errors) as process:
            _, status, usage = os.wait4(process.pid, 0)
            process.returncode = os.waitstatus_to_exitcode(status)
        elapsed_ms = (time.perf_counter() - start) * 1000
        if process.returncode:
            errors.seek(0)
            raise RuntimeError(errors.read().decode())
        output.seek(0)
        result = json.load(output)
    normalized_rows = sorted(
        result["rows"],
        key=lambda row: (row["validFrom"], row["validTo"], row["values"]["bucket"]),
    )
    return normalized_rows, elapsed_ms, (usage.ru_utime + usage.ru_stime) * 1000, usage.ru_maxrss


def percentile(samples, fraction):
    return sorted(samples)[math.ceil(len(samples) * fraction) - 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=lambda p: str(Path(p).resolve()))
    parser.add_argument("--rounds", type=int, default=15)
    args = parser.parse_args()
    if not platform.system() == "Linux" or args.rounds < 2:
        parser.error("Linux and at least two measured rounds are required")

    cpu = next(
        (line.split(":", 1)[1].strip()
         for line in Path("/proc/cpuinfo").read_text().splitlines() if line.startswith("model name")),
        platform.machine(),
    )
    results = []
    with tempfile.TemporaryDirectory() as directory:
        for rows in (8192, 32768):
            database = str(Path(directory) / f"{rows}.sqlite")
            fixture(args.executable, database, rows)
            for mode, valid_time in (("snapshot", ["50"]), ("query", ["0", "100"])):
                # The row engine has a 10,000-row cap. Use its spill path
                # for the larger input while keeping the same result contract.
                variants = [
                    ("columnar", mode, "columnarGroup"),
                    ("row", mode, "group") if rows < 10000 else ("spill", f"spill-{mode}", "group"),
                ]
                commands = []
                for _, execution, operator in variants:
                    plan = {
                        "op": operator,
                        "input": {"op": "scan", "table": "samples"},
                        "by": ["bucket"],
                        "measures": [
                            {"fn": "count", "as": "n"},
                            {"fn": "sum", "field": "amount", "as": "total"},
                        ],
                    }
                    commands.append([args.executable, database, execution, "1", *valid_time, json.dumps(plan)])
                expected = measure(commands[0])[0]
                timings = [[], []]
                for round_number in range(args.rounds):
                    for index in (round_number % 2, 1 - round_number % 2):
                        output, elapsed, cpu_ms, peak_kib = measure(commands[index])
                        if output != expected:
                            raise RuntimeError("Analytical paths produced different results")
                        timings[index].append((elapsed, cpu_ms, peak_kib))
                for (variant, _, _), samples in zip(variants, timings):
                    elapsed, cpu_samples, rss = zip(*samples)
                    results.append({
                        "inputRows": rows, "mode": mode, "execution": variant, "outputRows": len(expected),
                        "p50Ms": round(statistics.median(elapsed), 2),
                        "p95Ms": round(percentile(elapsed, 0.95), 2),
                        "p99Ms": round(percentile(elapsed, 0.99), 2),
                        "medianCpuMs": round(statistics.median(cpu_samples), 2),
                        "peakRssKiB": max(rss),
                    })
    print(json.dumps({"cpu": cpu, "os": platform.platform(), "rounds": args.rounds, "results": results}, indent=2))


if __name__ == "__main__":
    main()
