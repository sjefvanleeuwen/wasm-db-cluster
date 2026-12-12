#!/usr/bin/env python3
import json
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    model_cli = Path(sys.argv[1])
    fixture = Path(sys.argv[2])
    source = fixture.read_text(encoding="utf-8")
    imported = subprocess.run(
        [str(model_cli), "--import-dmn-decimal", str(fixture)],
        check=True, capture_output=True, text=True,
    )
    operation = json.loads(imported.stdout)
    assert operation == {
        "id": "decision-table-feel-decimal-v1",
        "hitPolicy": "first",
        "result": "decisionResult",
        "inputTypes": {"amount": "decimal", "guard": "decimal"},
        "rules": [
            {"when": {"amount": "< 100", "guard": "-"}, "result": "review"},
            {"when": {"amount": "[100..250]", "guard": ">= 1"}, "result": "approve"},
            {"when": {"amount": "> 250", "guard": "-"}, "result": "review-again"},
        ],
    }, operation

    invalid_documents = [
        source.replace('hitPolicy="FIRST"', 'hitPolicy="RULE_ORDER"'),
        source.replace('typeRef="feel:number"', 'typeRef="feel:string"', 1),
        source.replace('<text>&gt;= 1</text>', '<text>not(not(1))</text>'),
        source.replace('<decision id="riskDecision"', '<decision id="otherDecision"')
        .replace('</decision>\n</definitions>', '</decision><decision id="other"><decisionTable/></decision>\n</definitions>'),
    ]
    with tempfile.TemporaryDirectory(prefix="raftdb-dmn-import-") as temp_dir:
        for index, document in enumerate(invalid_documents):
            path = Path(temp_dir) / f"invalid-{index}.dmn"
            path.write_text(document, encoding="utf-8")
            result = subprocess.run(
                [str(model_cli), "--import-dmn-decimal", str(path)],
                capture_output=True, text=True,
            )
            assert result.returncode != 0, (index, result.stdout)
        oversized = Path(temp_dir) / "oversized.dmn"
        oversized.write_bytes(b" " * (1024 * 1024 + 1))
        result = subprocess.run(
            [str(model_cli), "--import-dmn-decimal", str(oversized)],
            capture_output=True, text=True,
        )
        assert result.returncode != 0, "oversized DMN file was accepted"
    print("PASS: bounded DMN 1.5 decimal decision-table import and fail-closed rejection")


if __name__ == "__main__":
    main()
