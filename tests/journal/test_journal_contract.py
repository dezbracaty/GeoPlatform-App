"""Contract checks for authored Journals and formal verification."""
import base64
import hashlib
from io import BytesIO, StringIO
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from unittest.mock import MagicMock, Mock, patch

TOOLS = Path(__file__).resolve().parents[2] / "tools"
sys.path[:0] = [str(TOOLS), str(TOOLS / "journal")]

from acceptance import ContractError, resolve_shared_baselines
from journal_rerecord import capture_document, with_signals, write_candidate
from journal_runner import (
    JournalFormatError, JournalRunner, compare_screenshots, finish_result,
    load_journal, write_journal,
)
from journal_server import REGRESSION_SKIP_RETURN_CODE, run_regression
from journal_workbench import JournalWorkbench, WorkbenchError
from journalsystem import JournalSystem
from run_acceptance import main as run_acceptance


def setUpModule():
    global Image
    from PIL import Image


def native_result(kind="action", index=1, at_ms=0, **fields):
    return dict({"index": index, "atMs": at_ms, "kind": kind, "status": "passed"}, **fields)


def script_reply(status, *results, error=None):
    reply = {"status": status, "results": list(results)}
    if error is not None:
        reply["error"] = error
    return reply


def screenshot_result(png, index=1):
    return native_result("verify.screenshot", index, data={"pngBase64": base64.b64encode(png).decode("ascii")})



class DocumentReplayTransportCheck(unittest.TestCase):
    def test_db_mismatch_continues_but_later_native_error_wins(self):
        import base64
        from journal_runner import DB_SERIALIZATION_FORMAT, finish_result
        for hard_failure in (False, True):
            with self.subTest(hard_failure=hard_failure), tempfile.TemporaryDirectory() as temporary:
                output = Path(temporary)
                (output / 'reports').mkdir()
                path = write_journal(output / 'Journal.gpjournal', [
                    JournalSystem.entry('verify.db', dict(dbInstanceId='42', serializationFormat=DB_SERIALIZATION_FORMAT,
                        expectedSerialized=base64.b64encode(b'expected').decode()), sequence=1),
                    JournalSystem.entry('action', dict(code='following.input'), sequence=2)])
                client = Mock()
                client.request.side_effect = [dict(status='running'),
                    dict(status='verifying', results=[dict(index=1, kind='verify.db', atMs=0, status='passed',
                        data=dict(serializationFormat=DB_SERIALIZATION_FORMAT, serialized=base64.b64encode(b'actual').decode()))]),
                    dict(status='running'),
                    dict(status='failed' if hard_failure else 'passed',
                        **(dict(error='input cannot execute') if hard_failure else {}),
                        results=[dict(index=2, kind='action', atMs=0, status='failed' if hard_failure else 'passed')])]
                result = JournalRunner(client).run(load_journal(path), output)
                finish_result(result)
                self.assertEqual(client.request.call_args_list[2].args[1]['verdict'], 'mismatch')
                self.assertEqual(result['completedEntries'], 2)
                self.assertEqual(result['acceptance'], 'failed' if hard_failure else 'needs_review')
                self.assertEqual((output / 'reports/db_001_actual.bin').read_bytes(), b'actual')
                self.assertEqual((output / 'reports/db_001_expected.bin').read_bytes(), b'expected')

    def test_complete_v2_and_v3_documents_are_submitted_once(self):
        for version in (2, 3):
            with self.subTest(version=version), tempfile.TemporaryDirectory() as temporary:
                output = Path(temporary)
                inputs = [JournalSystem.entry("action", {"code": "pilot.operation"}, sequence=2)]
                if version == 3:
                    inputs.append({"atMs": 0, "sequence": 1, "marker": "#pilot.expected"})
                path = write_journal(output / "Journal.gpjournal", inputs)
                client = Mock()
                native = {"status": "passed", "results": [
                    {"index": 1, "kind": "action", "atMs": 0, "status": "passed"}]}
                client.request.side_effect = [{"status": "running"}, native]
                result = JournalRunner(client).run(load_journal(path), output)
                self.assertEqual(result["results"][0]["status"], "passed")
                start, status = client.request.call_args_list
                self.assertEqual(start.args[0], "journal.script.start")
                submitted = json.loads(start.args[1]["document"])
                self.assertEqual(submitted, json.loads(path.read_text()))
                self.assertEqual(submitted["formatVersion"], version)
                if version == 3:
                    self.assertEqual(submitted["entries"][0], "#pilot.expected")
                self.assertEqual(status.args, ("journal.script.status", {"after": 0}))
                client.execute_entry.assert_not_called()

    def test_native_failure_and_groups_are_preserved_without_any_dispatch(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            path = write_journal(output / "Journal.gpjournal", [
                {"atMs": 0, "sequence": 1, "marker": "#fixture.whatever"},
                JournalSystem.entry("action", {"code": "must.not.run"}, sequence=2)])
            observation = [{"unexpected": {"#fixture.extra": 1}, "observed": ["#fixture.extra"]}]
            client = Mock()
            client.request.side_effect = [
                {"status": "running"},
                {"status": "failed", "results": [], "error": "Native signal group has unexpected signals",
                 "signalGroups": observation}]
            result = JournalRunner(client).run(load_journal(path), output)
            self.assertEqual(result["error"], "Native signal group has unexpected signals")
            self.assertEqual(result["signalGroups"], observation)
            self.assertEqual(result["results"], [])
            self.assertEqual(client.request.call_count, 2)
            client.execute_entry.assert_not_called()

    def test_only_valid_string_marks_are_accepted_in_v3(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "Journal.gpjournal"
            action = {"kind": "action", "atMs": 0, "payload": {"code": "expected.operation"}}
            wrapped = {"kind": "signal", "atMs": 0, "payload": {"name": "#fixture"}}
            for version, marker, error in [
                (2, "#fixture", "requires formatVersion 3"),
                (3, wrapped, "instead of a signal object"),
                (3, 42, "operation object or a #signal string"),
                (3, "#bad name", "and a #signal name"),
            ]:
                with self.subTest(version=version, marker=marker):
                    path.write_text(json.dumps({"formatVersion": version, "entries": [marker, action]}))
                    with self.assertRaisesRegex(JournalFormatError, error):
                        load_journal(path)

    def test_markers_do_not_change_checkpoint_number_or_candidate_filename(self):
        from journal_replay_evidence import runtime_document
        sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
        from acceptance import materialize_journal
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            authored = root / "Journal.gpjournal"
            operations = [
                "#fixture.ready",
                {"kind": "action", "atMs": 100, "payload": {"code": "example"}},
                "#fixture.completed", "#fixture.completed",
                {"kind": "verify.screenshot", "atMs": 110, "payload": {"baseline": "baseline.png"}},
                "#fixture.finished",
            ]
            authored.write_text(json.dumps({"formatVersion": 3, "entries": operations}))
            loaded = load_journal(authored)
            self.assertEqual([entry["sequence"] for entry in loaded["entries"]], [1, 2])
            case = {"journal": authored, "metadata": {}}
            path, _ = materialize_journal(case, root / "case", None, capture_candidates=True)
            materialized = json.loads(runtime_document(path.read_bytes(), root / "case"))["entries"]
            self.assertEqual([item for item in materialized if isinstance(item, str)],
                             [item for item in operations if isinstance(item, str)])
            self.assertEqual(materialized[4]["payload"]["params"]["filepath"],
                             str((root / "case/candidates/screenshot_002.png").resolve()))


class AuthoredJournalCheck(unittest.TestCase):
    def test_equal_times_keep_array_order_and_backward_time_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'Journal.gpjournal'
            first = {'atMs': 20, 'kind': 'action', 'payload': {'code': 'first'}}
            second = {'atMs': 20, 'kind': 'action', 'payload': {'code': 'second'}}
            authored = {'formatVersion': 3, 'entries': [first, '#ready', second]}
            path.write_text(json.dumps(authored), encoding='utf-8')
            operations = load_journal(path)['entries']
            self.assertEqual([(item['sequence'], item['atMs'], item['payload']['code']) for item in operations],
                             [(1, 20, 'first'), (2, 20, 'second')])
            second['atMs'] = 19
            path.write_text(json.dumps(authored), encoding='utf-8')
            with self.assertRaises(JournalFormatError):
                load_journal(path)

    def test_rerecord_keeps_operation_times_order_and_literal_data(self):
        operations = [
            {"atMs": 100, "kind": "action", "payload": {"code": "example", "params": {"text": "#literal"}}},
            {"atMs": 250, "kind": "verify.screenshot", "payload": {"baselineId": "open.png"}},
            {"atMs": 250, "kind": "action", "payload": {"code": "next"}},
        ]
        old_entries = ["#old", operations[0], "# free-form marker",
                       dict(operations[1], payload=dict(operations[1]["payload"], uiReady={"timeoutMs": 6500})),
                       "##old", operations[2], "#old.tail"]
        groups = [{"group": index, "observed": names} for index, names in enumerate(
            (["#main.ready"], [], ["#popup.opened"], ["#popup.closed"]))]
        expected = ["#main.ready", operations[0], operations[1], "#popup.opened", operations[2], "#popup.closed"]
        with tempfile.TemporaryDirectory() as temporary:
            candidate = Path(temporary) / "Journal.gpjournal"
            for version in (2, 3):
                with self.subTest(version=version):
                    capture = capture_document(json.dumps({"formatVersion": version, "entries": old_entries}))
                    self.assertEqual(capture, {"formatVersion": 2, "entries": operations})
                    write_candidate(candidate, with_signals(capture["entries"], groups))
                    self.assertEqual(json.loads(candidate.read_bytes()), {"formatVersion": 3, "entries": expected})
                    self.assertEqual(len(load_journal(candidate, validate_checkpoints=False)["entries"]), 3)
                    with self.assertRaises(JournalFormatError):
                        load_journal(candidate)

    def test_checkpoints_use_lifecycle_signals(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'Journal.gpjournal'
            checkpoint = {'atMs': 0, 'kind': 'verify.screenshot', 'payload': {'baseline': 'baseline.png'}}
            document = {'formatVersion': 3, 'entries': ['#example.notification.closed', checkpoint]}
            path.write_text(json.dumps(document))
            load_journal(path)

            checkpoint['payload']['uiReady'] = {'timeoutMs': 100, 'targets': [{'target': 'overlay', 'state': 'hidden'}]}
            path.write_text(json.dumps(document))
            with self.assertRaisesRegex(JournalFormatError, 'must use lifecycle signals'):
                load_journal(path)


def checkpoint_replies(png, passes, *, capture_follows=False):
    replies = [script_reply("running"), script_reply("verifying", screenshot_result(png))]
    if not passes:
        return [*replies, script_reply("failed"),
                script_reply("failed", error="Journal checkpoint 1 failed independent verification")]
    if capture_follows:
        replies.extend([script_reply("running"), script_reply("verifying", native_result(index=2))])
    return [*replies, script_reply("running"), script_reply("passed")]


class ScreenshotRegionTest(unittest.TestCase):
    def test_formal_capture_and_checkpoint_exclude_only_fps(self):
        for dpr in (1, 2):
            for outside in (False, True):
                with self.subTest(dpr=dpr, outside=outside), tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    baseline = root / 'expected.png'
                    expected = Image.new('RGBA', (1382 * dpr, 954 * dpr), 'white')
                    expected.save(baseline)
                    original = baseline.read_bytes()
                    actual = expected.copy()
                    actual.putpixel((1300 * dpr, 90 * dpr), (0, 0, 0, 255))
                    if outside:
                        # A single level at the immediate left of the FPS
                        # exclusion still fails the whole screenshot.
                        actual.putpixel((1260 * dpr - 1, 90 * dpr), (254, 255, 255, 255))
                    data = BytesIO(); actual.save(data, format='PNG'); png = data.getvalue()

                    journal = root / 'Journal.gpjournal'
                    journal.write_text(json.dumps(dict(formatVersion=2, entries=[
                        dict(atMs=0, kind='verify.screenshot', payload=dict(baseline='expected.png')),
                        dict(atMs=0, kind='action', payload=dict(code='screenshot.capture',
                             params=dict(filepath='captured.png'), baseline='expected.png')),
                    ])))
                    output = root / 'result'; (output / 'screenshots').mkdir(parents=True)
                    if not outside:
                        (output / 'captured.png').write_bytes(png)
                    client = Mock()
                    client.request.side_effect = checkpoint_replies(png, not outside, capture_follows=True)
                    result = finish_result(JournalRunner(client).run(load_journal(journal), output))
                    self.assertEqual([call.args[1]["verified"] for call in client.request.call_args_list
                                      if call.args[0] == "journal.script.continue"],
                                     [True, True] if not outside else [False])
                    self.assertEqual(result['acceptance'], 'failed' if outside else 'passed')
                    for step in result['results']:
                        comparison = step['comparison']
                        self.assertEqual(comparison['differentPixels'], int(outside))
                        self.assertEqual(comparison['excludedRegions'], [dict(reason='fps',
                            rectangle=[1260*dpr, (78 if sys.platform == 'win32' else 72)*dpr,
                                       110*dpr, 36*dpr])])
                        self.assertEqual(comparison['comparedPixels'],
                                         (1382*954 - 110*36) * dpr*dpr)
                        self.assertEqual(Path(step['evidence'][0]).read_bytes(), original)
                        self.assertEqual(Path(step['evidence'][1]).read_bytes(), png)
                    self.assertEqual(baseline.read_bytes(), original)

    def test_windows_fps_shadow_uses_native_offset_without_growing_exclusion(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            baseline = root / 'expected.png'
            Image.new('RGBA', (1382, 954), 'white').save(baseline)
            for platform, point, expected_pass in [
                    ('win32', (1279, 109), True),  # observed Windows lower button edge
                    ('darwin', (1279, 109), False),
                    ('win32', (1279, 74), False),  # no longer inside the moved footprint
                    ('darwin', (1279, 74), True),
                    ('win32', (1279, 114), False),
                    ('win32', (1370, 100), False),
                    ('win32', (1259, 100), False)]:
                with self.subTest(platform=platform, point=point), patch('journal_runner.sys.platform', platform):
                    actual = Image.new('RGBA', (1382, 954), 'white')
                    actual.putpixel(point, (254, 255, 255, 255))
                    data = BytesIO(); actual.save(data, format='PNG'); details = {}
                    result = compare_screenshots(baseline, data.getvalue(), 1.0,
                        root / 'diff.png', exclude_fps=True, details=details)
                    self.assertEqual(result[0], expected_pass)
                    self.assertEqual(details['comparedPixels'], 1382*954 - 110*36)

    def test_fps_exclusion_never_hides_size_mismatch_or_other_windows(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); baseline = root / 'expected.png'
            Image.new('RGBA', (1382, 954), 'white').save(baseline)
            data = BytesIO(); Image.new('RGBA', (1383, 954), 'white').save(data, format='PNG')
            self.assertFalse(compare_screenshots(baseline, data.getvalue(), 1.0,
                root/'size.png', exclude_fps=True)[0])
            Image.new('RGBA', (1400, 1000), 'white').save(baseline)
            actual = Image.open(baseline).convert('RGBA')
            actual.putpixel((1300, 90), (254, 255, 255, 255))
            data = BytesIO(); actual.save(data, format='PNG'); details = {}
            self.assertFalse(compare_screenshots(baseline, data.getvalue(), 1.0,
                root/'other.png', exclude_fps=True, details=details)[0])
            self.assertEqual(details['excludedRegions'], [])

    def test_report_keeps_expected_pixels_when_source_baseline_changes(self):
        for matches in (True, False):
            with self.subTest(matches=matches), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                baseline = root / "baseline.png"
                Image.new("RGBA", (12, 10), "white").save(baseline)
                original = baseline.read_bytes()
                changed = BytesIO()
                Image.new("RGBA", (12, 10), "black").save(changed, format="PNG")

                def replies():
                    frames = checkpoint_replies(original if matches else changed.getvalue(), matches)
                    yield frames[0]
                    # The source baseline changes after native start.
                    baseline.write_bytes(changed.getvalue())
                    yield from frames[1:]

                journal = root / "Journal.gpjournal"
                journal.write_text(json.dumps(dict(formatVersion=2, entries=[dict(
                    atMs=0, kind="verify.screenshot",
                    payload=dict(baseline="baseline.png", tolerance=1.0,
                                 region=[1, 1, 4, 3]))])), encoding="utf-8")
                output = root / "result"
                (output / "screenshots").mkdir(parents=True)
                client = Mock()
                client.request.side_effect = replies()
                result = finish_result(JournalRunner(client).run(load_journal(journal), output))
                self.assertEqual(result["acceptance"], "passed" if matches else "failed")
                expected = output / "screenshots/screenshot_001_expected.png"
                self.assertEqual(expected.read_bytes(), original)
                self.assertNotEqual(expected.read_bytes(), baseline.read_bytes())
                self.assertEqual(result["results"][0]["evidence"][0], expected)
                self.assertIn("screenshot_001_expected.png",
                              (output / "verification_report.html").read_text(encoding="utf-8"))

    def test_only_explicit_region_excludes_unrelated_pixels(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            expected = Image.new("RGBA", (12, 10), "white")
            expected.save(root / "expected.png")
            actual = expected.copy()
            actual.putpixel((11, 9), (255, 0, 0, 255))
            data = BytesIO()
            actual.save(data, format="PNG")
            self.assertFalse(compare_screenshots(
                root / "expected.png", data.getvalue(), 1.0, root / "whole.png")[0])
            self.assertTrue(compare_screenshots(
                root / "expected.png", data.getvalue(), 1.0, root / "region.png",
                region=[1, 1, 4, 3])[0])
            with Image.open(root / "region.png") as region:
                self.assertEqual(region.size, (12, 10))
            # A wrong pixel in the selected area must still fail, even by one level.
            actual.putpixel((2, 2), (254, 255, 255, 255))
            data = BytesIO()
            actual.save(data, format="PNG")
            passed, similarity, reason = compare_screenshots(
                root / "expected.png", data.getvalue(), 1.0, root / "wrong.png",
                region=[1, 1, 4, 3])
            self.assertFalse(passed)
            self.assertAlmostEqual(similarity, 11 / 12)
            self.assertIn("[1, 1, 4, 3]", reason)
            self.assertEqual(Image.open(root / "wrong.png").getpixel((2, 2)), (255, 0, 0, 255))

    def test_region_cannot_hide_image_size_mismatch_or_escape_bounds(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            Image.new("RGBA", (12, 10), "white").save(root / "expected.png")
            data = BytesIO()
            Image.new("RGBA", (13, 10), "white").save(data, format="PNG")
            self.assertFalse(compare_screenshots(
                root / "expected.png", data.getvalue(), 1.0, root / "size.png",
                region=[0, 0, 2, 2])[0])
            with self.assertRaisesRegex(ValueError, "exceeds image size"):
                compare_screenshots(root / "expected.png", (root / "expected.png").read_bytes(),
                                    1.0, root / "invalid.png", region=[11, 9, 2, 2])

    def test_invalid_regions_fail_before_application_launch(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "Journal.gpjournal"
            for region in [[], [0, 0, 1], [-1, 0, 1, 1], [0, 0, 0, 1],
                           [0, 0, 1.0, 1], [False, 0, 1, 1], "0,0,1,1"]:
                with self.subTest(region=region):
                    path.write_text(json.dumps(dict(formatVersion=2, entries=[dict(
                        atMs=0, kind="verify.screenshot",
                        payload=dict(baseline="baseline.png", region=region))])), encoding="utf-8")
                    with self.assertRaises(JournalFormatError):
                        load_journal(path)


    def test_replay_uses_one_capture_and_compares_pixels_outside_legacy_regions(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            baseline = root / "expected.png"
            Image.new("RGBA", (12, 10), "white").save(baseline)
            actual = Image.new("RGBA", (12, 10), "black")
            for x in range(4):
                actual.putpixel((x, 0), (255, 255, 255, 255))
            actual.putpixel((3, 0), (254, 255, 255, 255))
            data = BytesIO(); actual.save(data, format="PNG")
            client = Mock()
            client.request.side_effect = checkpoint_replies(data.getvalue(), passes=False)
            journal = root / "Journal.gpjournal"
            journal.write_text(json.dumps(dict(formatVersion=2, entries=[dict(
                atMs=0, kind="verify.screenshot", payload=dict(
                    baseline="expected.png", tolerance=1.0,
                    regions=[[0, 0, 3, 1], [2, 0, 2, 1]]))])))
            output = root / "result"; (output / "screenshots").mkdir(parents=True)
            result = JournalRunner(client).run(load_journal(journal), output)
            self.assertEqual([call.args for call in client.request.call_args_list if call.args[0] == "journal.script.status"],
                             [("journal.script.status", {"after": 0}), ("journal.script.status", {"after": 1})])
            self.assertFalse(client.request.call_args_list[2].args[1]["verified"])
            self.assertEqual(result['results'][0]['status'], 'failed')
            self.assertEqual(result['results'][0]['comparison']['differentPixels'], 117)
            with Image.open(output / 'screenshots/screenshot_001_diff.png') as diff:
                self.assertEqual(diff.getpixel((3, 0)), (255, 0, 0, 255))
                self.assertEqual(diff.getpixel((11, 9)), (255, 0, 0, 255))

    def test_channel_limit_is_explicit_and_keeps_wrong_pixels_failing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); baseline = root / 'expected.png'
            image = Image.new('RGBA', (4, 1), (100, 100, 100, 255)); image.save(baseline)
            actual = image.copy(); actual.putpixel((0, 0), (102, 100, 100, 255))
            data = BytesIO(); actual.save(data, format='PNG')
            self.assertFalse(compare_screenshots(baseline, data.getvalue(), 1.0, root/'strict.png')[0])
            self.assertTrue(compare_screenshots(baseline, data.getvalue(), 1.0, root/'bounded.png', max_channel_difference=2)[0])
            actual.putpixel((1, 0), (103, 100, 100, 255)); data = BytesIO(); actual.save(data, format='PNG')
            passed, score, reason = compare_screenshots(baseline, data.getvalue(), 1.0, root/'wrong.png', max_channel_difference=2)
            self.assertFalse(passed); self.assertEqual(score, .75)
            self.assertIn('maxChannelDifference=2', reason)

    def test_invalid_region_unions_and_channel_limits_are_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'Journal.gpjournal'
            invalid = [dict(regions=[]), dict(regions=[None]), dict(regions='all'),
                       dict(region=[0,0,2,2], regions=[[0,0,2,2]]),
                       *[dict(maxChannelDifference=v) for v in [-1,256,True,1.0,'2']],
                       *[dict(blurRadius=v) for v in [-1,3,True,1.0,'2']]]
            for value in invalid:
                with self.subTest(value=value):
                    path.write_text(json.dumps(dict(formatVersion=2, entries=[dict(
                        atMs=0, kind='verify.screenshot', payload=dict(baseline='expected.png', **value))])))
                    with self.assertRaises(JournalFormatError): load_journal(path)
            baseline=Path(directory)/'expected.png';Image.new('RGBA',(4,4),'white').save(baseline)
            with self.assertRaisesRegex(ValueError,'exceeds image size'):
                compare_screenshots(baseline,baseline.read_bytes(),1.0,Path(directory)/'diff.png',regions=[[0,0,2,2],[3,3,2,2]])

    def test_replay_cannot_opt_out_of_exact_pixels_with_filter_options(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            baseline = root / 'expected.png'
            expected = Image.new('RGBA', (64, 64), (160, 160, 160, 255))
            noisy = expected.copy()
            for y in range(64):
                for x in range(64):
                    value = 152 if (x + y) % 2 else 168
                    noisy.putpixel((x, y), (value, value, value, 255))
            missing = noisy.copy()
            for y in range(24, 40):
                for x in range(24, 40):
                    expected.putpixel((x, y), (80, 80, 80, 255))
                    noisy.putpixel((x, y), (80, 80, 80, 255))
            expected.save(baseline)
            original = baseline.read_bytes()
            data = BytesIO(); noisy.save(data, format='PNG')
            png = data.getvalue()
            self.assertFalse(compare_screenshots(
                baseline, png, 1.0, root/'strict.png', region=[8, 8, 48, 48])[0])

            journal = root/'Journal.gpjournal'
            journal.write_text(json.dumps(dict(formatVersion=2, entries=[dict(
                atMs=0, kind='verify.screenshot', payload=dict(
                    baseline='expected.png', region=[8, 8, 48, 48],
                    tolerance=1.0, maxChannelDifference=1, blurRadius=2))])))
            output = root/'result'; (output/'screenshots').mkdir(parents=True)
            client = Mock()
            client.request.side_effect = checkpoint_replies(png, passes=False)
            result = JournalRunner(client).run(load_journal(journal), output)
            self.assertEqual(result['results'][0]['status'], 'failed')
            self.assertEqual(result['results'][0]['comparison']['differentPixels'], 3840)
            self.assertNotIn('blurRadius=2', result['results'][0]['message'])
            self.assertEqual(baseline.read_bytes(), original)
            self.assertEqual((output/'screenshots/screenshot_001_expected.png').read_bytes(), original)
            self.assertEqual((output/'screenshots/screenshot_001_actual.png').read_bytes(), png)
            data = BytesIO(); missing.save(data, format='PNG')
            self.assertFalse(compare_screenshots(
                baseline, data.getvalue(), 1.0, root/'missing.png',
                region=[8, 8, 48, 48], max_channel_difference=1, blur_radius=2)[0])


class FormalGateCheck(unittest.TestCase):
    def test_formal_gate_rejects_completed_review_and_empty_runs(self):
        for summary in (dict(status='needs_review', runComplete=True, plannedCaseCount=1),
                        dict(status='passed', runComplete=True, plannedCaseCount=0),
                        dict(status='passed', runComplete=False, plannedCaseCount=1)):
            workbench = MagicMock()
            workbench.worker.is_alive.return_value = False
            workbench.task = dict(state='completed', output='fixture', summary=summary)
            with patch.dict(os.environ, {}, clear=True), patch('sys.stdout', new_callable=StringIO):
                self.assertEqual(run_regression(workbench), 1)

    def test_default_empty_regression_writes_skip_summary_and_existing_ci_receipt(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            assets = root / 'assets'
            (assets / '.git').mkdir(parents=True)
            receipt = root / 'ci-journal.json'
            workbench = JournalWorkbench(sys.executable, assets=assets, output_root=root / 'runs')
            with patch('journal_server.subprocess.run', return_value=Mock(returncode=0)), \
                    patch.dict(os.environ, GPLATFORM_CI_JOURNAL_RECEIPT=str(receipt), GPLATFORM_CI_TASK_KEY='1-2-1-regression',
                               GPLATFORM_REGRESSION_CASES=''), patch('sys.stdout', new_callable=StringIO) as console:
                self.assertEqual(run_regression(workbench), REGRESSION_SKIP_RETURN_CODE)
            self.assertIsNone(workbench.worker)
            self.assertIn('planned=0, executed=0', console.getvalue())
            pointer = json.loads(receipt.read_text(encoding='utf8'))
            self.assertEqual(pointer['task_key'], '1-2-1-regression')
            summary = json.loads((Path(pointer['session']) / 'summary.json').read_text(encoding='utf8'))
            expected = dict(status='skipped', executionStatus='skipped', skipReason='no_scenarios', selectionScope='all',
                            plannedCases=[], cases=[], plannedCaseCount=0, completedCaseCount=0, runComplete=False)
            self.assertEqual({key: summary[key] for key in expected}, expected)

    def test_only_ready_default_empty_selection_can_skip(self):
        for problem in ('missing executable', 'bad executable', 'unknown explicit ID', 'no checkout',
                        'deleted tracked input', 'discovery error', 'misplaced Journal', 'Journal without catalog'):
            with self.subTest(problem=problem), tempfile.TemporaryDirectory() as directory:
                root = Path(directory).resolve()
                assets = root / 'assets'
                assets.mkdir()
                if problem != 'no checkout':
                    (assets / '.git').mkdir()
                application = sys.executable
                if problem in ('missing executable', 'bad executable'):
                    application = root / 'missing.exe'
                    if problem == 'bad executable':
                        application.write_bytes(b'invalid executable')
                if problem == 'Journal without catalog':
                    journal = assets / 'scenarios/example/events/Journal.gpjournal'
                    journal.parent.mkdir(parents=True)
                    journal.write_text('invalid JSON', encoding='utf8')
                receipt = root / 'ci-journal.json'
                workbench = JournalWorkbench(application, assets=assets, output_root=root / 'runs')
                if problem == 'misplaced Journal':
                    journal = assets / 'scenarios/example/replay/Journal.gpjournal'
                    journal.parent.mkdir(parents=True)
                    journal.write_text('{}', encoding='utf8')
                selected = 'missing' if problem == 'unknown explicit ID' else ''
                with patch('journal_server.sys.platform', 'darwin' if selected else sys.platform), \
                        patch('journal_server.subprocess.run', return_value=Mock(returncode=int(problem == 'deleted tracked input'))), \
                        patch.dict(os.environ, GPLATFORM_CI_JOURNAL_RECEIPT=str(receipt), GPLATFORM_REGRESSION_CASES=selected), \
                        patch('sys.stdout', new_callable=StringIO), patch('sys.stderr', new_callable=StringIO) as stderr:
                    if problem == 'discovery error':
                        with patch('session_repository.os.walk', side_effect=PermissionError('access denied')):
                            (assets / 'scenarios').mkdir()
                            with self.assertRaisesRegex(PermissionError, 'access denied'):
                                run_regression(workbench)
                    elif problem == 'misplaced Journal':
                        with self.assertRaisesRegex(ValueError, 'Unregistered Journal scenarios'):
                            run_regression(workbench)
                    elif problem == 'Journal without catalog':
                        self.assertEqual(run_regression(workbench), 1)
                        self.assertIn('Missing scenario catalog', stderr.getvalue())
                    else:
                        with self.assertRaises(WorkbenchError):
                            run_regression(workbench)
                self.assertFalse(list((root / 'runs').glob('*/summary.json')))

    def test_acceptance_cli_rejects_empty_scenario_set_before_launch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'scenarios').mkdir()
            stderr = StringIO()
            with redirect_stderr(stderr), self.assertRaises(SystemExit) as failure:
                run_acceptance(['--assets', str(root), '--cases', 'all'])
            self.assertEqual(failure.exception.code, 2)
            self.assertIn('No active Journal scenarios', stderr.getvalue())


class BaselineSelectionCheck(unittest.TestCase):
    CASE = 'controlled'

    def baseline(self, scope, kind, variant):
        identifier = 'state.bin' if kind == 'db' else 'window.png'
        path = Path('baselines') / kind / self.CASE / scope / identifier
        absolute = self.root / path
        absolute.parent.mkdir(parents=True, exist_ok=True)
        if kind == 'db':
            # Two different valid archive envelopes. Python leaves values opaque.
            endian = '<' if variant == 1 else '>'
            absolute.write_bytes(bytes([variant]) + struct.pack(endian + 'IIQ', 0x54444253, 1, 0))
        else:
            Image.new('RGB', (2, 2), (variant * 80, 10, 20)).save(absolute)
        raw = absolute.read_bytes()
        self.standards.append(dict(path=path.as_posix(), sha256=hashlib.sha256(raw).hexdigest(), byteCount=len(raw)))
        return path, raw

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.standards = []
        self.common_db, _ = self.baseline('common', 'db', 1)
        self.common_image, _ = self.baseline('common', 'screenshots', 1)

    def resolve(self, platform, kind):
        manifest = self.root / 'baselines/manifest.json'
        manifest.write_text(json.dumps(dict(schemaVersion=1,
            cases=[dict(case=self.CASE, files=self.standards)])), encoding='utf-8')
        is_db = kind == 'db'
        payload = {'baselineId': 'state.bin' if is_db else 'window.png'}
        document = {'entries': ['#ready', dict(kind='verify.db' if is_db else 'verify.screenshot', payload=payload)]}
        with patch('acceptance.sys.platform', platform):
            selected = resolve_shared_baselines(self.root, self.CASE, document)
        self.assertEqual(len(selected), 1)
        self.assertEqual(selected[0]['entryIndex'], 1)
        path = Path(selected[0]['path'])
        runtime = payload['expectedSerialized' if is_db else 'baseline']
        if is_db:
            self.assertEqual(base64.b64decode(runtime), (self.root / path).read_bytes())
        else:
            self.assertEqual(Path(runtime), self.root / path)
        return path

    def test_selects_approved_platform_file_and_only_falls_back_on_absence(self):
        for platform, scope in [('win32', 'windows'), ('darwin', 'macos'), ('linux', 'linux')]:
            for kind, common in [('db', self.common_db), ('screenshots', self.common_image)]:
                with self.subTest(platform=platform, kind=kind):
                    self.assertEqual(self.resolve(platform, kind), common)
                    path, _ = self.baseline(scope, kind, 0)
                    self.assertEqual(self.resolve(platform, kind), path)
                    (self.root / path).unlink()
                    self.assertEqual(self.resolve(platform, kind), common)

    def test_present_but_invalid_or_unapproved_platform_file_blocks_fallback(self):
        for kind in ('db', 'screenshots'):
            path, original = self.baseline('windows', kind, 0)
            absolute = self.root / path
            for invalid in (b'not an archive or PNG', b'version https://git-lfs.github.com/spec/v1'):
                with self.subTest(kind=kind, invalid=invalid):
                    absolute.write_bytes(invalid)
                    with self.assertRaisesRegex(ContractError, path.as_posix()):
                        self.resolve('win32', kind)
            absolute.write_bytes(original)
            self.standards[-1]['sha256'] = '0' * 64
            with self.assertRaisesRegex(ContractError, 'differs from manifest'):
                self.resolve('win32', kind)
            self.standards.pop()
            with self.assertRaisesRegex(ContractError, 'Missing baseline manifest declaration'):
                self.resolve('win32', kind)
            absolute.unlink()
            absolute.mkdir()
            with self.assertRaisesRegex(ContractError, 'not a regular file'):
                self.resolve('win32', kind)


if __name__ == '__main__':
    unittest.main(verbosity=2)
