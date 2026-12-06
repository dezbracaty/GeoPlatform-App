import hashlib
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

from PIL import Image


APP = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(APP / 'tools'), str(APP / 'scripts/ci')]
from acceptance_artifacts import EVIDENCE_PROTOCOL, settle_exports, settle_journal, write_receipt
from windows_capture import decode_capture
from windows_regression import verify_receipts


class EvidenceSettlementTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()

    def make_capture(self, stage, status):
        attempt = self.root / 'run'
        if stage != 'initial':
            attempt /= stage
        attempt /= 'scene'
        shots = attempt / 'screenshots'
        shots.mkdir(parents=True)
        evidence = []
        for role in ('expected', 'actual', 'diff'):
            file = shots / f'screenshot_001_{role}.png'
            Image.new('RGB', (1382, 954), 'white' if status == 'passed' else 'black').save(file)
            evidence.append(file.relative_to(attempt).as_posix())
        digest = hashlib.sha256((attempt / evidence[1]).read_bytes()).hexdigest()
        reports = attempt / 'reports'
        reports.mkdir()
        db = ['reports/db_002_expected.bin', 'reports/db_002_actual.bin']
        for relative in db:
            (attempt / relative).write_bytes(b'db')
        execution = dict(actualWindow=dict(devicePixelRatio=1, logicalSize=[1382, 954]), results=[
            dict(index=1, kind='verify.screenshot', status=status, evidence=evidence,
                 comparison=dict(mode='exact', status=status, actualSha256=digest, actualSize=[1382, 954],
                                 differentPixels=0 if status == 'passed' else 1)),
            dict(index=2, kind='verify.db', status='passed', evidence=db)])
        return attempt, execution

    def test_attempt_receipts_preserve_first_failure_and_remove_successful_check_files(self):
        attempts = []
        for stage, status in [('initial', 'failed'), ('serial-recheck', 'passed')]:
            attempt, execution = self.make_capture(stage, status)
            receipt = settle_journal(attempt, execution, [{'index': 1}], run='run', stage=stage,
                                     capture_reader=decode_capture,
                                     failure_dir=self.root / 'run/failures' / stage / 'scene')
            self.assertFalse(json.loads((attempt / 'evidence-receipt.json').read_text())['settled'])
            (attempt / 'execution_result.json').write_text(json.dumps(execution))
            self.assertFalse(list((attempt / 'reports').glob('*.bin')))
            self.assertFalse(list((attempt / 'screenshots').glob('*.png')))
            receipt['settled'] = True
            write_receipt(attempt / 'evidence-receipt.json', receipt)
            attempts.append(dict(stage=stage, status=status,
                                 result=(attempt / 'case_result.json').relative_to(self.root / 'run').as_posix()))
        retained = self.root / 'run/failures/initial/scene/step-0001/screenshot_001_actual.png'
        self.assertTrue(retained.is_file())
        scene = self.root / 'assets/scene'
        (scene / 'events').mkdir(parents=True)
        (scene / 'events/Journal.json').write_text(json.dumps(dict(entries=[dict(kind='verify.screenshot')])))
        case = dict(id='scene', attempts=attempts, result=attempts[-1]['result'], status='passed')
        verify_receipts(self.root / 'run', case, scene)
        path = attempt / 'evidence-receipt.json'
        for field, replacement in [('settled', False), ('run', 'other-run'), ('protocol', 'other-protocol')]:
            write_receipt(path, dict(receipt, **{field: replacement}))
            with self.assertRaisesRegex(RuntimeError, 'identity or settlement'):
                verify_receipts(self.root / 'run', case, scene)
        self.assertEqual(receipt['protocol'], EVIDENCE_PROTOCOL)

    def test_shared_export_survives_for_last_failed_validator_without_a_second_copy(self):
        attempt = self.root / 'case'
        scratch = self.root / 'scratch'
        attempt.mkdir()
        scratch.mkdir()
        (scratch / 'shared.gcode').write_text('gcode')
        artifacts = dict(abc=dict(path='shared.gcode'))
        checks = [dict(id='first', status='passed'), dict(id='last', status='failed')]
        declarations = [dict(id=check['id'], artifacts=['abc']) for check in checks]
        settle_exports(attempt, artifacts, declarations, checks, owned_exports=scratch)
        self.assertFalse(scratch.exists())
        self.assertEqual(checks[1]['evidence'], [artifacts['abc']['path']])
        self.assertEqual((attempt / artifacts['abc']['path']).read_text(), 'gcode')
        self.assertEqual(len(list(attempt.rglob('*.gcode'))), 1)
