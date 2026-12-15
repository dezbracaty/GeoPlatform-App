"""Selection regressions for the shared, versioned asset runner."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from run_acceptance import select_cases, update_run_summary, regression_environment, recheck_cases, write_junit


class SelectionTests(unittest.TestCase):
    def test_review_queue_two_rounds_and_separate_execution_counts(self):
        def case(name, initial, current=None, stage='initial', cleanup=False):
            attempts = [dict(stage='initial', status=initial)]
            if stage != 'initial':
                attempts.append(dict(stage=stage, status=current, cleanupError='unsafe' if cleanup else ''))
            return dict(id=name, status=current or initial, attempts=attempts, result=name + '/case_result.json')
        rows = [case('review', 'needs_review'), case('hard', 'failed'), case('pass', 'passed')]
        summary = dict(plannedCases=['review', 'hard', 'pass', 'missing'], cases=rows)
        update_run_summary(summary)
        self.assertEqual(summary['initialExecutionPassedCount'], 2)
        self.assertEqual(summary['initialHardFailedCount'], 1)
        self.assertEqual(summary['initialNotRunCount'], 1)
        self.assertEqual(summary['finalNotFullyPassedCount'], 3)
        self.assertEqual(recheck_cases(summary, 'initial'), ['review'])
        for status, cleanup, expected in [('needs_review', False, ['review']), ('failed', False, ['review']),
                                           ('passed', False, []), ('failed', True, [])]:
            summary['cases'][0] = case('review', 'needs_review', status, 'serial-recheck', cleanup)
            self.assertEqual(recheck_cases(summary, 'serial-recheck'), expected)
        summary['cases'][0] = case('review', 'needs_review', 'needs_review', 'serial-recheck-2')
        self.assertEqual(recheck_cases(summary, 'serial-recheck'), [])

    def test_review_execution_pass_still_fails_junit_validation(self):
        import tempfile
        from xml.etree import ElementTree
        summary = dict(plannedCases=['review'], cases=[dict(id='review', status='needs_review', result='evidence')])
        update_run_summary(summary)
        self.assertEqual(summary['status'], 'needs_review')
        self.assertEqual(summary['executionStatus'], 'passed')
        with tempfile.TemporaryDirectory() as directory:
            write_junit(Path(directory), summary)
            self.assertEqual(ElementTree.parse(Path(directory) / 'junit.xml').getroot().get('failures'), '1')

    def test_background_rendering_is_independent_of_platform_and_focus_policy(self):
        from unittest.mock import patch
        common = dict(GPLATFORM_BACKGROUND_RENDERING='1')
        with patch('run_acceptance.sys.platform', 'win32'):
            self.assertEqual(regression_environment(), dict(common,
                QT_ENABLE_HIGHDPI_SCALING='0', QT_SCALE_FACTOR='1', QT_FONT_DPI='96'))
        with patch('run_acceptance.sys.platform', 'darwin'):
            self.assertEqual(regression_environment(background=False), dict(common, QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM='0'))
            self.assertEqual(regression_environment(), dict(common, QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM='1'))
        with patch('run_acceptance.sys.platform', 'linux'):
            self.assertEqual(regression_environment(), common)

    def test_explicit_all_runs_every_mode(self):
        names = ['first-geometry', 'first-project', 'second-geometry', 'second-project']
        self.assertEqual(select_cases(names, 'all'), names)

    def test_explicit_filter_is_not_expanded(self):
        names = ['first-geometry', 'first-project', 'second-geometry', 'second-project']
        self.assertEqual(select_cases(names, 'first-project'), ['first-project'])

    def test_unknown_duplicate_and_empty_selections_fail(self):
        for selection in ['missing', 'a,a', '']:
            with self.assertRaises(ValueError):
                select_cases(['a', 'b'], selection)

    def test_all_without_scenarios_fails(self):
        with self.assertRaises(ValueError):
            select_cases([], 'all')

    def test_explicit_all_and_exclude_are_respected(self):
        self.assertEqual(select_cases(['a', 'b'], 'all', exclude='a'), ['b'])

    def test_incomplete_run_cannot_be_reported_passed(self):
        empty = dict(plannedCases=[], cases=[])
        update_run_summary(empty)
        self.assertFalse(empty['runComplete'])
        self.assertEqual(empty['status'], 'not_verified')
        summary = dict(plannedCases=['a', 'b'], cases=[dict(id='a', status='passed')])
        update_run_summary(summary)
        self.assertEqual(summary['status'], 'not_verified')
        self.assertFalse(summary['runComplete'])
        self.assertEqual(summary['notRunCases'], ['b'])
        summary['cases'].append(dict(id='b', status='passed'))
        update_run_summary(summary)
        self.assertEqual(summary['status'], 'passed')
        self.assertNotIn('observedOutcomes', summary)


if __name__ == '__main__':
    unittest.main()
