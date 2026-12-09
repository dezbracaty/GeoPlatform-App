"""Exercise source and bundled action upload/finish with only the backend stubbed."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ACTION = Path(__file__).resolve().parents[1] / '.github/actions/run-cmake-task'
NODE = shutil.which('node')

PRODUCER = '''import json,os,sys
from pathlib import Path
phase=sys.argv[1]
key=sys.argv[sys.argv.index('--task-key')+1]
task=sys.argv[sys.argv.index('--task')+1]
root=Path(os.environ['FIXTURE_ROOT'])/'source/build'
with open(os.environ['FIXTURE_EVENTS'],'a') as log:
    log.write(json.dumps(dict(event=phase))+'\\n')
if phase=='produce':
    root.mkdir(parents=True)
    (root/'ci-summary.json').write_text('{"execution":"success"}')
    (root/'GPlatform.dmg').write_bytes(b'preserved installer')
    (root/'deployment').mkdir()
    result=dict(task_key=key,execution='success',artifact_root=str(root),
        artifacts=[dict(role='summary',path='ci-summary.json'),dict(role='installer',path='GPlatform.dmg')],
        cleanup_expected=task=='installer')
else:
    (root/'deployment').rmdir()
    result=dict(task_key=key,cleanup='success')
print(json.dumps(result))
'''

BACKEND = '''
import { appendFileSync as fixtureAppend, readFileSync as fixtureRead } from 'node:fs';
import { createHash as fixtureHash } from 'node:crypto';
const fixtureRecord = value => fixtureAppend(process.env.FIXTURE_EVENTS, JSON.stringify(value)+'\\n');
Object.defineProperty(process, 'platform', {value:process.env.FIXTURE_PLATFORM});
const fixtureTimer=globalThis.setTimeout;
globalThis.setTimeout=(callback, delay, ...args) => {
  if ([5000,10000,20000].includes(delay)) {
    fixtureRecord({event:'delay',delay});
    return fixtureTimer(callback,0,...args);
  }
  return fixtureTimer(callback,delay,...args);
};
globalThis.__FixtureArtifactClient=class {
  async uploadArtifact(name,files,root) {
    const previous=fixtureRead(process.env.FIXTURE_EVENTS,'utf8').trim().split('\\n').map(JSON.parse);
    const attempt=previous.filter(e=>e.event==='upload').length+1;
    fixtureRecord({event:'upload',attempt,name,root,files,
      hashes:files.map(p=>fixtureHash('sha256').update(fixtureRead(p)).digest('hex'))});
    if (attempt<=Number(process.env.FIXTURE_FAILURES)) {
      if (process.env.FIXTURE_CANCEL==='true') process.emit('SIGINT');
      throw new Error('connection reset: fixture-sensitive-token https://artifact.invalid/upload?sig=sensitive');
    }
    return {id:91};
  }
};
'''


@unittest.skipUnless(NODE, 'Node is required for the action contract')
class MacArtifactRetry(unittest.TestCase):
    def execute(self, script, platform, task, failures, cancel=False):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            control = root / 'control'
            (control / 'scripts/ci').mkdir(parents=True)
            (control / 'scripts/ci/run_task.py').write_text(PRODUCER)
            (root / 'source').mkdir()
            events = root / 'events.jsonl'
            events.touch()
            code = script.read_text().replace("import { DefaultArtifactClient } from '@actions/artifact';", '')
            # Substitute only the artifact transport; action validation, phases,
            # retry loop, summary and finally/finish all execute unchanged.
            code, count = re.subn(r'const artifact = await new [^\n]+\.uploadArtifact\(key, files, root\);',
                'const artifact = await new globalThis.__FixtureArtifactClient().uploadArtifact(key, files, root);', code)
            self.assertEqual(count, 1)
            executable = control / 'action.mjs'
            executable.write_text(BACKEND + code)
            env = dict(os.environ, INPUT_TASK=task, INPUT_PRESET='universal_release',
                GITHUB_REPOSITORY_ID='1', GITHUB_RUN_ID='2', GITHUB_RUN_ATTEMPT='1',
                GITHUB_WORKSPACE=str(control), GPLATFORM_CI_CONTROL_ROOT=str(control),
                GPLATFORM_CI_SOURCE_ROOT=str(root / 'source'), GPLATFORM_PYTHON=sys.executable,
                GPLATFORM_PUBLIC_INSTALLER_ARTIFACTS='', ACTIONS_RUNTIME_TOKEN='fixture-sensitive-token',
                FIXTURE_ROOT=str(root), FIXTURE_EVENTS=str(events), FIXTURE_PLATFORM=platform,
                FIXTURE_FAILURES=str(failures), FIXTURE_CANCEL=str(cancel).lower())
            env.update({'INPUT_SOURCE-REF':'source', 'INPUT_DEPENDENCY-REF':'sdk', 'INPUT_TEST-ASSETS-REF':''})
            process = subprocess.run([NODE, str(executable), '--inside-task'], env=env,
                                     capture_output=True, text=True, timeout=30)
            rows = [json.loads(line) for line in events.read_text().splitlines()]
            calls = [row for row in rows if row['event']=='upload']
            maximum = 4 if platform=='darwin' else 1
            expected = 1 if cancel else min(failures+1, maximum)
            self.assertEqual(len(calls), expected, process.stdout+process.stderr)
            self.assertEqual(sum(row['event']=='produce' for row in rows), 1)
            self.assertEqual(sum(row['event']=='finish' for row in rows), int(task=='installer'))
            self.assertEqual([row['delay'] for row in rows if row['event']=='delay'],
                             [5000,10000,20000][:expected-1])
            self.assertTrue(all(row['files']==calls[0]['files'] and row['hashes']==calls[0]['hashes'] for row in calls))
            self.assertEqual([Path(p).name for p in calls[0]['files']], ['ci-summary.json'])
            self.assertEqual(process.returncode, int(cancel or failures>=maximum), process.stdout+process.stderr)
            self.assertEqual((root / 'source/build/GPlatform.dmg').read_bytes(), b'preserved installer')
            if task=='installer':
                self.assertFalse((root / 'source/build/deployment').exists())
                self.assertIn('Cleanup: success', process.stdout)
            self.assertNotIn('fixture-sensitive-token', process.stdout+process.stderr)
            self.assertNotIn('sig=sensitive', process.stdout+process.stderr)

    def test_source_and_dist_success_retry_exhaustion_scope_and_cleanup(self):
        for relative in ('index.js','dist/index.js'):
            for platform, task, failures, cancel in [
                ('darwin','installer',0,False), ('darwin','installer',1,False),
                ('darwin','installer',3,False), ('darwin','installer',4,False),
                ('darwin','installer',1,True), ('win32','installer',1,False),
                ('darwin','regression',0,False), ('darwin','regression',1,False),
                ('darwin','regression',3,False), ('darwin','regression',4,False),
                ('darwin','regression',1,True), ('win32','regression',1,False),
            ]:
                with self.subTest(script=relative,platform=platform,task=task,failures=failures,cancel=cancel):
                    self.execute(ACTION / relative, platform, task, failures, cancel)


if __name__ == '__main__':
    unittest.main()
