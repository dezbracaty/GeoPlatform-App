import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/journal"))

from journal_display_profile import (WINDOW_PROFILE, process_environment,
                                     read_window, validate_preconditions)
from journal_execution_session import JournalExecutionSession
from journal_runner import JournalRunner, write_journal
from journalsystem import JournalSystem


def window(dpr=1, size=None):
    return {"objectName": "gplatform.main", "logicalSize": size or [1382, 954],
            "devicePixelRatio": dpr, "availableLogicalSize": [1920, 1080],
            "visibility": 2, "frameMargins": [8, 8, 8, 8]}


class DisplayProfileCheck(unittest.TestCase):
    def test_explicit_child_environment_is_applied_after_cleanup_without_mutating_inputs(self):
        inherited = {"QT_SCALE_FACTOR": "4", "QT_FONT_DPI": "192", "PATH": "/fixture"}
        scenario = {"QT_SCALE_FACTOR": "3", "GP_LOG_CONSOLE": "1"}
        explicit = {"QT_SCALE_FACTOR": "1", "QT_FONT_DPI": "96", "QT_ENABLE_HIGHDPI_SCALING": "0"}
        result = process_environment(inherited, scenario, environment_overrides=explicit)
        self.assertEqual({key: result[key] for key in explicit}, explicit)
        self.assertEqual(result["GP_LOG_CONSOLE"], "1")
        self.assertEqual(inherited["QT_SCALE_FACTOR"], "4")
        self.assertEqual(scenario["QT_SCALE_FACTOR"], "3")
        self.assertNotIn("QT_SCALE_FACTOR", process_environment(inherited, scenario))
        for invalid in (["not", "a", "mapping"], {"A=B": "x"}, {"": "x"}, {"A": 1}, {"A": "x\0y"}):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                process_environment({}, {}, environment_overrides=invalid)

    def test_explicit_environment_requires_an_owned_application(self):
        with tempfile.TemporaryDirectory() as temporary:
            journal = write_journal(Path(temporary) / "Journal.gpjournal", [
                JournalSystem.entry("action", {"code": "existing.action"})])
            with self.assertRaisesRegex(ValueError, "requires launching"):
                JournalExecutionSession().run(journal, port=9999, environment_overrides={"EXAMPLE": "1"})

    def test_owned_config_root_overrides_both_sources_and_windows_casing(self):
        with patch("journal_display_profile.sys.platform", "win32"):
            result = process_environment({"GPlatform_Config_Root": "inherited"},
                {"gplatform_config_root": "scenario", "OTHER": "kept"},
                environment_overrides={"GPLATFORM_CONFIG_ROOT": "attempt"})
        self.assertEqual(result, {"GPLATFORM_CONFIG_ROOT": "attempt", "OTHER": "kept"})

    def test_native_environment_preserves_business_setup_and_accepts_legacy_baselines(self):
        inherited = {"QT_SCALE_FACTOR": "4", "QT_SCREEN_SCALE_FACTORS": "display=3",
                     "QT_DEVICE_PIXEL_RATIO": "2", "PATH": "/usr/bin"}
        result = process_environment(inherited, {"GP_LOG_CONSOLE": "1", "QT_SCALE_FACTOR": "0.5"})
        self.assertNotIn("QT_SCALE_FACTOR", result)
        self.assertNotIn("QT_SCREEN_SCALE_FACTORS", result)
        self.assertEqual(result["GP_LOG_CONSOLE"], "1")
        self.assertNotIn("QT_DEVICE_PIXEL_RATIO", result)
        self.assertEqual(inherited["QT_SCALE_FACTOR"], "4")
        validate_preconditions({"mainWindowLogicalSize": [1382, 954], "devicePixelRatio": 1})
        validate_preconditions({"devicePixelRatio": 2, "imageSize": [2764, 1908]})
        for invalid in ({"devicePixelRatio": 0}, {"imageSize": [2764, 0]},
                        {"mainWindowLogicalSize": [1395, 887]}):
            with self.subTest(invalid=invalid), self.assertRaises((ValueError, RuntimeError)):
                validate_preconditions(invalid)

    def test_window_reads_native_dpr_and_rejects_a_mismatch_immediately(self):
        client = Mock()
        client.window_info.return_value = window(size=[1300, 900])
        with self.assertRaisesRegex(RuntimeError, "--window-size 1382x954"):
            read_window(client)
        client.window_info.assert_called_once_with(WINDOW_PROFILE["window"])
        client.window_info = Mock(return_value=window(2))
        self.assertEqual(read_window(client), window(2))
        for invalid in (window(float("nan")), window(True)):
            client.window_info = Mock(return_value=invalid)
            with self.subTest(invalid=invalid), self.assertRaises(RuntimeError):
                read_window(client)
        client.window_info = Mock(return_value=dict(window(), visibility=4))
        with self.assertRaisesRegex(RuntimeError, "requires a normal"):
            read_window(client)
        client.request.assert_not_called()

    def test_screen_too_small_is_rejected_even_when_qt_reports_target_geometry(self):
        client = Mock()
        client.window_info.return_value = dict(window(), availableLogicalSize=[1382, 954])
        with self.assertRaisesRegex(RuntimeError, "requires 1398x970, and the available work area is 1382x954"):
            read_window(client)
        client.window_info.return_value = dict(window(), availableLogicalSize=[1381, 953],
                                               frameMargins=[-8, 0, -8, -8])
        with self.assertRaisesRegex(RuntimeError, "requires 1382x954, and the available work area is 1381x953"):
            read_window(client)
        client.request.assert_not_called()

    def check_owned_instance_window(self, profile):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            journal = write_journal(root / "Journal.gpjournal", [
                JournalSystem.entry("action", {"code": "existing.action"})])
            client = Mock()
            size = [1398, 963] if profile is None else profile["logicalSize"]
            client.window_info.return_value = window(2, size=size)
            client.paths.return_value = {"recordings": str(root / "recordings"),
                                         "playbacks": str(root / "playbacks")}
            def response(method, params, **kwargs):
                if method == "journal.replay.begin":
                    return {"replayId": params["replayId"], "status": "ready"}
                return replies[method]
            replies = {
                "journal.script.start": {"status": "running"},
                "journal.script.status": {"status": "passed", "results": [
                    {"index": 1, "kind": "action", "atMs": 0, "status": "passed"}]},
            }
            client.request.side_effect = response
            processes = [Mock(pid=101, returncode=None)]
            for process in processes:
                process.poll.return_value = None
                process.wait.side_effect = lambda process=process, **kwargs: setattr(
                    process.poll, "return_value", -15)
            with patch("journal_execution_session.JournalSystem", return_value=client), \
                    patch("journal_execution_session._identify_owned_macos_application", return_value=None), \
                    patch("journal_execution_session.subprocess.Popen", side_effect=processes) as launch:
                options = {} if profile is WINDOW_PROFILE else {"window_profile": profile}
                result = JournalExecutionSession().run(journal, application=sys.executable,
                                                       output_dir=root / "result", **options)
            self.assertTrue(result["success"], result.get("error"))
            launch.assert_called_once()
            self.assertNotIn("QT_SCALE_FACTOR", launch.call_args.kwargs["env"])
            self.assertEqual(result["actualWindow"], client.window_info.return_value)
            self.assertEqual([call.args[0] for call in client.request.call_args_list],
                             ["journal.replay.begin", "journal.script.start", "journal.script.status"])
            command = launch.call_args.args[0]
            self.assertNotIn("windowProfile", client.request.call_args_list[0].args[1])
            client.window_info.assert_called_once_with(WINDOW_PROFILE["window"])
            if profile is None:
                self.assertNotIn("--window-size", command)
                self.assertNotIn("windowProfile", result)
                self.assertTrue(client.request.call_args_list[1].args[1]["validate"])
            else:
                self.assertEqual(command[-2:], ["--window-size", "x".join(map(str, size))])
                self.assertEqual(result["windowProfile"], profile)
            for process in processes:
                process.terminate.assert_called_once()

    def test_owned_instance_keeps_the_fixed_scenario_profile_by_default(self):
        self.check_owned_instance_window(WINDOW_PROFILE)

    def test_owned_instance_validates_journal_at_the_current_window_size(self):
        self.check_owned_instance_window(None)

    def test_existing_native_dpr_is_admitted_without_launch_or_scaling(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            journal = write_journal(root / "Journal.gpjournal", [
                JournalSystem.entry("action", {"code": "existing.action"})])
            client = Mock()
            client.window_info.return_value = window(2)
            client.paths.return_value = {"playbacks": str(root / "playbacks")}
            client.request.side_effect = [
                {"status": "running"},
                {"status": "passed", "results": [
                    {"index": 1, "kind": "action", "atMs": 0, "status": "passed"}]},
            ]
            with patch("journal_execution_session.JournalSystem", return_value=client), \
                    patch("journal_execution_session.subprocess.Popen") as launch:
                result = JournalExecutionSession().run(journal, port=9999, output_dir=root / "result")
            self.assertTrue(result["success"], result.get("error"))
            launch.assert_not_called()
            client.begin_replay.assert_called_once_with(timeout=30)
            self.assertEqual([call.args[0] for call in client.request.call_args_list],
                             ["journal.script.start", "journal.script.status"])

    def test_recording_checks_profile_before_start(self):
        with tempfile.TemporaryDirectory() as temporary:
            client = Mock()
            client.paths.return_value = {"recordings": temporary}
            client.window_info.return_value = window(float("nan"))
            runner = JournalRunner(client)
            with self.assertRaisesRegex(RuntimeError, "Invalid application window DPR"):
                runner.start_recording(window_profile=WINDOW_PROFILE)
            client.start_recording.assert_not_called()
            client.stop_recording.assert_not_called()
            self.assertFalse(runner.recording)

    def test_ordinary_recording_accepts_the_current_window_size(self):
        with tempfile.TemporaryDirectory() as temporary:
            client = Mock()
            client.paths.return_value = {"recordings": temporary}
            client.window_info.return_value = window(size=[1398, 963])
            client.start_recording.return_value = {"recordingId": "desktop"}
            runner = JournalRunner(client)
            runner.start_recording()
            client.start_recording.assert_called_once_with(True, window_profile=None)
            client.window_info.assert_called_once_with(WINDOW_PROFILE["window"])
            self.assertTrue(runner.recording)


if __name__ == "__main__":
    unittest.main()
