#!/usr/bin/env python3
"""Compare row and columnar aggregation on one synthetic temporal workload."""

import argparse
import json
import math
import platform
import sqlite3
import subprocess
import tempfile
import time
from contextlib import closing
from pathlib import Path


def workload():
    changes = []
    for i in range(768):
        start = (i % 7) * 5
        changes.append({
            "op": "set", "table": "analyticsSamples", "key": f"{i:04}",
            "from": start, "to": start + 60,
            "value": {"tenant": "A", "bucket": i % 32, "amount": i % 101},
        })
    plan = {
        "input": {"op": "scan", "table": "analyticsSamples"},
        "by": ["bucket"],
        "measures": [{"fn": "count", "as": "n"}, {"fn": "sum", "field": "amount", "as": "total"}],
    }
    return {
        "changes": changes, "rounds": 21, "warmups": 2, "batchSize": 3,
        "coordinates": {"snapshot": {"at": 50}, "interval": {"from": 0, "to": 100}},
        "plans": {"row": {"op": "group", **plan}, "columnar": {"op": "columnarGroup", **plan}},
    }


def normalized(rows):
    return sorted(rows, key=lambda row: (row["validFrom"], row["validTo"], row["values"]["bucket"]))


def profile(fixture, execute, runtime):
    results = []
    for mode, coordinates in fixture["coordinates"].items():
        expected = normalized(execute(coordinates, fixture["plans"]["row"])["rows"])
        if not expected or (mode == "snapshot" and sum(row["values"]["n"] for row in expected) != len(fixture["changes"])):
            raise RuntimeError(f"Invalid {mode} profiling result")
        samples = {variant: [] for variant in fixture["plans"]}
        for i in range(fixture["warmups"] + fixture["rounds"]):
            variants = list(fixture["plans"])
            if i % 2:
                variants.reverse()
            for variant in variants:
                start = time.perf_counter_ns()
                result = execute(coordinates, fixture["plans"][variant])
                elapsed = (time.perf_counter_ns() - start) / 1e6
                if normalized(result["rows"]) != expected:
                    raise RuntimeError(f"{runtime} {mode} {variant} disagrees with the row engine")
                if i >= fixture["warmups"]:
                    samples[variant].append(elapsed)
        for variant, values in samples.items():
            ordered = sorted(values)
            percentiles = {f"p{p}Ms": round(ordered[math.ceil(p * len(ordered) / 100) - 1], 3)
                           for p in (50, 95, 99)}
            results.append({"mode": mode, "execution": variant, "outputRows": len(expected), **percentiles})
    return {"runtime": runtime, "os": platform.platform(), "inputRows": len(fixture["changes"]),
            "rounds": fixture["rounds"], "warmups": fixture["warmups"], "results": results}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", nargs="?", type=lambda path: str(Path(path).resolve()))
    parser.add_argument("--runtime", choices=["native", "wasmer"], default="native")
    parser.add_argument("--fixture", action="store_true", help="Print the shared workload for another runtime")
    args = parser.parse_args()
    fixture = workload()
    if args.fixture:
        print(json.dumps(fixture))
        return
    if not args.executable:
        parser.error("a standalone executable or Wasmer launcher is required")
    with tempfile.TemporaryDirectory() as directory:
        database = str(Path(directory) / "analytics.sqlite")

        def run(*command):
            return json.loads(subprocess.run([args.executable, database, *command], check=True,
                                             capture_output=True, text=True).stdout)

        run("init")
        with closing(sqlite3.connect(database)) as db, db:
            db.execute("INSERT INTO temporal_transactions VALUES(1,1,1000,0)")
            db.executemany("INSERT INTO temporal_versions "
                           "(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) "
                           "VALUES(?,?,?,?,1,NULL,?)",
                           ((row["table"], row["key"], row["from"], row["to"], json.dumps(row["value"]))
                            for row in fixture["changes"]))

        def query(coordinates, plan):
            encoded = json.dumps(plan)
            if "at" in coordinates:
                return run("snapshot", "1", str(coordinates["at"]), encoded)
            return run("query", "1", str(coordinates["from"]), str(coordinates["to"]), encoded)

        print(json.dumps(profile(fixture, query, f"{args.runtime}-standalone-process"), indent=2))


if __name__ == "__main__":
    main()
