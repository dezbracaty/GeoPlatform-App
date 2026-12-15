"""Real-file import check; no desktop automation and no C++ business assertions.

Example (from repository root):
  python3 App/tests/specialized/test_gcode_file_import.py \
    --probe build-Release/GPlatform/tests/AppCheck \
    --gcode /path/to/file.gcode --output /tmp/new-import-evidence

Runs the real file.import Action in two fresh, windowless processes. This is
not a visual acceptance test; screenshots require the full application.
"""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

APP_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(APP_ROOT / "tools/journal"))
from journal_runner import compare_serialized_data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", required=True, type=Path)
    parser.add_argument("--gcode", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    probe, source, output = args.probe.resolve(), args.gcode.resolve(), args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    with source.open("rb") as stream:
        source_sha = hashlib.file_digest(stream, "sha256").hexdigest()
        stream.seek(0)
        layer_match = re.search(rb"; total layer number:\s*(\d+)", stream.read(65536))
    expected_layers = int(layer_match[1]) if layer_match else None
    checks, observations, warnings = [], [], []

    def check(name, passed):
        checks.append({"name": name, "passed": bool(passed)})

    for index in (1, 2):
        evidence = output / f"run{index}.jsonl"
        log = output / f"run{index}.log"
        environment = dict(os.environ, GPLATFORM_CONFIG_ROOT=str(output / f"config{index}"),
                           GPLATFORM_OUTPUT_ROOT=str(output / f"output{index}"))
        with log.open("wb") as stream:
            process = subprocess.run(
                [str(probe), "--gcode-import-probe", str(source), str(evidence),
                 str(APP_ROOT / "config/app_menus.json")],
                stdout=stream, stderr=subprocess.STDOUT, env=environment, timeout=90, check=False)
        check(f"run{index}: process exited normally", process.returncode == 0)
        events = [json.loads(line) for line in evidence.read_text().splitlines()] if evidence.exists() else []
        dispatches = [event for event in events if event.get("event") == "dispatch"]
        completions = [event for event in events if event.get("event") == "completed"]
        check(f"run{index}: one dispatch and one completion", len(dispatches) == len(completions) == 1)
        if len(dispatches) != 1 or len(completions) != 1:
            continue
        dispatch, result = dispatches[0], completions[0]
        check(f"run{index}: request accepted", dispatch["accepted"])
        check(f"run{index}: import completed", result["success"] and not result["error"])
        check(f"run{index}: preview environment selected", result["environment"] == "slicing")
        check(f"run{index}: layers match file header", result.get("totalLayers", 0) > 0 and
              (expected_layers is None or result["totalLayers"] == expected_layers))
        check(f"run{index}: drawable segments produced", result.get("renderSegmentCount", 0) > 0)
        check(f"run{index}: DB serialized", bool(result.get("serializedBase64")) and
              result.get("serializationFormat") == "transdb.cereal-portable-binary.v1")
        observations.append(result)
        text = log.read_text(errors="replace")
        errors = sorted(set(re.findall(r"\[error\]\s+(.+)", text)))
        if errors:
            warnings.append({"run": index, "parserErrors": errors})

    comparison = None
    if len(observations) == 2 and all(item.get("serializedBase64") for item in observations):
        comparison, _, _ = compare_serialized_data(
            observations[0]["serializedBase64"], observations[1]["serializedBase64"])
        check("full FIELD serialization matches between fresh processes", comparison["equal"])
        check("runtime DBInstanceID repeats", observations[0]["dbInstanceId"] == observations[1]["dbInstanceId"])
        check("layer and segment counts repeat", all(
            observations[0][key] == observations[1][key] for key in ("totalLayers", "renderSegmentCount")))
    with source.open("rb") as stream:
        check("input file unchanged", source_sha == hashlib.file_digest(stream, "sha256").hexdigest())
    report = {
        "source": str(source), "sourceSha256": source_sha, "expectedLayers": expected_layers,
        "checksPassed": all(item["passed"] for item in checks), "checks": checks,
        "observations": [{key: value for key, value in item.items() if key != "serializedBase64"}
                         for item in observations],
        "serializationComparison": comparison, "parserWarnings": warnings,
        "visualVerification": "not performed: windowless importer probe",
    }
    (output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    # Parser error diagnostics prevent an unqualified acceptance pass even if
    # the importer produces a drawable preview and the consistency checks pass.
    return 0 if report["checksPassed"] and not warnings else 1


if __name__ == "__main__":
    raise SystemExit(main())
