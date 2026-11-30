"""Shared CLI/GUI orchestration. Business verification stays in JournalRunner."""

import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import uuid
from pathlib import Path

from journalsystem import JournalSystem
from journal_runner import JournalRunner, load_journal, finish_result
from session_repository import JournalSessionRepository
from journal_display_profile import (WINDOW_PROFILE, process_environment,
                                     validate_preconditions, wait_for_window)


WINDOWS_CASE_TIMEOUT = 180
OWNED_EXIT_GRACE = 5


def _macos_bundle_instance(bundle, deadline, expected_pid):
    """Read LaunchServices identity without launching or changing an application."""
    def query(*arguments):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Timed out waiting for macOS application registration")
        return subprocess.run(["/usr/bin/lsappinfo", *arguments], check=True,
                              capture_output=True, text=True, timeout=min(2, remaining)).stdout

    found = query("-nonames", "find", "bundlepath=" + str(bundle)).strip()
    applications = re.findall(r"ASN:0x[0-9a-fA-F]+-0x[0-9a-fA-F]+:", found)
    if not applications:
        if found:
            raise RuntimeError("Cannot read macOS application registration")
        return None
    owned = []
    for application in applications:
        output = query("-all", "info", "-only", "pid", "-only", "bundlepath",
                       "-only", "executablepath", application)
        identity = {}
        # Read complete identities. The recording application may share the
        # bundle, but only the child PID owned by this session may be activated.
        for match in re.finditer(
                r'(?:^|[,{])\s*"(pid|LSBundlePath|CFBundleExecutablePath)"\s*=\s*("(?:[^"\\]|\\.)*"|[0-9]+)',
                output, re.MULTILINE):
            if match[1] in identity:
                raise RuntimeError("Ambiguous macOS application registration")
            identity[match[1]] = json.loads(match[2])
        if set(identity) != {"pid", "LSBundlePath", "CFBundleExecutablePath"}:
            raise RuntimeError("Incomplete macOS application registration")
        if identity['pid'] == expected_pid:
            owned.append(identity)
        elif len(applications) == 1:
            raise RuntimeError("Registered application is not the owned child")
    if len(owned) > 1:
        raise RuntimeError("Ambiguous macOS application registration for owned PID")
    return owned[0] if owned else None


def _identify_owned_macos_application(process, executable, deadline, *, activate=False):
    """Verify the owned child; only serial replay may activate its exact PID."""
    if (sys.platform != "darwin" or executable.parent.name != "MacOS" or
            executable.parent.parent.name != "Contents" or
            executable.parent.parent.parent.suffix != ".app"):
        return None
    bundle = executable.parent.parent.parent

    def check(identity):
        if process.poll() is not None:
            raise RuntimeError("Test application exited before macOS activation completed")
        if (identity is None or identity["pid"] != process.pid or
                Path(identity["LSBundlePath"]).resolve() != bundle or
                Path(identity["CFBundleExecutablePath"]).resolve() != executable):
            raise RuntimeError("macOS test application PID, bundle or executable does not match")

    while True:
        if process.poll() is not None:
            raise RuntimeError("Test application exited while waiting for macOS registration")
        identity = _macos_bundle_instance(bundle, deadline, process.pid)
        if identity is not None:
            break
        time.sleep(min(0.05, max(0, deadline - time.monotonic())))
    check(identity)
    if activate:
        # setfront targets an existing PID and cannot launch a replacement child.
        subprocess.run(["/usr/bin/lsappinfo", "setfront", "#" + str(process.pid)],
                       check=True, capture_output=True, text=True,
                       timeout=max(0.01, min(2, deadline - time.monotonic())))
        check(_macos_bundle_instance(bundle, deadline, process.pid))
    return {"mechanism": "LaunchServices.setfront" if activate else "LaunchServices.identity", "pid": process.pid,
            "bundlePath": str(bundle)}


def load_application_environment(journal_path):
    """Load optional process setup from the scenario sidecar, not Journal v2."""
    journal_path = Path(journal_path).resolve()
    if journal_path.parent.name != "events":
        return {}
    metadata_path = journal_path.parent.parent / "metadata.json"
    if not metadata_path.is_file():
        return {}
    with metadata_path.open("r", encoding="utf-8") as stream:
        metadata = json.load(stream)
    validate_preconditions(metadata.get("preconditions", {}))
    environment = metadata.get("applicationEnvironment", {})
    if not isinstance(environment, dict):
        raise ValueError("metadata.applicationEnvironment must be an object")
    for key, value in environment.items():
        if (not isinstance(key, str) or not key or "=" in key or "\0" in key or
                not isinstance(value, str) or "\0" in value):
            raise ValueError("metadata.applicationEnvironment requires string keys and values")
    return environment


def _windows_priority_class(process, value=None):
    """Use the owned Popen handle; never identify a process by name or a new PID."""
    import ctypes
    from ctypes import wintypes
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    if value is None:
        query = kernel.GetPriorityClass
        query.argtypes = [wintypes.HANDLE]
        query.restype = wintypes.DWORD
        value = query(int(process._handle))
        if not value:
            raise ctypes.WinError(ctypes.get_last_error())
    else:
        update = kernel.SetPriorityClass
        update.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        update.restype = wintypes.BOOL
        if not update(int(process._handle), value):
            raise ctypes.WinError(ctypes.get_last_error())
    return value


def _terminate_owned_application(process, result, *, timeout=OWNED_EXIT_GRACE):
    # A BelowNormal launcher passes its class to children. Under parallel load,
    # low-priority Ready threads can delay even TerminateProcess completion.
    # Normalize only this exiting child, without changing replay scheduling.
    original = None
    if sys.platform == "win32":
        evidence = result.setdefault("applicationTerminationPriority", {})
        try:
            current = _windows_priority_class(process)
            evidence["originalClass"] = current
            if current in (0x40, 0x4000):  # IDLE, BELOW_NORMAL
                _windows_priority_class(process, 0x20)  # NORMAL; never HIGH/REALTIME
                original = current
                evidence["temporaryClass"] = 0x20
        except Exception as exc:
            # Priority adjustment is best effort; termination and its exit
            # check still run and retain failures.
            evidence["error"] = str(exc)
    try:
        process.terminate()
        process.wait(timeout=timeout)
    finally:
        if original is not None and process.poll() is None:
            try:
                _windows_priority_class(process, original)
                evidence["restoredClass"] = original
            except Exception as exc:
                result.setdefault("cleanupErrors", []).append(
                    f"Owned process priority restoration: {exc}")


class JournalExecutionSession:
    def __init__(self, *, cancel_event=None, progress=None, log=None):
        self.cancel_event = cancel_event
        self.progress = progress
        self.log = log

    def run(self, journal_path, *, application=None, host="127.0.0.1", port=0,
            output_dir=None, keep_app=False, startup_timeout=30, progress=None, log=None,
            environment_overrides=None, comparisons=None, validate=True, native_window=False,
            capture_signals=False, capture_ready_checkpoints=False):
        if native_window and (validate or not application):
            raise ValueError("native_window requires an owned application and validate=False")
        case_deadline = (time.monotonic() + WINDOWS_CASE_TIMEOUT
                         if sys.platform == "win32" and application and not keep_app else None)
        progress = progress if progress is not None else self.progress
        log = log if log is not None else self.log
        journal_path = Path(journal_path).resolve()
        document = load_journal(journal_path)  # Freeze input before launching.
        application_environment = load_application_environment(journal_path)
        if environment_overrides is not None and not application:
            raise ValueError("environment_overrides requires launching a new test application")
        if application_environment and not application:
            raise ValueError("Scenario applicationEnvironment requires launching an application")
        output = Path(output_dir).resolve() if output_dir else None
        if output is not None and output.exists():
            raise FileExistsError(f"Output directory already exists: {output}")
        output_ready = False
        paths = None
        client = JournalSystem(request_timeout=10, request_deadline=case_deadline)
        process = None
        activation = None
        stream = None
        handshake = False
        result = {"results": [], "journalPath": document["journalPath"],
                  "journalSha256": document["journalSha256"],
                  "totalEntries": len(document["entries"])}
        emit = log or (lambda message: None)
        try:
            if self.cancel_event is not None and self.cancel_event.is_set():
                raise InterruptedError("Replay cancelled by caller")
            if application:
                if host != "127.0.0.1":
                    raise ValueError("Launching a local test app requires host 127.0.0.1")
                executable = Path(application).resolve(strict=True)
                if not executable.is_file():
                    raise ValueError("Application must be an executable file, not an .app directory")
                # Reserve an available port; the existing replay identity handshake
                # below also prevents sending commands to a different app instance.
                with socket.socket() as reservation:
                    reservation.bind((host, port))
                    port = reservation.getsockname()[1]
                replay_id = uuid.uuid4().hex
                command = [str(executable), "--ghost-port", str(port),
                           "--journal-replay-id", replay_id]
                inherited = os.environ.copy()
                inherited.pop("GPLATFORM_JOURNAL_PRINTER_FIXTURE", None)
                environment = process_environment(inherited, application_environment,
                                                  environment_overrides=environment_overrides)
                if environment_overrides is not None:
                    result["environmentOverrides"] = dict(environment_overrides)
                environment["GPLATFORM_JOURNAL_SESSION"] = "1"
                if sys.platform == "darwin":
                    # Ignore ambient/scenario focus settings: the batch owns
                    # whether this child may activate the shared desktop.
                    background = (environment_overrides or {}).get(
                        "QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM") == "1"
                    if background:
                        environment["QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM"] = "1"
                    else:
                        # Cocoa tests emptiness, so even "0" would disable activation.
                        environment.pop("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", None)
                if sys.platform == "win32" and output is not None and not keep_app:
                    # Keep stdout in the owned result directory from launch.
                    # A Windows reader can keep the log open after the app exits.
                    output = JournalSessionRepository().create_playback(output)
                    output_ready = True
                    stream = (output / "application.log").open("xb")
                else:
                    # Without a known final log location, consult journal.paths
                    # after launch instead of guessing from the caller's cwd.
                    stream = tempfile.NamedTemporaryFile(mode="wb", prefix="journal-startup-",
                                                         suffix=".log", delete=False)
                emit(f"启动独立测试实例，Journal 端口 {port}")
                deadline = time.monotonic() + startup_timeout
                if case_deadline is not None:
                    deadline = min(deadline, case_deadline)
                process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT,
                                           env=environment)
                last_error = "Journal service is not listening"
                while time.monotonic() < deadline:
                    if self.cancel_event is not None and self.cancel_event.is_set():
                        raise InterruptedError("Replay cancelled by caller")
                    if process.poll() is not None:
                        raise RuntimeError(f"Application exited during startup: {process.returncode}")
                    try:
                        client.connect(host, port, timeout=min(0.5, max(0.01, deadline-time.monotonic())))
                        break
                    except OSError as exc:
                        last_error = str(exc)
                        time.sleep(min(0.05, max(0, deadline-time.monotonic())))
                else:
                    raise TimeoutError(f"Application startup timed out: {last_error}")
                activation = _identify_owned_macos_application(process, executable, deadline,
                    activate=environment.get("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM") != "1")
                if activation is not None:
                    emit(f"已核对本会话的 macOS 测试实例，PID {process.pid}，{activation['mechanism']}")
                params = {"replayId": replay_id, "resume": True}
                if not native_window:
                    params["windowProfile"] = WINDOW_PROFILE
                response = client.request("journal.replay.begin", params,
                    timeout=min(3.0, max(0.01, deadline-time.monotonic())))
                if response.get("status") != "ready" or response.get("replayId") != replay_id:
                    raise RuntimeError("Application startup identity/readiness mismatch")
                handshake = True
            else:
                if not port:
                    raise ValueError("Attaching to an existing app requires --port")
                client.connect(host, port)
                # Existing instances enter the same application-owned replay
                # lifecycle as GUI playback, including its restart/ready barrier.
                client.begin_replay(timeout=startup_timeout, window_profile=WINDOW_PROFILE)
                handshake = True
            actual_window = (client.window_info(WINDOW_PROFILE["window"]) if native_window
                             else wait_for_window(client))
            paths = client.paths()
            if not output_ready:
                output = JournalSessionRepository(playbacks=paths["playbacks"]).create_playback(output)
                output_ready = True
            emit("Journal 已连接；开始执行文件（不再请求应用重启）")
            result = JournalRunner(client, comparisons=comparisons).run(
                document, output_dir=output, progress=progress, validate=validate,
                cancel_event=self.cancel_event,
                terminate_disconnected_app=case_deadline is not None,
                **({"capture_ready_checkpoints": True} if capture_ready_checkpoints else {}),
                **({"capture_signals": True} if capture_signals else {}))
            if environment_overrides is not None:
                result["environmentOverrides"] = dict(environment_overrides)
            if not native_window:
                result["windowProfile"] = WINDOW_PROFILE
            result["actualWindow"] = actual_window
            if activation is not None:
                result["applicationRegistration"] = activation
            if handshake and client.client is not None:
                client.end_replay()
                handshake = False
        except Exception as exc:
            result.update(success=False, acceptance="failed", error=str(exc))
            emit(f"测试失败：{exc}")
        finally:
            if case_deadline is not None and time.monotonic() >= case_deadline:
                result.update(success=False, acceptance="failed", caseTimedOut=True,
                              error=f"Windows Journal case timed out after {WINDOWS_CASE_TIMEOUT} seconds")
                client.disconnect()
            if handshake:
                if client.client is None and process is not None and not keep_app:
                    # No usable connection remains; the owned child is
                    # terminated and its exit checked below.
                    result["replayCleanup"] = "owned-process-termination"
                else:
                    try:
                        client.end_replay()
                    except Exception as exc:
                        result.setdefault("cleanupErrors", []).append(str(exc))
            client.disconnect()
            if process is not None:
                result["applicationPid"] = process.pid
                process.poll()
                if process.returncode is not None:
                    result.update(success=False, acceptance="failed",
                                  error=f"Test application exited unexpectedly: {process.returncode}")
                elif not keep_app:
                    # Only this session's child process. Never search/kill user PIDs.
                    cleanup_timeout = OWNED_EXIT_GRACE
                    if case_deadline is not None:
                        # Windows can take longer to finish TerminateProcess
                        # under batch load. Use the remaining case budget,
                        # or give a timed-out case a short exit grace period.
                        cleanup_timeout = max(cleanup_timeout, case_deadline - time.monotonic())
                    try:
                        _terminate_owned_application(process, result, timeout=cleanup_timeout)
                    except (OSError, subprocess.TimeoutExpired) as exc:
                        result.setdefault("cleanupErrors", []).append(str(exc))
                result["applicationExitCode"] = process.poll()
                result["applicationKeptOpen"] = result["applicationExitCode"] is None
            if not output_ready:
                try:
                    if output is None:
                        output = Path(tempfile.mkdtemp(prefix="journal-startup-failed-"))
                    else:
                        output.mkdir(parents=True, exist_ok=False)
                except OSError as exc:
                    # Do not overwrite an existing/partially written result. Keep
                    # diagnostics even when the chosen destination is unavailable.
                    result["outputError"] = f"{output}: {exc}"
                    output = Path(tempfile.mkdtemp(prefix="journal-startup-failed-"))
                emit(f"测试未正常完成；诊断保存到：{output}")
            if stream:
                stream.close()
                startup_log = Path(stream.name)
                application_log = output / "application.log"
                # Copy through an independent descriptor: a retained child may
                # still be writing, so never seek its stdout file descriptor.
                if startup_log != application_log:
                    shutil.copyfile(startup_log, application_log)
                if result.get("applicationKeptOpen"):
                    result["applicationLiveLogPath"] = stream.name
                    emit(f"测试实例仍在运行；后续日志：{stream.name}")
                elif startup_log != application_log:
                    # Windows descendants can release an inherited log handle
                    # shortly after the owned application has exited.
                    deadline = time.monotonic() + 5
                    while True:
                        try:
                            startup_log.unlink()
                            break
                        except OSError as exc:
                            if (getattr(exc, "winerror", None) == 32 and
                                    time.monotonic() < deadline):
                                time.sleep(0.02)
                                continue
                            result.setdefault("cleanupErrors", []).append(
                                f"Startup log cleanup: {exc}")
                            result["applicationLiveLogPath"] = stream.name
                            break
                result["applicationLogPath"] = str(application_log)
                # Surface diagnostics without interpreting business data or
                # silently changing the caller's declared verification criteria.
                with application_log.open("rb") as app_log:
                    result["applicationErrorLines"] = sum(b"[error]" in line.lower() for line in app_log)
                if result["applicationErrorLines"]:
                    emit(f"应用日志有 {result['applicationErrorLines']} 行 error；请检查 {result['applicationLogPath']}")
            if result.get("cleanupErrors"):
                result.update(success=False, acceptance="failed")
            result["sessionPath"] = str(output)
            result["outputPath"] = str(output)
            if application:
                result["applicationPath"] = str(Path(application).resolve())
            if paths is not None:
                result["journalPaths"] = paths
            result["port"] = port
            finish_result(result)
            if paths is not None:
                try:
                    JournalSessionRepository(playbacks=paths['playbacks']).remember_result(output)
                except OSError as exc:
                    emit(f'无法记录最近结果入口：{exc}')
            emit(f"执行结果：{result['acceptance']}；报告：{result['reportPath']}")
        return result
