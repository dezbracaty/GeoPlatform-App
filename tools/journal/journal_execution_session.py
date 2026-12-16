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
    """Verify the owned child; foreground replay may activate only its exact PID."""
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


def _child_environment(inherited, scenario, *, environment_overrides=None):
    environment = dict(inherited)
    environment.update(scenario)
    # Preserve native scaling by default. A caller may explicitly configure
    # its test child after ambient/scenario scaling overrides are cleared.
    for key in ("QT_DEVICE_PIXEL_RATIO", "QT_AUTO_SCREEN_SCALE_FACTOR", "QT_FONT_DPI",
                "QT_SCALE_FACTOR", "QT_SCREEN_SCALE_FACTORS", "QT_ENABLE_HIGHDPI_SCALING",
                "QT_SCALE_FACTOR_ROUNDING_POLICY"):
        environment.pop(key, None)
    if environment_overrides is not None:
        if not isinstance(environment_overrides, dict):
            raise ValueError("environment_overrides must be an object")
        for key, value in environment_overrides.items():
            if (not isinstance(key, str) or not key or "=" in key or "\0" in key or
                    not isinstance(value, str) or "\0" in value):
                raise ValueError("environment_overrides requires valid string keys and values")
        if sys.platform == "win32" and "GPLATFORM_CONFIG_ROOT" in environment_overrides:
            # Windows environment variable names are case-insensitive.
            environment = {key: value for key, value in environment.items()
                           if key.upper() not in environment_overrides}
        environment.update(environment_overrides)
    return environment


def load_application_environment(scenario_directory):
    """Load optional process setup for the scenario supplied by the caller."""
    if scenario_directory is None:
        return {}
    metadata_path = Path(scenario_directory) / "metadata.json"
    if not metadata_path.is_file():
        return {}
    with metadata_path.open("r", encoding="utf-8") as stream:
        metadata = json.load(stream)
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


def _terminate_owned_application(process, result):
    # A BelowNormal launcher passes its class to children. Under parallel load,
    # low-priority Ready threads can delay even TerminateProcess completion.
    # Normalize only this exiting child, without changing replay scheduling.
    original = None
    windows = sys.platform == "win32"
    if windows:
        evidence = result.setdefault("applicationTerminationPriority", {})
        try:
            current = _windows_priority_class(process)
            evidence["originalClass"] = current
            if current in (0x40, 0x4000):  # IDLE, BELOW_NORMAL
                _windows_priority_class(process, 0x20)  # NORMAL; never HIGH/REALTIME
                original = current
                evidence["temporaryClass"] = 0x20
        except Exception as exc:
            # Priority adjustment is best effort; the existing termination and
            # its strict five-second exit check still run and retain failures.
            evidence["error"] = str(exc)
    started = time.monotonic()
    if windows:
        termination = result.setdefault("applicationTermination", {})
    try:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            if not windows:
                raise
            # Windows termination is asynchronous. Wait on the same process handle
            # while pending I/O is being cancelled, before collecting evidence.
            termination["initialWaitTimedOut"] = True
            process.wait(timeout=15)
    finally:
        if windows:
            termination["elapsedMs"] = round((time.monotonic() - started) * 1000)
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
            environment_overrides=None, comparisons=None, validate=True,
            capture_signals=False, replay_timeout=None, journal_source=None, scenario_directory=None):
        progress = progress if progress is not None else self.progress
        log = log if log is not None else self.log
        journal_path = Path(journal_path).resolve()
        # Freeze input before launching. Signal capture only executes business operations.
        document = load_journal(journal_path, source=journal_source,
                                **({"validate_checkpoints": False} if capture_signals else {}))
        application_environment = load_application_environment(scenario_directory)
        if environment_overrides is not None and not application:
            raise ValueError("environment_overrides requires launching a new test application")
        if application_environment and not application:
            raise ValueError("Scenario applicationEnvironment requires launching an application")
        output = Path(output_dir).resolve() if output_dir else None
        if output is not None and output.exists():
            raise FileExistsError(f"Output directory already exists: {output}")
        output_ready = False
        paths = None
        client = JournalSystem(request_timeout=10)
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
                environment = _child_environment(inherited, application_environment,
                                                 environment_overrides=environment_overrides)
                if environment_overrides is not None:
                    result["environmentOverrides"] = dict(environment_overrides)
                environment["GPLATFORM_JOURNAL_SESSION"] = "1"
                environment.pop("GPLATFORM_JOURNAL_USE_DESKTOP_SLICER_CONFIG", None)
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
                # The app owns its Journal location. Buffer startup output until
                # journal.paths is available; never guess it from the caller's cwd.
                stream = tempfile.NamedTemporaryFile(mode="wb", prefix="journal-startup-", suffix=".log", delete=False,
                                                     dir=(environment_overrides or {}).get('TMPDIR'))
                emit(f"启动独立测试实例，Journal 端口 {port}")
                deadline = time.monotonic() + startup_timeout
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
                response = client.request("journal.replay.begin", params,
                    timeout=min(3.0, max(0.01, deadline-time.monotonic())))
                if response.get("status") != "ready" or response.get("replayId") != replay_id:
                    raise RuntimeError("Application startup identity/readiness mismatch")
                handshake = True
            else:
                if not port:
                    raise ValueError("Attaching to an existing app requires --port")
                client.connect(host, port)
                client.begin_replay(timeout=startup_timeout)
                handshake = True
            paths = client.paths()
            output = JournalSessionRepository(playbacks=paths["playbacks"]).create_playback(output)
            output_ready = True
            emit("Journal 已连接；开始执行文件（不再请求应用重启）")
            result = JournalRunner(client, comparisons=comparisons).run(
                document, output_dir=output, progress=progress, validate=validate,
                cancel_event=self.cancel_event,
                **({"capture_signals": True} if capture_signals else {}),
                **({"timeout": replay_timeout} if replay_timeout is not None else {}))
            if environment_overrides is not None:
                result["environmentOverrides"] = dict(environment_overrides)
            if activation is not None:
                result["applicationRegistration"] = activation
            if handshake and client.client is not None:
                client.end_replay()
                handshake = False
        except Exception as exc:
            result.update(success=False, acceptance="failed", error=str(exc))
            emit(f"测试失败：{exc}")
        finally:
            if handshake:
                if client.client is None and process is not None and not keep_app:
                    # An interrupted opt-in probe closes its partial stream.
                    # The owned child is still terminated/waited below; there
                    # is no live connection on which to end the replay.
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
                    try:
                        _terminate_owned_application(process, result)
                    except (OSError, subprocess.TimeoutExpired) as exc:
                        result.setdefault("cleanupErrors", []).append(str(exc))
                result["applicationExitCode"] = process.poll()
                result["applicationKeptOpen"] = result["applicationExitCode"] is None
                cancel_connection_error = result.get("scriptCancelConnectionError")
                if cancel_connection_error and not keep_app and not result["applicationKeptOpen"]:
                    # Confirmed process exit already ended the script and released its writer.
                    errors = result["cleanupErrors"]
                    errors.remove(cancel_connection_error)
                    if not errors:
                        del result["cleanupErrors"]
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
                # Copy through an independent descriptor: a retained child may
                # still be writing, so never seek its stdout file descriptor.
                shutil.copyfile(stream.name, output / "application.log")
                if result.get("applicationKeptOpen"):
                    result["applicationLiveLogPath"] = stream.name
                    emit(f"测试实例仍在运行；后续日志：{stream.name}")
                else:
                    # Windows descendants can release an inherited log handle
                    # shortly after the owned application has exited.
                    deadline = time.monotonic() + 5
                    while True:
                        try:
                            Path(stream.name).unlink()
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
                result["applicationLogPath"] = str(output / "application.log")
                # Surface diagnostics without interpreting business data or
                # silently changing the caller's declared verification criteria.
                with (output / "application.log").open("rb") as app_log:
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
                    # An attached replay is discoverable through the application's index.
                    # An owned run with a result scope indexes that scope.
                    owned_output = process is not None and output_dir is not None
                    playbacks = output.parent if owned_output else paths["playbacks"]
                    JournalSessionRepository(playbacks=playbacks).remember_result(output)
                except OSError as exc:
                    emit(f'无法记录最近结果入口：{exc}')
            emit(f"执行结果：{result['acceptance']}；报告：{result['reportPath']}")
        return result
