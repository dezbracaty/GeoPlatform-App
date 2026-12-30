import { DefaultArtifactClient } from '@actions/artifact';
import { execFile, spawn } from 'node:child_process';
import { appendFileSync, lstatSync, realpathSync } from 'node:fs';
import { isAbsolute, relative, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const execute = promisify(execFile);
const tasks = new Set(['regression', 'installer']);
const signals = ['SIGINT', 'SIGTERM', 'SIGBREAK'];
const task = process.env.INPUT_TASK;
const key = [process.env.GITHUB_REPOSITORY_ID, process.env.GITHUB_RUN_ID, process.env.GITHUB_RUN_ATTEMPT, task].join('-');
const actionFile = fileURLToPath(import.meta.url);
const controlRoot = process.env.GEOPLATFORM_CI_CONTROL_ROOT || process.env.GITHUB_WORKSPACE;

function inside(root, path) {
  const child = relative(root, path);
  return child !== '..' && !child.startsWith('../') && !child.startsWith('..\\') && !isAbsolute(child);
}

function taskEnvironment() {
  const env = { ...process.env, PYTHONUTF8: '1' };
  for (const name of Object.keys(env)) {
    if (/^ACTIONS_(RUNTIME|RESULTS|CACHE|ID_TOKEN)_/.test(name)
        || /^GITHUB_(OUTPUT|STEP_SUMMARY|ENV|PATH|STATE)$/.test(name)) {
      delete env[name];
    }
  }
  return env;
}

async function runPython(phase) {
  const script = resolve(controlRoot, 'scripts', 'ci', 'run_task.py');
  const args = [
    script, phase, '--task', task, '--task-key', key,
    '--preset', process.env.INPUT_PRESET,
  ];
  if (phase === 'produce') {
    args.push(
      '--source-ref', process.env['INPUT_SOURCE-REF'],
      '--dependency-ref', process.env['INPUT_DEPENDENCY-REF'],
      '--test-assets-ref', process.env['INPUT_TEST-ASSETS-REF'] ?? '',
    );
  }
  const python = process.env.GEOPLATFORM_PYTHON || 'python';
  const { stdout } = await execute(python, args, { env: taskEnvironment(), windowsHide: true });
  return JSON.parse(stdout);
}

async function upload(produced) {
  const sourceRoot = realpathSync(process.env.GEOPLATFORM_CI_SOURCE_ROOT);
  const root = realpathSync(produced.artifact_root);
  if (!inside(sourceRoot, root) || relative(root, resolve(produced.artifact_root)) !== '') {
    throw new Error('Invalid artifact root');
  }
  const files = produced.artifacts.flatMap(({ path, role }) => {
    if (role === 'installer' && process.env.GEOPLATFORM_PUBLIC_INSTALLER_ARTIFACTS !== 'true') {
      return [];
    }
    if ((role === 'summary' && path !== 'ci-summary.json')
        || (role !== 'summary' && (role !== 'installer' || task !== 'installer'))) {
      throw new Error('Invalid artifact role');
    }
    const requested = resolve(root, path);
    const file = realpathSync(requested);
    if (!inside(root, file) || relative(file, requested) !== '' || !lstatSync(requested).isFile()) {
      throw new Error('Invalid artifact file');
    }
    return [file];
  });
  const artifact = await new DefaultArtifactClient().uploadArtifact(key, files, root);
  if (!artifact.id) {
    throw new Error('GitHub did not confirm the artifact');
  }
  return artifact.id;
}

function uploadFailureReason(error) {
  let reason = error instanceof Error ? error.message : String(error);
  for (const name of ['ACTIONS_RUNTIME_TOKEN', 'GEOPLATFORM_SOURCE_TOKEN', 'GITHUB_TOKEN']) {
    const secret = process.env[name];
    if (secret) reason = reason.split(secret).join('[redacted]');
  }
  return reason.replace(/https?:\/\/\S+/g, '[url]').replace(/\s+/g, ' ').slice(0, 1000);
}

async function runProtectedTask() {
  let execution = 'failed';
  let delivery = 'skipped';
  let cleanup = 'failed';
  let cleanupExpected = task === 'installer';
  let artifactId;
  let cancelled = false;
  const cancel = () => { cancelled = true; };
  for (const signal of signals) process.on(signal, cancel);
  try {
    const produced = await runPython('produce');
    if (produced.task_key !== key) {
      throw new Error('Result belongs to another task');
    }
    cleanupExpected = produced.cleanup_expected === true;
    execution = produced.execution === 'success' ? 'success' : 'failed';
    if (!cancelled && produced.artifacts.length) {
      delivery = 'failed';
      const attempts = process.platform === 'darwin' ? 4 : 1;
      for (let attempt = 1; attempt <= attempts; attempt++) {
        if (attempts > 1) console.log(`Artifact upload attempt ${attempt}/${attempts}`);
        try {
          artifactId = await upload(produced);
          delivery = 'success';
          if (attempts > 1) console.log(`Artifact upload attempt ${attempt}/${attempts}: success`);
          break;
        } catch (error) {
          if (attempts === 1) throw error;
          console.error(`Artifact upload attempt ${attempt}/${attempts}: failed: ${uploadFailureReason(error)}`);
          if (attempt === attempts || cancelled) throw error;
          const delay = 5000 * (2 ** (attempt - 1));
          console.log(`Retrying artifact upload in ${delay / 1000} seconds`);
          await new Promise(resolveDelay => setTimeout(resolveDelay, delay));
          if (cancelled) throw error;
        }
      }
    }
  } catch {
    console.error('The task could not finish execution or upload. See the local CMake results.');
  } finally {
    if (cleanupExpected) {
      try {
        const finished = await runPython('finish');
        if (finished.task_key === key && ['success', 'skipped'].includes(finished.cleanup)) {
          cleanup = finished.cleanup;
        }
      } catch {
        console.error('The task cleanup could not be confirmed.');
      }
    } else {
      cleanup = 'skipped';
    }
    for (const signal of signals) process.off(signal, cancel);
  }

  const summary = [
    `Task: ${task}`,
    `Execution: ${execution}`,
    `Upload: ${delivery}`,
    `Cleanup: ${cleanup}`,
  ];
  if (artifactId) summary.push(`Artifact ID: ${artifactId}`);
  if (process.env.GITHUB_STEP_SUMMARY) {
    appendFileSync(process.env.GITHUB_STEP_SUMMARY, summary.join('\n') + '\n');
  }
  if (artifactId && process.env.GITHUB_OUTPUT) {
    appendFileSync(process.env.GITHUB_OUTPUT, `artifact-id=${artifactId}\n`);
  }
  console.log(summary.join('\n'));
  return !cancelled && execution === 'success' && delivery !== 'failed' && cleanup !== 'failed' ? 0 : 1;
}

function launchTask() {
  const macos = process.platform === 'darwin';
  if (!macos && process.platform !== 'win32') {
    throw new Error('Unsupported CMake task platform');
  }
  const launcher = process.env.GEOPLATFORM_PYTHON || (macos ? 'python3' : 'python');
  const script = resolve(controlRoot, 'scripts', 'ci', macos ? 'mac_task.py' : 'run_task.py');
  if (macos) {
    if (!process.env.GEOPLATFORM_CI_SOURCE_ROOT) {
      throw new Error('Configure the protected task source root on this Runner');
    }
    const source = realpathSync(process.env.GEOPLATFORM_CI_SOURCE_ROOT);
    const workspace = realpathSync(controlRoot);
    if (inside(source, workspace) || inside(workspace, source)) {
      throw new Error('The Runner must keep control and product checkouts separate');
    }
  }
  const command = [script, 'run', '--', process.execPath, actionFile, '--inside-task'];
  return new Promise((resolveExit, reject) => {
    const child = spawn(launcher, command, {
      stdio: ['pipe', 'inherit', 'inherit'],
      windowsHide: true,
    });
    const cancel = () => {
      child.stdin.end('cancel\n');
    };
    child.stdin.on('error', () => {});
    for (const signal of signals) process.once(signal, cancel);
    child.once('error', reject);
    child.once('close', (code) => {
      for (const signal of signals) process.off(signal, cancel);
      resolveExit(code ?? 1);
    });
  });
}

try {
  if (!tasks.has(task) || !/^\d+-\d+-\d+-(regression|installer)$/.test(key)) {
    throw new Error('Invalid CMake task or run identity');
  }
  process.exitCode = await (process.argv[2] === '--inside-task' ? runProtectedTask() : launchTask());
} catch (error) {
  console.error(error instanceof Error && !error.code ? error.message : 'Unable to start the protected CMake task.');
  process.exitCode = 1;
}
