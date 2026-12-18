import base64
import argparse
import copy
import hashlib
import html
import json
import os
import re
import sys
import time
import threading
import uuid
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from pathlib import Path
from urllib.parse import quote
from session_repository import JOURNAL_PATH, JournalSessionRepository
from journal_replay_evidence import ReplayEvidence, runtime_document


SIGNAL_NAME = re.compile(r"#[A-Za-z0-9_.-]+")
DB_SERIALIZATION_FORMAT = "transdb.cereal-portable-binary.v1"
ENTRY_KINDS = {
    "input.mouse",
    "input.key",
    "input.imeCommit",
    "input.pointer",
    "input.wheel",
    "input.dragDrop",
    "input.close",
    "action",
    "verify.db",
    "verify.screenshot",
    "capture.db",
}


class JournalFormatError(ValueError):
    pass


def _screenshot_region(value):
    """Optional physical-pixel [x, y, width, height] comparison rectangle."""
    if value is None:
        return None
    if (not isinstance(value, (list, tuple)) or len(value) != 4 or
            any(type(number) is not int for number in value) or
            value[0] < 0 or value[1] < 0 or value[2] <= 0 or value[3] <= 0):
        raise ValueError("screenshot region must be [x, y, width, height] with nonnegative origin and positive size")
    return tuple(value)



def _screenshot_regions(region=None, regions=None):
    if regions is None:
        single = _screenshot_region(region)
        return None if single is None else [single]
    if region is not None:
        raise ValueError("screenshot region and regions are mutually exclusive")
    if not isinstance(regions, list) or not regions:
        raise ValueError("screenshot regions must be a non-empty array of rectangles")
    rectangles = [_screenshot_region(value) for value in regions]
    if any(value is None for value in rectangles):
        raise ValueError("screenshot regions cannot contain null")
    return rectangles


def _max_channel_difference(value):
    if type(value) is not int or not 0 <= value <= 255:
        raise ValueError("screenshot maxChannelDifference must be an integer from 0 to 255")
    return value


def _blur_radius(value):
    if type(value) is not int or not 0 <= value <= 2:
        raise ValueError("screenshot blurRadius must be an integer from 0 to 2 physical pixels")
    return value


def load_journal(path, *, source=None, validate_checkpoints=True):
    path = Path(path)
    if source is None:
        source = path.read_bytes()
    document = json.loads(source)
    if not isinstance(document, dict):
        raise JournalFormatError("Journal root must be an object")
    if set(document) - {"mainWindowLogicalSize"} != {"entries"}:
        raise JournalFormatError("Journal fields must be entries with optional mainWindowLogicalSize")
    if "mainWindowLogicalSize" in document:
        size = document["mainWindowLogicalSize"]
        if not isinstance(size, list) or len(size) != 2 or any(
                type(dimension) is not int or not 0 < dimension <= 2**31 - 1 for dimension in size):
            raise JournalFormatError("Journal mainWindowLogicalSize must contain two positive integers")
    entries = document.get("entries")
    if not isinstance(entries, list) or not entries:
        raise JournalFormatError("Journal requires a non-empty entries array")

    previous_time = -1
    operations = []
    for index, entry in enumerate(entries):
        if isinstance(entry, str):
            if not SIGNAL_NAME.fullmatch(entry):
                raise JournalFormatError(f"entries[{index}] requires a #signal name")
            continue
        if not isinstance(entry, dict):
            raise JournalFormatError(f"entries[{index}] must be an operation object or a #signal string")
        if entry.get("kind") == "signal":
            raise JournalFormatError(f"entries[{index}] must use a #signal string instead of a signal object")
        if set(entry) != {"atMs", "kind", "payload"}:
            raise JournalFormatError(f"entries[{index}] fields must be atMs/kind/payload; array order defines sequence")
        if (isinstance(entry["atMs"], bool) or
                not isinstance(entry["atMs"], int) or entry["atMs"] < 0):
            raise JournalFormatError(f"entries[{index}].atMs is invalid")
        if entry["atMs"] < previous_time:
            raise JournalFormatError("Journal entries must be ordered by atMs")
        previous_time = entry["atMs"]
        # The wire entry still requires sequence; the file has only array order.
        entry["sequence"] = len(operations) + 1
        if not isinstance(entry["payload"], dict):
            raise JournalFormatError(f"entries[{index}].payload must be an object")
        payload = entry["payload"]
        if entry["kind"] not in ENTRY_KINDS:
            raise JournalFormatError(
                f"entries[{index}] has unsupported kind {entry['kind']!r}")
        if "uiReady" in payload:
            raise JournalFormatError(f"entries[{index}] must use lifecycle signals for checkpoint readiness")
        if entry["kind"] == "action" and not payload.get("code"):
            raise JournalFormatError(f"entries[{index}] action has no code")
        if not validate_checkpoints:
            operations.append(entry)
            continue
        if entry["kind"] == "capture.db":
            from journalsystem import JournalSystem
            try:
                JournalSystem.normalize_db_id(payload.get("dbInstanceId"))
            except (TypeError, ValueError) as exc:
                raise JournalFormatError(f"entries[{index}] invalid DB capture ID") from exc
        if entry["kind"] == "verify.db":
            db_instance_id = payload.get("dbInstanceId")
            if (not isinstance(db_instance_id, str) or
                    not db_instance_id or
                    (db_instance_id.startswith("-") and
                     not db_instance_id[1:].isdigit()) or
                    (not db_instance_id.startswith("-") and
                     not db_instance_id.isdigit()) or
                    int(db_instance_id) == 0 or
                    str(int(db_instance_id)) != db_instance_id or
                    payload.get("serializationFormat") !=
                    DB_SERIALIZATION_FORMAT or
                    not isinstance(payload.get("expectedSerialized"), str)):
                raise JournalFormatError(
                    f"entries[{index}] DB checkpoint is incomplete")
            try:
                base64.b64decode(
                    payload["expectedSerialized"].encode("ascii"), validate=True)
            except (UnicodeEncodeError, ValueError) as exc:
                raise JournalFormatError(
                    f"entries[{index}] DB checkpoint has invalid serialized data") from exc
        if entry["kind"] == "verify.screenshot":
            tolerance = payload.get("tolerance", 0.99)
            if not isinstance(payload.get("baseline"), str) or not payload["baseline"]:
                raise JournalFormatError(
                    f"entries[{index}] screenshot checkpoint has no baseline")
            if (isinstance(tolerance, bool) or
                    not isinstance(tolerance, (int, float)) or
                    not 0.0 <= tolerance <= 1.0):
                raise JournalFormatError(
                    f"entries[{index}] screenshot tolerance is invalid")
            try:
                _screenshot_regions(payload.get("region"), payload.get("regions"))
                _max_channel_difference(payload.get("maxChannelDifference", 0))
                _blur_radius(payload.get("blurRadius", 0))
            except ValueError as exc:
                raise JournalFormatError(f"entries[{index}] {exc}") from exc
        operations.append(entry)
    if not operations:
        raise JournalFormatError("Journal requires at least one operation")
    document["entries"] = operations
    document["source"] = source
    document["journalPath"] = str(path.resolve())
    document["journalSha256"] = hashlib.sha256(source).hexdigest()
    return document


def write_journal(path, entries, *, main_window_size=None):
    path = Path(path)
    if not entries:
        raise JournalFormatError("Cannot write an empty Journal")
    signal_entries = sum("marker" in entry for entry in entries)
    if signal_entries == len(entries):
        raise JournalFormatError("Recording contains signals but no operation")
    ordered = sorted(entries, key=lambda item: (item["atMs"], item["sequence"]))
    document = {
        "entries": [entry["marker"] if "marker" in entry else
                    {key: entry[key] for key in ("atMs", "kind", "payload")} for entry in ordered],
    }
    if main_window_size is not None:
        document["mainWindowLogicalSize"] = main_window_size
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(
        json.dumps(document, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8")
    os.replace(temporary, path)
    return path


def compare_serialized_data(expected_base64, actual_base64):
    """Compare two opaque DB serializations without inspecting DB fields."""
    try:
        expected = base64.b64decode(expected_base64.encode("ascii"), validate=True)
        actual = base64.b64decode(actual_base64.encode("ascii"), validate=True)
    except (AttributeError, UnicodeEncodeError, ValueError) as exc:
        raise ValueError("DB serialized data is not valid Base64") from exc

    first_difference = next(
        (index for index, pair in enumerate(zip(expected, actual))
         if pair[0] != pair[1]),
        None)
    if first_difference is None and len(expected) != len(actual):
        first_difference = min(len(expected), len(actual))

    details = {
        "equal": expected == actual,
        "expectedSize": len(expected),
        "actualSize": len(actual),
        "expectedSha256": hashlib.sha256(expected).hexdigest(),
        "actualSha256": hashlib.sha256(actual).hexdigest(),
        "firstDifferenceOffset": first_difference,
    }
    return details, expected, actual


def compare_screenshots(expected_path, actual_png, diff_path, *, details=None):
    """Compare every pixel of two equally sized RGBA images exactly."""
    try:
        from PIL import Image, ImageChops
    except ImportError as exc:
        raise RuntimeError(
            "Screenshot validation requires Pillow: python3 -m pip install Pillow") from exc

    from io import BytesIO
    with Image.open(expected_path) as source:
        expected = source.convert("RGBA")
    with Image.open(BytesIO(actual_png), formats=['PNG']) as source:
        source.verify()
    with Image.open(BytesIO(actual_png), formats=['PNG']) as source:
        actual = source.convert("RGBA")
    if details is not None:
        details.update(expectedSize=list(expected.size), actualSize=list(actual.size), differentPixels=None,
                       actualSha256=hashlib.sha256(actual_png).hexdigest())
    if expected.size != actual.size:
        actual.save(diff_path)
        return False, 0.0, f"size mismatch: {expected.size} != {actual.size}"

    total = expected.width * expected.height
    channels = ImageChops.difference(expected, actual).split()
    changed = channels[0]
    for channel in channels[1:]:
        changed = ImageChops.lighter(changed, channel)
    different = total - changed.histogram()[0]
    similarity = (total - different) / total
    if details is not None:
        details.update(differentPixels=different, comparedPixels=total, excludedRegions=[])
    Image.composite(
        Image.new("RGBA", expected.size, (255, 0, 0, 255)),
        expected, changed.point(lambda value: 255 if value else 0)).save(diff_path)
    return different == 0, similarity, "pixel similarity"


class ScreenshotComparisons:
    """Batch-owned workers; only collect() on the caller thread changes results."""

    def __init__(self):
        self._executor = ThreadPoolExecutor(max_workers=2, thread_name_prefix="journal-compare")
        self._jobs = []
        self._summaries = {}
        self._paths = set()
        self._submission_lock = threading.Lock()

    @staticmethod
    def _compare(expected, actual, diff, preparation_error):
        comparison = dict(status="failed", mode="exact", differentPixels=None)
        evidence = [actual]
        try:
            if preparation_error:
                raise ValueError(preparation_error)
            evidence = [expected, actual]
            passed, similarity, reason = compare_screenshots(
                expected, actual.read_bytes(), diff, details=comparison)
            comparison.update(status="passed" if passed else "failed", similarity=similarity)
            evidence.append(diff)
            message = f"Full-image exact comparison: {reason}; differentPixels={comparison['differentPixels']}"
        except Exception as exc:
            message = f"Screenshot comparison failed: {exc}"
        return dict(status=comparison['status'], comparison=comparison, message=message, evidence=evidence,
                    reviewRequired=comparison['status'] == 'failed' and 'similarity' in comparison)

    def prepare(self, journal_path, output, payload, index, actual):
        expected = output / "screenshots" / f"screenshot_{index:03d}_expected.png"
        diff = output / "screenshots" / f"screenshot_{index:03d}_diff.png"
        paths = {path.resolve() for path in (expected, actual, diff)}
        with self._submission_lock:
            if len(paths) != 3 or self._paths.intersection(paths):
                raise ValueError("Screenshot output collides with pending comparison evidence")
            self._paths.update(paths)
        error = None
        try:
            baseline = payload.get("baseline")
            if not isinstance(baseline, str) or not baseline:
                raise ValueError("Screenshot has no approved baseline")
            # Freeze the standard before the next scene starts. Image decoding
            # and all pixel work happen exclusively in the worker.
            baseline_reference = Path(baseline)
            baseline_path = (journal_path.parent / baseline_reference).resolve()
            expected.write_bytes(baseline_path.read_bytes())
        except Exception as exc:
            error = str(exc)
        return expected, diff, error

    def submit(self, output, prepared, actual, result):
        expected, diff, error = prepared
        result.update(status="pending", message="Screenshot comparison queued",
                      comparison=dict(status="pending", mode="exact"), evidence=[actual])
        future = self._executor.submit(self._compare, expected, actual, diff, error)
        with self._submission_lock:
            self._jobs.append((future, result, str(output.resolve())))

    def compare_checkpoint(self, prepared, actual):
        expected, diff, error = prepared
        return self._executor.submit(self._compare, expected, actual, diff, error).result()

    def track(self, summary):
        if any(step.get("status") == "pending" for step in summary["results"]):
            with self._submission_lock:
                self._summaries[str(Path(summary["outputPath"]).resolve())] = summary

    def collect(self, outputs=None):
        """Apply completed comparisons only for outputs whose replay writer has ended."""
        changed = set()
        with self._submission_lock:
            jobs = self._jobs[:]
        for job in jobs:
            future, result, output = job
            if (outputs is not None and output not in outputs) or not future.done():
                continue
            try:
                result.update(future.result())
            except Exception as exc:
                result.update(status="failed", message=f"Screenshot worker failed: {exc}",
                              comparison=dict(status="failed", mode="exact", error=str(exc)))
            with self._submission_lock:
                self._jobs.remove(job)
            changed.add(output)
        for output in changed:
            with self._submission_lock:
                summary = self._summaries.get(output)
            if summary is not None:
                finish_result(summary)
                if not any(step.get("status") == "pending" for step in summary["results"]):
                    with self._submission_lock:
                        self._summaries.pop(output, None)
        return changed

    def close(self):
        """The batch/standalone owner calls this only after replay has ended."""
        self._executor.shutdown(wait=True)
        return self.collect()


def _result_path(value, directory):
    """Persist internal artifacts relative to their result file; keep external references."""
    directory = Path(directory).resolve()
    absolute = (directory / value).resolve()
    try:
        return absolute.relative_to(directory).as_posix()
    except ValueError:
        return str(absolute)


def write_result(path, summary):
    """Only the on-disk copy uses relative paths; live GUI/CLI results are unchanged."""
    path = Path(path)
    saved = copy.deepcopy(summary)
    for key in ("outputPath", "sessionPath", "reportPath", "applicationLogPath", "applicationLiveLogPath"):
        if saved.get(key):
            saved[key] = _result_path(saved[key], path.parent)
    for result in saved.get("results", []):
        result["evidence"] = [_result_path(item, path.parent) for item in result.get("evidence", [])]
    path.write_text(json.dumps(saved, ensure_ascii=False, indent=2, default=str) + "\n", encoding="utf-8")


def write_report(path, summary):
    journal_path, results = summary["journalPath"], summary["results"]
    passed = sum(1 for result in results if result["status"] == "passed")
    failed = sum(1 for result in results if result["status"] == "failed")
    skipped = sum(1 for result in results if result["status"] == "skipped")
    checked = sum(1 for result in results if result["status"] == "passed" and
                  (result["kind"].startswith("verify.") or result.get("comparison", {}).get("status") == "passed"))
    captures = sum(1 for result in results if result["status"] == "passed" and
                   (result["kind"].startswith("capture.") or
                    (result.get("actionCode") == "screenshot.capture" and
                     result.get("comparison", {}).get("status") != "passed")))
    rows = []
    for result in results:
        links = []
        for item in result.get("evidence", []):
            reference = _result_path(item, path.parent)
            external = Path(reference).is_absolute()
            url = Path(reference).as_uri() if external else quote(reference, safe="/")
            label = "external: " + reference if external else reference
            links.append('<a href="{}">{}</a>'.format(
                html.escape(url, quote=True), html.escape(label)))
        evidence = "<br>".join(links)
        rows.append(
            "<tr><td>{}</td><td>{}</td><td>{}</td><td>{}</td><td>{}</td></tr>".format(
                result["index"], html.escape(result["kind"]),
                result["atMs"], html.escape(result["status"]),
                html.escape(result.get("message", "")) +
                ("<br>" + evidence if evidence else "")))
    content = """<!doctype html><meta charset="utf-8">
<title>Journal verification report</title>
<style>body{{font-family:sans-serif;margin:24px}}table{{border-collapse:collapse;width:100%}}
td,th{{border:1px solid #bbb;padding:6px;text-align:left}}.failed{{color:#b00020}}</style>
<h1>Journal verification report</h1>
<p>Execution: {} &nbsp; Acceptance: {}</p><p>{}</p>
<p>Journal: {}</p><p>Steps passed: {} &nbsp; Failed: {} &nbsp; Skipped: {}</p>
<p>Verification checks passed: {} &nbsp; Data captures (not verification): {}</p>
<table><thead><tr><th>#</th><th>Kind</th><th>atMs</th><th>Status</th><th>Result</th></tr></thead>
<tbody>{}</tbody></table>""".format(
        ("completed" if summary.get("nonWaivableFailure") and summary.get("executionStatus") == "completed"
         else "passed" if summary.get("success") else "failed"),
        html.escape(summary.get("acceptance", "not_verified")),
        html.escape("; ".join([summary.get("error", ""), summary.get("nonWaivableFailure", "")] + summary.get("cleanupErrors", [])) +
                    (" Review: " + json.dumps(summary["reviewIssues"], ensure_ascii=False) if summary.get("reviewIssues") else "")),
        html.escape(str(journal_path)), passed, failed, skipped, checked, captures, "".join(rows))
    path.write_text(content, encoding="utf-8")
    return path


def finish_result(summary, *, validate=False):
    """Write one authoritative result after the owning workflow has finished."""
    output = Path(summary["outputPath"])
    results = summary["results"]
    success = (bool(results) and not summary.get("error") and
               summary.get("nativeStatus") not in ("failed", "cancelled") and
               not summary.get("cleanupErrors") and
               len(results) == summary.get("totalEntries", len(results)) and
               not any(item["status"] == "not_run" or
                       (item["status"] == "failed" and not item.get("reviewRequired")) for item in results))
    validations = [item for item in results if item["kind"].startswith("verify.") or
                   item.get("comparison", {}).get("status") in ("pending", "passed", "failed")]
    pending = any(item["status"] == "pending" for item in results)
    disabled = any(item.get("comparison", {}).get("status") == "skipped" for item in results)
    comparisons_passed = bool(validations) and all(item["status"] == "passed" for item in validations)
    replay_passed = (validate and not validations and summary.get("nativeStatus") == "passed" and
                     all(item["status"] == "passed" and item["kind"] != "capture.db" for item in results))
    # A completed human-controlled run is useful diagnostic evidence, but is
    # never a reviewable mismatch and cannot pass strict acceptance.
    summary["success"] = bool(success and not summary.get("nonWaivableFailure"))
    summary["executionStatus"] = "completed" if success else "failed"
    summary["reviewRequired"] = not summary.get("nonWaivableFailure") and bool(summary.get("reviewIssues") or any(item.get("reviewRequired") for item in results))
    summary["acceptance"] = ("failed" if not summary["success"] else "pending" if pending else
                             "needs_review" if summary["reviewRequired"] else "passed"
                             if not disabled and (comparisons_passed or replay_passed)
                             else "not_verified")
    summary["completedEntries"] = len(results)
    summary["validationEntries"] = len(validations)
    summary["sessionPath"] = str(output)
    summary["reportPath"] = str(output / "verification_report.html")
    write_report(Path(summary["reportPath"]), summary)
    write_result(output / "execution_result.json", summary)
    return summary


class JournalRunner:
    """Owns Journal files, fixed-time replay, validation and reports."""

    def __init__(self, client, *, comparisons=None):
        self.client = client
        self.comparisons = comparisons
        self.session_path = None
        self._checkpoints = []
        self.recording = False
        self._recording_id = None
        self._recording_window_size = None
        self._pending_recording = None
        self._step_state = None
        self._step_path = None

    @property
    def has_pending_save(self):
        return self._pending_recording is not None

    def reconnect(self, client):
        """Keep local checkpoints and only reattach to the same live recording."""
        status = client.recording_status()
        if self.recording:
            if (not status.get("recording") or
                    status.get("recordingId") != self._recording_id):
                raise RuntimeError(
                    "应用中的录制已结束或已更换；本地会话和检查点仍保留，不能接入另一场录制")
        elif status.get("recording"):
            raise RuntimeError("应用正在录制，请使用发起录制的 GUI 窗口重新连接")
        self.client = client

    def start_recording(self, record_mouse_moves=True, *, recordings=None):
        if self.recording:
            raise RuntimeError("A Journal recording is already active")
        if self.has_pending_save:
            raise RuntimeError("Save the pending recording before starting another")
        if recordings is None:
            recordings = self.client.paths()["recordings"]
        session_path = Path(recordings) / (
            f"session_{datetime.now().strftime('%Y%m%d_%H%M%S_%f')[:-3]}")
        # Prepare local storage before asking the application to record.
        (session_path / "events").mkdir(parents=True, exist_ok=False)
        (session_path / "screenshots").mkdir()
        result = self.client.start_recording(record_mouse_moves)
        self.session_path = session_path
        self._recording_id = result["recordingId"]
        self._recording_window_size = result.get("mainWindowLogicalSize")
        self._checkpoints = []
        self.recording = True
        return self.session_path

    def record_db(self, db_instance_id, label=""):
        if not self.recording:
            raise RuntimeError("Start recording before adding a DB checkpoint")
        result = self.client.serialize_db(db_instance_id)
        if result.get("serializationFormat") != DB_SERIALIZATION_FORMAT:
            raise RuntimeError(
                "Application returned an unsupported DB serialization format")
        serialized = result.get("serialized")
        compare_serialized_data(serialized, serialized)
        entry = self.client.entry(
            "verify.db",
            {
                "dbInstanceId": self.client.normalize_db_id(db_instance_id),
                "label": label,
                "serializationFormat": DB_SERIALIZATION_FORMAT,
                "expectedSerialized": serialized,
            },
            result["atMs"], result["sequence"])
        self._checkpoints.append(entry)
        return entry

    def record_screenshot(self, label, tolerance=1.0):
        if not self.recording or self.session_path is None:
            raise RuntimeError("Start recording before adding a screenshot checkpoint")
        result = self.client.capture_screenshot()
        safe_label = "".join(character if character.isalnum() or character in "._-"
                             else "_" for character in label).strip("._") or "checkpoint"
        filename = f"baseline_{int(result['sequence']):03d}_{safe_label}.png"
        path = self.session_path / "screenshots" / filename
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(result["png"])
        entry = self.client.entry(
            "verify.screenshot",
            {"label": label, "baseline": f"../screenshots/{filename}",
             "tolerance": float(tolerance)},
            result["atMs"], result["sequence"])
        self._checkpoints.append(entry)
        return entry

    def invoke_action(self, code, params=None):
        return self.client.invoke_action(code, params)

    def stop_recording(self, metadata=None):
        if self.has_pending_save:
            return self._save_pending_recording()
        if not self.recording:
            raise RuntimeError("No Journal recording is active")
        session_path = self.session_path
        if session_path is None:
            raise RuntimeError("Recording session path is unavailable")
        result = self.client.stop_recording()
        if result.get("windowGeometryError"):
            self.recording = False
            self._recording_id = None
            self._recording_window_size = None
            raise JournalFormatError(result["windowGeometryError"])
        entries = list(result["entries"]) + self._checkpoints
        if not any("marker" not in entry for entry in entries):
            self.recording = False
            self._recording_id = None
            self._recording_window_size = None
            raise JournalFormatError("Recording contains no operation to save")
        session_metadata = copy.deepcopy(metadata or {})
        self._pending_recording = {
            "path": session_path,
            "entries": copy.deepcopy(entries),
            "metadata": session_metadata,
            "main_window_size": self._recording_window_size,
        }
        self.recording = False
        self._recording_window_size = None
        return self._save_pending_recording()

    def _save_pending_recording(self):
        pending = self._pending_recording
        journal_path = write_journal(
            pending["path"] / JOURNAL_PATH,
            pending["entries"], main_window_size=pending["main_window_size"])
        JournalSessionRepository().save_metadata(pending["path"], pending["metadata"])
        # Clear only after both the Journal and its session metadata were saved.
        self._pending_recording = None
        self._checkpoints = []
        self._recording_id = None
        return journal_path

    def _new_output(self, output_dir=None):
        paths = self.client.paths() if output_dir is None else {}
        return JournalSessionRepository(playbacks=paths.get("playbacks")).create_playback(output_dir)

    def _script_context(self, document, output, validate, *, capture_signals=False):
        journal_path = Path(document["journalPath"])
        return {
            "document": document,
            "summary": {"journalPath": str(journal_path),
                        "journalSha256": document["journalSha256"],
                        "totalEntries": len(document["entries"]),
                        "outputPath": str(output), "results": []},
            "evidence": ReplayEvidence(journal_path, output, validate, self.comparisons,
                                       compare_serialized_data, capture_signals=capture_signals),
        }

    @staticmethod
    def _retain_control_evidence(summary, status):
        # Native status owns disqualification; retain irreversible evidence even
        # if the next poll or cleanup cannot contact the owning process.
        for key in ("nonWaivableFailure", "humanIntervened", "controlWindowError", "cancellationSource"):
            if status.get(key):
                summary[key] = status[key]
        for key in ("controlWindowRegistered", "reviewIssues"):
            if key in status:
                summary[key] = status[key]

    def _submit_script(self, state, validate, manual=False, capture_signals=False):
        document = state["document"]
        state["evidence"].prepare(document["entries"])
        output = Path(state["summary"]["outputPath"])
        source = runtime_document(document["source"], output, capture_signals=capture_signals)
        parameters = {
            "document": source, "validate": validate, "manual": manual,
            "sourceDirectory": str(Path(document["journalPath"]).parent),
        }
        if capture_signals:
            parameters["captureSignals"] = True
            state["summary"]["scriptStartCount"] = 1
        initial = self.client.request("journal.script.start", parameters, timeout=10)
        self._retain_control_evidence(state["summary"], initial)
        return initial

    def _await_script(self, state, progress=None, cancel_event=None, deadline=None):
        entries = state["document"]["entries"]
        summary = state["summary"]
        results = summary["results"]
        waiting_group = None
        cancel_deadline = None
        controlled_pause_ms = 0
        while True:
            cancelled = cancel_event is not None and cancel_event.is_set()
            if cancelled:
                if cancel_deadline is None:
                    cancel_deadline = time.monotonic() + 10
                if time.monotonic() >= cancel_deadline:
                    raise TimeoutError("Journal cancellation boundary timed out")
            query_started = time.monotonic()
            remaining = (deadline + controlled_pause_ms / 1000 - query_started
                         if not cancelled and deadline is not None else
                         cancel_deadline - time.monotonic() if cancelled else 10)
            method = "journal.script.cancel" if cancelled else "journal.script.status"
            # One bounded edge query even if the last known deadline expired:
            # a complete short pause may have happened between status polls.
            # The query budget is transport grace only, never replay time.
            edge = remaining < 10
            status = self.client.request(method, {"after": len(results)},
                                         timeout=min(10, max(0.25, remaining + 0.25)),
                                         **({"cancel_event": threading.Event()} if edge else {}))
            controlled_pause_ms = max(controlled_pause_ms, status.get("controlPausedMs", 0))
            waiting_group = status.get("waitingSignalGroup")
            self._retain_control_evidence(summary, status)
            # When the native clock is frozen, sample at the request start:
            # the response's cumulative pause already includes in-flight time
            # on the native side, but not the reply transport latency.
            observed_at = query_started if status.get("controlPaused") else time.monotonic()
            if not cancelled and deadline is not None and observed_at >= deadline + controlled_pause_ms / 1000:
                if waiting_group is not None:
                    summary["waitingSignalGroup"] = waiting_group
                raise TimeoutError("Journal replay timed out")
            if "actualWindow" in status:
                summary["actualWindow"] = status["actualWindow"]
            for native in status["results"]:
                index = native["index"]
                if index != len(results) + 1 or index > len(entries):
                    raise RuntimeError("Invalid native Journal result position")
                entry = entries[index - 1]
                results.append(state["evidence"].process(entry, native))
                if progress:
                    progress(index, len(entries), entry)
            phase = status["status"]
            if phase == "verifying":
                check = results[-1]
                # A cancellation requested during dispatch must still provide
                # the independent checkpoint verdict before stopping. If the
                # caller cancelled while we compared, install its native stop
                # request first so continuing cannot dispatch the next step.
                if not cancelled and cancel_event is not None and cancel_event.is_set():
                    stopping = self.client.request("journal.script.cancel", {"after": len(results)}, timeout=10)
                    self._retain_control_evidence(summary, stopping)
                    if stopping["status"] != "verifying":
                        continue
                continued = self.client.request("journal.script.continue", {
                    "after": len(results), "index": check["index"], "verified": check["status"] == "passed",
                    **({"verdict": "mismatch"} if check.get("reviewRequired") else {}),
                }, timeout=10)
                self._retain_control_evidence(summary, continued)
            elif phase in {"passed", "failed", "cancelled", "paused"}:
                summary["nativeStatus"] = phase
                if "error" in status:
                    summary.setdefault("error", status["error"])
                if "signalGroups" in status:
                    summary["signalGroups"] = status["signalGroups"]
                if "capturedSignalGroups" in status:
                    summary["capturedSignalGroups"] = status["capturedSignalGroups"]
                return phase
            elif phase != "running":
                raise RuntimeError(f"Unknown native Journal status {phase!r}")

            if cancel_event is None or cancelled:
                time.sleep(0.05)
            else:
                cancel_event.wait(0.05)

    def run(self, document, output_dir, progress=None, validate=True, cancel_event=None,
            *, capture_signals=False, timeout=None):
        """Submit one Journal document; the application owns its dispatch."""
        validate = validate and not capture_signals
        owned_comparisons = self.comparisons is None
        if owned_comparisons:
            self.comparisons = ScreenshotComparisons()
        state = self._script_context(document, Path(output_dir), validate, capture_signals=capture_signals)
        submitted = False
        try:
            if cancel_event is not None and cancel_event.is_set():
                raise InterruptedError("Replay cancelled by caller")
            deadline = time.monotonic() + timeout if timeout is not None else None
            self._submit_script(state, validate, capture_signals=capture_signals)
            submitted = True
            self._await_script(state, progress, cancel_event, deadline)
            submitted = False
        except Exception as exc:
            state["summary"]["error"] = str(exc)
        finally:
            if submitted:
                try:
                    stop = threading.Event()
                    stop.set()
                    self._await_script(state, cancel_event=stop)
                except Exception as exc:
                    summary = state["summary"]
                    summary.setdefault("cleanupErrors", []).append(str(exc))
                    if isinstance(exc, ConnectionError):
                        summary["scriptCancelConnectionError"] = str(exc)
            if owned_comparisons:
                self.comparisons.close()
                self.comparisons = None
        return state["summary"]

    def play(self, journal_path, validate=True, progress=None, *, output_dir=None):
        self.cancel_steps()
        document = load_journal(journal_path)
        output = self._new_output(output_dir)
        summary = {
            "journalPath": document["journalPath"],
            "journalSha256": document["journalSha256"],
            "totalEntries": len(document["entries"]),
            "outputPath": str(output), "results": [],
        }
        try:
            summary = self.run(document, output, progress, validate)
        except Exception as exc:
            summary["error"] = str(exc)
        return finish_result(summary, validate=validate)

    def begin_steps(self, journal_path, validate=True):
        self.cancel_steps()
        document = load_journal(journal_path)
        output = self._new_output()
        owned_comparisons = self.comparisons is None
        if owned_comparisons:
            self.comparisons = ScreenshotComparisons()
        state = self._script_context(document, output, validate)
        state["ownedComparisons"] = owned_comparisons
        try:
            initial = self._submit_script(state, validate, manual=True)
            if initial.get("status") != "paused":
                raise RuntimeError(initial.get("error", "Journal did not start single-step replay"))
            if "actualWindow" in initial:
                state["summary"]["actualWindow"] = initial["actualWindow"]
        except Exception as exc:
            state["summary"]["error"] = str(exc)
            self._finish_steps(state, end_replay=False)
            raise
        self._step_state = state
        self._step_path = Path(document["journalPath"])
        return document

    def step_journal(self, journal_path, validate=True):
        resolved = Path(journal_path).resolve()
        if self._step_state is None or resolved != self._step_path:
            self.begin_steps(resolved, validate)
        return self.step()

    def step(self):
        if self._step_state is None:
            raise RuntimeError("No step replay is active")
        state = self._step_state
        results = state["summary"]["results"]
        previous = len(results)
        try:
            continued = self.client.request("journal.script.continue", {"after": previous}, timeout=10)
            self._retain_control_evidence(state["summary"], continued)
            complete = self._await_script(state) != "paused"
        except Exception as exc:
            state["summary"]["error"] = str(exc)
            return {"entry": None, "complete": True, "position": len(results),
                    "total": state["summary"]["totalEntries"], "summary": self.cancel_steps()}
        response = {"entry": results[-1] if len(results) > previous else None,
                    "complete": complete, "position": len(results),
                    "total": state["summary"]["totalEntries"]}
        if complete:
            response["summary"] = self._finish_steps(state)
        return response

    def _finish_steps(self, state, *, end_replay=True):
        if end_replay:
            try:
                self.client.end_replay()
            except Exception as exc:
                state["summary"].setdefault("cleanupErrors", []).append(str(exc))
        self._step_state = None
        self._step_path = None
        if state["ownedComparisons"]:
            self.comparisons.close()
            self.comparisons = None
        return finish_result(state["summary"])

    def cancel_steps(self):
        if self._step_state is None:
            return None
        state = self._step_state
        state["summary"].setdefault("error", "Step replay cancelled before completion")
        try:
            stop = threading.Event()
            stop.set()
            self._await_script(state, cancel_event=stop)
        except Exception as exc:
            state["summary"].setdefault("cleanupErrors", []).append(str(exc))
        return self._finish_steps(state)


def main():
    from journal_execution_session import JournalExecutionSession
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    from acceptance_configuration import configuration_environment
    from output_scope import WorkScope, absolute_directory, output_root, project_root, recover_output
    from run_acceptance import regression_environment
    parser = argparse.ArgumentParser(description="Run a Journal through the shared execution session")
    parser.add_argument("--run", required=True, type=Path, help="Replay a .gpjournal file")
    parser.add_argument("--app", type=Path, required=True, help="Launch this executable as a dedicated test instance")
    parser.add_argument("--port", type=int, default=0, help="Local port for this test instance (default: an available port)")
    parser.add_argument("--output", type=Path, help="New result directory (must not exist)")
    parser.add_argument("--keep-app", action="store_true", help="Keep this session's app open after testing")
    parser.add_argument("--background", action="store_true",
                        help="Launch an isolated app with the formal regression environment")
    args = parser.parse_args()
    if args.background and args.keep_app:
        parser.error("--background cannot be used with --keep-app")
    if args.run.suffix.lower() != '.gpjournal':
        parser.error('--run requires a .gpjournal file')
    scenario_directory = (args.run.parent.parent
                          if args.run.parts[-2:] == Path(JOURNAL_PATH).parts else None)
    scope = None
    try:
        root = output_root(project_root(Path(__file__).resolve().parents[2]))
        identifier = 'session_' + datetime.now().strftime('%Y%m%d_%H%M%S_') + uuid.uuid4().hex[:8]
        output = absolute_directory(args.output.absolute() if args.output else root / 'regression' / identifier)
        overrides = None
        if not args.keep_app:
            recover_output(root)
            scope = WorkScope(root, identifier)
            temporary = scope.begin(owner='local Journal replay')
            config = temporary / 'config'
            config.mkdir()
            overrides = configuration_environment(config, regression_environment() if args.background else None)
        result = JournalExecutionSession().run(
            args.run, application=args.app, port=args.port,
            output_dir=output, keep_app=args.keep_app, environment_overrides=overrides,
            scenario_directory=scenario_directory)
        if scope and not result.get('applicationKeptOpen') and not result.get('cleanupErrors'):
            scope.transfer('executing', 'finished', released=True, result=str(output))
            receipt = scope.reclaim()
            if receipt['phase'] != 'reclaimed':
                raise RuntimeError(receipt['cleanup_blocked']['reason'])
        print(json.dumps(result, ensure_ascii=False, indent=2, default=str))
        return 0 if result["acceptance"] in ("passed", "needs_review") else (1 if not result["success"] else 2)
    except Exception as exc:
        print(json.dumps({"success": False, "error": str(exc)}, ensure_ascii=False))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
