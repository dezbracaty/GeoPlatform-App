#!/usr/bin/env python3
"""Replay the original Journal timeline once and write a v3 signal capture."""

import argparse
import hashlib
import json
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from acceptance import load_case, materialize_journal
from acceptance_configuration import configuration_environment, owned_application_exited, prepare_theme
from output_scope import WorkScope, absolute_directory, output_root, project_root
from run_acceptance import regression_environment
from journal_execution_session import JournalExecutionSession
from journal_runner import SIGNAL_NAME, load_journal, write_journal
from session_repository import JOURNAL_PATH


def capture_document(source):
    document = json.loads(source)
    if (not isinstance(document, dict) or type(document.get("formatVersion")) is not int or
            document["formatVersion"] not in (2, 3) or not isinstance(document.get("entries"), list)):
        raise ValueError("Expected a Journal formatVersion 2 or 3 document with entries")
    entries = []
    for row in document["entries"]:
        if isinstance(row, str) and row.startswith("#"):
            continue
        if not isinstance(row, dict) or not isinstance(row.get("payload"), dict):
            raise ValueError("Invalid source Journal operation")
        row["payload"].pop("uiReady", None)
        entries.append(row)
    return {**document, "formatVersion": 2, "entries": entries}


def encoded(document):
    return json.dumps(document, ensure_ascii=False).encode("utf-8")


def with_signals(operations, groups, *, main_window_size=None):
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
    document = {"formatVersion": 3, "entries": entries}
    if main_window_size is not None:
        document["mainWindowLogicalSize"] = main_window_size
    return document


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
    return write_journal(path, entries, main_window_size=document.get("mainWindowLogicalSize"))


def rerecord(source, application, output, assets, timeout, *, background=True):
    if source.suffix.lower() != '.gpjournal':
        raise ValueError('--run requires a .gpjournal file')
    source = source.resolve(strict=True)
    application = application.resolve(strict=True)
    original = source.read_bytes()
    authored = capture_document(original)
    authored_source = encoded(authored)
    load_journal(source, source=authored_source, validate_checkpoints=False)

    case = None
    if assets is not None:
        assets = assets.resolve(strict=True)
        name = source.parent.parent.name
        if source != assets / "scenarios" / name / JOURNAL_PATH:
            raise ValueError("With --assets, --run must name that repository's scenario Journal")
        case = load_case(assets, name, lambda path: load_journal(
            path, source=authored_source, validate_checkpoints=False), verify=False)

    output.mkdir(parents=True, exist_ok=False)
    app_root = Path(__file__).resolve().parents[2]
    scope = WorkScope(output_root(project_root(app_root)), "rerecord-" + uuid.uuid4().hex)
    scratch = scope.begin(owner="local Journal replay")
    safe_to_reclaim = True
    try:
        configuration = scratch / "config"
        configuration.mkdir()
        report_dir = output / "capture"
        journal, runtime_source = source, authored_source
        if case:
            prepare_theme(configuration / "GPlatform.ini", case["metadata"].get("preconditions", {}).get("theme"))
            exports = output / "exports"
            exports.mkdir()
            journal, _ = materialize_journal(dict(case, runtimeSource=authored_source),
                report_dir, exports, declarations=output / "runtime", bind_baselines=False)
            runtime_source = None
        environment = configuration_environment(configuration, regression_environment(background=background))
        safe_to_reclaim = False
        captured = JournalExecutionSession().run(
            journal, application=application, output_dir=report_dir, environment_overrides=environment,
            startup_timeout=120, replay_timeout=timeout, capture_signals=True, validate=False,
            journal_source=runtime_source, scenario_directory=journal.parent.parent if case else None)
        safe_to_reclaim = not captured.get("cleanupErrors") and (
            "applicationPid" not in captured or owned_application_exited(captured))
        if not safe_to_reclaim or not captured["success"]:
            error = captured.get("error") or captured.get("cleanupErrors") or "replay failed"
            raise RuntimeError(f"capture: {error} (report: {report_dir})")

        operations = authored["entries"]
        groups = captured.get("capturedSignalGroups", [])
        candidate = write_candidate(output / JOURNAL_PATH, with_signals(
            operations, groups, main_window_size=authored.get("mainWindowLogicalSize")))
        load_journal(candidate, validate_checkpoints=False)
        return {"candidate": str(candidate), "operations": len(operations),
                "signals": sum(len(group["observed"]) for group in groups),
                "sourceSha256": hashlib.sha256(original).hexdigest(),
                "verification": captured["acceptance"]}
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
    parser.add_argument("--timeout", type=int, default=180, help="Maximum seconds for the replay")
    parser.add_argument("--foreground", action="store_true",
                        help="Allow the owned macOS app to activate (default: background)")
    parser.add_argument("--observation-ms", type=int, help="Ignored legacy option")
    parser.add_argument("--observe-before", type=int, action="append", metavar="INDEX", help="Ignored legacy option")
    parser.add_argument("--capture-only", action="store_true", help="Legacy option, now the default")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    try:
        result = rerecord(args.run, args.app, absolute_directory(args.output.absolute()), args.assets,
                          args.timeout, background=not args.foreground)
    except (OSError, RuntimeError, ValueError) as exc:
        print(str(exc), file=sys.stderr)
        return 1
    print(json.dumps(result, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
