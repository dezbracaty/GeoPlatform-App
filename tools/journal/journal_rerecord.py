#!/usr/bin/env python3
"""Temporary migration from existing Journal operations to captured v3 signal groups."""

import argparse
import json
from pathlib import Path
import shutil
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance import load_case, materialize_journal
from acceptance_configuration import (INITIALIZATION_JOURNAL, configuration_environment,
                                      owned_application_exited, prepare_theme, seal_configuration)
from output_scope import WorkScope, absolute_directory, output_root, project_root
from run_acceptance import regression_environment
from journal_execution_session import JournalExecutionSession
from journal_runner import SIGNAL_NAME, load_journal, write_journal


def capture_document(source):
    document = json.loads(source)
    if (not isinstance(document, dict) or set(document) != {"formatVersion", "entries"} or
            document["formatVersion"] not in (2, 3) or not isinstance(document["entries"], list)):
        raise ValueError("Expected a Journal formatVersion 2 or 3 document")
    entries = []
    for row in document["entries"]:
        if isinstance(row, str):
            if document["formatVersion"] != 3 or not SIGNAL_NAME.fullmatch(row):
                raise ValueError(f"Invalid source signal marker: {row!r}")
            continue
        if not isinstance(row, dict) or not isinstance(row.get("payload"), dict):
            raise ValueError("Invalid source Journal operation")
        row["payload"].pop("uiReady", None)
        entries.append(row)
    return {"formatVersion": 2, "entries": entries}


def encoded(document):
    return json.dumps(document, ensure_ascii=False).encode("utf-8")


def observation_schedule(source, document, interval, observe_before=()):
    """Sample lifecycle events before the operation that needs them."""
    operations = (row for row in json.loads(source)["entries"] if isinstance(row, dict))
    delay = 0
    previous_input_window = ""
    first_preview_input = True
    entries = []
    for index, (original, runtime) in enumerate(zip(operations, document["entries"], strict=True), 1):
        if index in observe_before or "uiReady" in original["payload"]:
            delay += interval
        if original["kind"].startswith("input."):
            payload = original["payload"]
            window = (payload.get("window") or {}).get("objectName", "")
            if window == "smoothui.fileBrowser" and window != previous_input_window:
                delay += 1000
            previous_input_window = window
            target = str(payload.get("target", ""))
            if first_preview_input and (target.startswith("slicing.preview.") or target == "printOutputExportButton"):
                delay += interval
                first_preview_input = False
        entries.append(dict(runtime, atMs=runtime["atMs"] + delay))
    return dict(document, entries=entries)


def with_signals(operations, groups):
    if len(groups) != len(operations) + 1:
        raise ValueError("Capture did not report a signal group for every operation and the tail")

    entries = []
    for index, group in enumerate(groups):
        if group.get("group") != index:
            raise ValueError(f"Out-of-order capture group at position {index}")
        names = group.get("observed")
        if not isinstance(names, list) or any(
                not isinstance(name, str) or not SIGNAL_NAME.fullmatch(name) for name in names):
            raise ValueError(f"Invalid signal names in capture group {index}")
        entries.extend(names)
        if index < len(operations):
            entries.append(operations[index])
    if all(isinstance(row, dict) for row in entries):
        raise ValueError("Capture recorded no signals")
    return {"formatVersion": 3, "entries": entries}


def write_candidate(path, document):
    entries = []
    for row in document["entries"]:
        entries.append({"marker": row} if isinstance(row, str) else row.copy())
    # A marker inherits the upcoming operation's time. Sequence preserves all
    # positions, including markers in the tail and operations at the same time.
    at_ms = next(row["atMs"] for row in reversed(entries) if "atMs" in row)
    for index in range(len(entries) - 1, -1, -1):
        row = entries[index]
        at_ms = row.setdefault("atMs", at_ms)
        row["sequence"] = index + 1
    return write_journal(path, entries)


def rerecord(source, application, output, assets, timeout, observation_interval, observe_before, capture_only=False):
    source = source.resolve(strict=True)
    application = application.resolve(strict=True)
    original = source.read_bytes()
    authored = capture_document(original)
    if any(not 1 <= index <= len(authored["entries"]) for index in observe_before):
        raise ValueError("An observation index is outside the source Journal operations")

    case = None
    runtime = authored
    if assets is not None:
        assets = assets.resolve(strict=True)
        name = source.parent.parent.name
        if source != assets / "scenarios" / name / "events" / "Journal.json":
            raise ValueError("With --assets, --run must name that repository's scenario Journal")
        case = load_case(assets, name, lambda path, *, source=None:
                         load_journal(path, source=encoded(capture_document(source or original))))
        runtime = json.loads(case["document"]["source"])

    output.mkdir(parents=True, exist_ok=False)
    app_root = Path(__file__).resolve().parents[2]
    scope = WorkScope(output_root(project_root(app_root)), "rerecord-" + uuid.uuid4().hex)
    scratch = scope.begin(owner="local Journal replay")
    session = JournalExecutionSession()
    safe_to_reclaim = True

    def execute(phase, journal, configuration, **options):
        nonlocal safe_to_reclaim
        safe_to_reclaim = False
        result = session.run(journal, application=application, output_dir=output / phase,
                             environment_overrides=configuration_environment(configuration, regression_environment()),
                             startup_timeout=120, replay_timeout=timeout, **options)
        safe_to_reclaim = not result.get("cleanupErrors") and (
            "applicationPid" not in result or owned_application_exited(result))
        if not safe_to_reclaim or not result["success"]:
            raise RuntimeError(f"{phase}: {result.get('error') or result.get('cleanupErrors') or 'replay failed'}")
        return result

    def replay(phase, document, *, capture):
        configuration = scratch / phase / "config"
        shutil.copytree(seed, configuration)
        validate = not (capture and capture_only)
        if case:
            prepare_theme(configuration / "GPlatform.ini", case["metadata"].get("preconditions", {}).get("theme"))
            exports = scratch / phase / "exports"
            exports.mkdir()
            journal, _ = materialize_journal(dict(case, runtimeSource=encoded(document)),
                output / phase, exports, application=application, declarations=scratch / phase / "source")
            return execute(phase, journal, configuration, capture_signals=capture, validate=validate)
        return execute(phase, source, configuration, capture_signals=capture, validate=validate,
                       journal_source=encoded(document))

    try:
        seed = scratch / "initialization" / "config"
        seed.mkdir(parents=True)
        execute("initialization", INITIALIZATION_JOURNAL, seed)
        seal_configuration(seed)

        timeline = observation_schedule(original, runtime, observation_interval, observe_before)
        captured = replay("capture", timeline, capture=True)
        groups = captured.get("capturedSignalGroups", [])
        candidate = write_candidate(output / "Journal.json", with_signals(authored["entries"], groups))
        verification = "pending"
        if not capture_only:
            verified = replay("verification", with_signals(runtime["entries"], groups), capture=False)
            verification = verified["acceptance"]
        return {"candidate": str(candidate), "operations": len(authored["entries"]),
                "signals": sum(len(group["observed"]) for group in groups),
                "verification": verification}
    finally:
        if safe_to_reclaim:
            scope.transfer("executing", "finished", released=True, result=str(output))
            receipt = scope.reclaim()
            if receipt["phase"] != "reclaimed":
                raise RuntimeError(receipt["cleanup_blocked"]["reason"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="New directory for the candidate and replay reports")
    parser.add_argument("--assets", type=Path, help="TestAssets root for portable scenario Journals")
    parser.add_argument("--timeout", type=int, default=180, help="Maximum seconds for each replay")
    parser.add_argument("--observation-ms", type=int, default=6500,
                        help="Extra recording time for observing lifecycle events at a historical checkpoint")
    parser.add_argument("--observe-before", type=int, action="append", default=[], metavar="INDEX",
                        help="Also observe before this 1-based operation during recording")
    parser.add_argument("--capture-only", action="store_true", help="Write a candidate for later formal regression")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.observation_ms < 0:
        parser.error("--observation-ms must be nonnegative")
    try:
        result = rerecord(args.run, args.app, absolute_directory(args.output.absolute()), args.assets,
                          args.timeout, args.observation_ms, args.observe_before, args.capture_only)
    except (OSError, RuntimeError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 1
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
