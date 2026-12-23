import tempfile
import unittest
from pathlib import Path

from run_task import journal_succeeded


class JournalPlanTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.assets = Path(directory.name).resolve()

    def add_scenario(self, name):
        events = self.assets / 'scenarios' / name / 'events'
        events.mkdir(parents=True)
        (events / 'Journal.gpjournal').touch()

    def passed_summary(self, *names):
        return {
            'schemaVersion': 1,
            'assetsRoot': str(self.assets),
            'selectionScope': 'all',
            'plannedCases': list(names),
            'plannedCaseCount': len(names),
            'cases': [{'id': name, 'status': 'passed'} for name in names],
            'completedCaseCount': len(names),
            'notRunCases': [],
            'status': 'passed',
            'executionStatus': 'passed',
            'runComplete': True,
        }

    def test_requires_every_discovered_case_to_pass(self):
        self.add_scenario('second')
        self.add_scenario('first')
        summary = self.passed_summary('first', 'second')
        self.assertTrue(journal_succeeded(summary, self.assets))
        self.assertFalse(journal_succeeded(self.passed_summary('first'), self.assets))
        self.assertFalse(journal_succeeded(self.passed_summary('second', 'first'), self.assets))
        summary['cases'][1]['status'] = 'not_verified'
        self.assertFalse(journal_succeeded(summary, self.assets))

    def test_explicit_selection_never_passes(self):
        self.add_scenario('first')
        summary = dict(self.passed_summary('first'), selectionScope='explicit')
        self.assertFalse(journal_succeeded(summary, self.assets))

    def test_zero_scenarios_can_skip_only_if_the_assets_have_no_scenarios(self):
        summary = dict(self.passed_summary(), status='skipped', executionStatus='skipped',
                       runComplete=False, skipReason='no_scenarios')
        self.assertTrue(journal_succeeded(summary, self.assets))
        self.add_scenario('first')
        self.assertFalse(journal_succeeded(summary, self.assets))


if __name__ == '__main__':
    unittest.main()
