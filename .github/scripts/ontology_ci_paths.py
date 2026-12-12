#!/usr/bin/env python3
"""Route exact ontology fixtures and xone acceptance changes to focused tests.

Only the exact SHACL fixture set, exact xone runtime acceptance bundle, or
exact three-file CI-router bootstrap bundle may select focused acceptance.
All other production, mixed, unknown, empty, or unsupported-event changes use
the full matrix.
"""
from __future__ import annotations

import os
import subprocess
import sys


FOCUSED = "ontology-fixture"
SETUP = "ontology-ci-setup"
XONE = "ontology-xone-runtime"
FULL = "full"
SETUP_FILES = {
    ".github/scripts/ontology_ci_paths.py",
    ".github/workflows/core.yml",
    ".github/workflows/pages.yml",
}
ALLOWED = {
    "ONTOLOGY-CATALOG.md",
    "ontology_interchange_tests.py",
    "frontend/unified-browser-test.js",
}
XONE_ALLOWED = {
    "ONTOLOGY-CATALOG.md",
    "ROADMAP.md",
    "frontend/unified-browser-test.js",
    "native-ontology-graph-write.h",
    "native-ontology-interchange.h",
    "native-ontology-validation.h",
    "ontology_interchange_tests.py",
}


def route(paths: list[str], event: str) -> str:
    """Choose focused only for the exact fixture set or setup bundle."""
    if event != "pull_request" or not paths:
        return FULL
    normalized = {path.replace("\\", "/") for path in paths}
    if len(normalized) != len(paths):
        return FULL
    if normalized == SETUP_FILES:
        return SETUP
    if normalized == ALLOWED:
        return FOCUSED
    if normalized == XONE_ALLOWED:
        return XONE
    return FULL


def changed_paths(event: str, base: str, head: str) -> list[str]:
    if event != "pull_request" or not base or not head or set(base) == {"0"}:
        return []
    result = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", "-z", f"{base}...{head}"],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    return [path.decode("utf-8") for path in result.stdout.split(b"\0") if path]


def self_test() -> None:
    cases = [
        (["ONTOLOGY-CATALOG.md", "ontology_interchange_tests.py",
          "frontend/unified-browser-test.js"], "pull_request", FOCUSED),
        (["ONTOLOGY-CATALOG.md", "ROADMAP.md", "frontend/unified-browser-test.js",
          "native-ontology-graph-write.h", "native-ontology-interchange.h",
          "native-ontology-validation.h", "ontology_interchange_tests.py"],
         "pull_request", XONE),
        (["ONTOLOGY-CATALOG.md", "ROADMAP.md", "frontend/unified-browser-test.js",
          "native-ontology-interchange.h", "ontology_interchange_tests.py"],
         "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md", "ROADMAP.md", "frontend/unified-browser-test.js",
          "native-ontology-graph-write.h", "native-ontology-interchange.h",
          "native-ontology-validation.h", "ontology_interchange_tests.py", "unknown.txt"],
         "pull_request", FULL),
        (["ontology_interchange_tests.py"], "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md", "ontology_interchange_tests.py"], "pull_request", FULL),
        ([".github/scripts/ontology_ci_paths.py", ".github/workflows/core.yml",
          ".github/workflows/pages.yml"], "pull_request", SETUP),
        ([".github/scripts/ontology_ci_paths.py", ".github/workflows/core.yml"],
         "pull_request", FULL),
        ([".github/scripts/ontology_ci_paths.py", ".github/workflows/core.yml",
          ".github/workflows/pages.yml", "native-ontology-interchange.h"],
         "pull_request", FULL),
        (["native-ontology-interchange.h", "ontology_interchange_tests.py"],
         "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md", "ROADMAP.md", "frontend/unified-browser-test.js",
          "native-ontology-graph-write.h", "native-ontology-interchange.h",
          "native-ontology-validation.h", "ontology_interchange_tests.py"],
         "pull_request", XONE),
        (["frontend/unified-browser-test.js", "frontend/unified-engine.cpp"],
         "pull_request", FULL),
        ([".github/workflows/core.yml", "ontology_interchange_tests.py"],
         "pull_request", FULL),
        (["ONTOLOGY-CATALOG.md"], "pull_request", FULL),
        (["frontend/unified-browser-test.js"], "push", FULL),
        (["unexpected.txt"], "pull_request", FULL),
        ([], "pull_request", FULL),
    ]
    for paths, event, expected in cases:
        actual = route(paths, event)
        if actual != expected:
            raise AssertionError(f"{event} {paths}: expected {expected}, got {actual}")


def main() -> int:
    if "--self-test" in sys.argv:
        self_test()
        print("Ontology CI path routing self-test passed.")
        return 0

    event = os.environ.get("GITHUB_EVENT_NAME", "")
    base = os.environ.get("BASE_SHA", "")
    head = os.environ.get("HEAD_SHA", "")
    try:
        paths = changed_paths(event, base, head)
    except Exception as exc:
        print(f"Path classification failed; selecting full matrix: {exc}", file=sys.stderr)
        paths = []
    scope = route(paths, event)
    print(f"Changed paths: {paths}", file=sys.stderr)
    print(f"Selected CI scope: {scope}", file=sys.stderr)
    output = os.environ.get("GITHUB_OUTPUT")
    if output:
        with open(output, "a", encoding="utf-8") as stream:
            stream.write(f"scope={scope}\n")
    else:
        print(f"scope={scope}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

