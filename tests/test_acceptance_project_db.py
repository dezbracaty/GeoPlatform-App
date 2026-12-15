"""3MF samples retain their bytes; behavior coverage and formal gates stay explicit."""
import hashlib
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from acceptance import final_status
from verification_methods import verification_plan, method_results

ASSETS = Path(__file__).resolve().parent / 'TestAssets'


class ProjectDbAssetsTests(unittest.TestCase):
    def test_archived_inputs_match_declared_original_bytes(self):
        root = ASSETS / 'models/three_mf_official'
        fixtures = json.loads((root / 'manifest.json').read_text(encoding="utf-8"))['fixtures']
        self.assertEqual(len(fixtures), 56)
        for fixture in fixtures:
            with self.subTest(path=fixture['path']):
                data = (root / fixture['path']).read_bytes()
                self.assertEqual(len(data), fixture['byteCount'])
                self.assertEqual(hashlib.sha256(data).hexdigest(), fixture['sha256'])
                self.assertIn(fixture['source']['ref'], fixture['source']['url'])

    def test_raw_captures_cannot_satisfy_either_formal_gate(self):
        for method in ('db', 'screenshot'):
            with self.subTest(method=method):
                metadata = {'verification': {'requiredMethods': [method]}, 'checks': []}
                # Capturing other real DB IDs must remain supported; ID 1 is not
                # a project-document snapshot or a special acceptance contract.
                document = {'entries': [
                    {'kind': 'capture.db', 'payload': {'dbInstanceId': '18'}},
                    {'kind': 'action', 'payload': {'code': 'screenshot.capture', 'params': {}}},
                ]}
                plan = verification_plan(metadata, document)
                self.assertEqual(plan['missingMethods'], [method])
                self.assertEqual(plan['readiness'], 'missing_checks')
                methods = method_results(plan, [])
                self.assertEqual(methods[0]['status'], 'not_verified')
                self.assertEqual(final_status(
                    {'success': True, 'acceptance': 'not_verified'}, [], methods), 'not_verified')

    def test_supplemental_output_success_does_not_fill_a_missing_gate(self):
        metadata = {
            'verification': {'requiredMethods': ['db']},
            'checks': [{'id': 'plate-1-gcode', 'validator': 'project-gcode', 'required': True}],
        }
        plan = verification_plan(metadata, {'entries': []})
        checks = [dict(plan['checks'][0], status='passed')]
        self.assertEqual(plan['missingMethods'], ['db'])
        self.assertEqual(final_status(
            {'success': True, 'acceptance': 'not_verified'}, checks,
            method_results(plan, checks)), 'not_verified')
