#!/usr/bin/env python3
"""Serve the Journal workbench on the computer that runs GPlatform."""
import argparse
from collections import OrderedDict
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from ipaddress import IPv4Address, IPv4Network
import json
import mimetypes
import os
from pathlib import Path
import socket
import subprocess
import sys
import threading
from urllib.parse import parse_qs, quote, urlsplit
import webbrowser

from journal_workbench import JournalWorkbench, WorkbenchError, DEFAULT_PARALLELISM
from run_acceptance import update_run_summary, write_json
from session_repository import JOURNAL_FILENAME

WEB = Path(__file__).resolve().parent / 'web'
LOCAL_NETWORKS = tuple(map(IPv4Network, ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')))
REGRESSION_SKIP_RETURN_CODE = 77  # Preserve a diagnostic skip while CTest fails the formal run.


class WorkbenchServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address, workbench):
        self.workbench = workbench
        self.listen_host = address[0].lower()
        self.command_lock = threading.Lock()
        self.commands = OrderedDict()
        super().__init__(address, WorkbenchHandler)

class WorkbenchHandler(BaseHTTPRequestHandler):
    server_version = 'JournalWorkbench/1'
    protocol_version = 'HTTP/1.1'

    def setup(self):
        super().setup()
        self.connection.settimeout(15)

    def log_message(self, format, *args):
        # Never log access codes, cookies or filesystem query parameters.
        if getattr(self, 'command', '') == 'GET' and urlsplit(getattr(self, 'path', '/')).path in ('/api/state', '/api/result'):
            return
        print(self.address_string(), getattr(self, 'command', 'request'),
            urlsplit(getattr(self, 'path', '/')).path, flush=True)

    def _send(self, code, body, content_type='application/json; charset=utf-8', headers=None):
        if not isinstance(body, bytes):
            body = json.dumps(body, ensure_ascii=False).encode('utf8')
        self.send_response(code)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Referrer-Policy', 'no-referrer')
        self.send_header('Content-Security-Policy', "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' blob:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'")
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass  # Closing a browser never cancels a machine-owned task.

    def _local_request(self):
        peer = IPv4Address(self.client_address[0])
        if not peer.is_loopback and not any(peer in network for network in LOCAL_NETWORKS):
            return False
        # Validate the HTTP name as well as the socket peer to reject DNS rebinding.
        local_ip, port = self.connection.getsockname()
        hosts = {local_ip, self.server.listen_host} - {'', '0.0.0.0'}
        if IPv4Address(local_ip).is_loopback:
            hosts.add('localhost')
        host = self.headers.get('Host', '').lower()
        return host in hosts or host in {f'{name}:{port}' for name in hosts}

    def _origin_allowed(self):
        origin = self.headers.get('Origin')
        return origin is None or origin == 'http://' + self.headers.get('Host', '')

    def do_GET(self):
        if not self._local_request():
            self._send(403, dict(error='请通过本机或受信任的局域网地址访问工作台'))
            return
        parsed = urlsplit(self.path)
        if not parsed.path.startswith('/api/'):
            files = {'/': ('index.html', 'text/html; charset=utf-8'),
                '/index.html': ('index.html', 'text/html; charset=utf-8'),
                '/app.js': ('app.js', 'text/javascript; charset=utf-8'),
                '/app.css': ('app.css', 'text/css; charset=utf-8')}
            entry = files.get(parsed.path)
            if entry is None:
                self._send(404, dict(error='页面不存在'))
                return
            try:
                self._send(200, (WEB / entry[0]).read_bytes(), entry[1])
            except OSError:
                self._send(503, dict(error='网页资源未安装'))
            return
        args = parse_qs(parsed.query)
        value = lambda key: args.get(key, [''])[0]
        workbench = self.server.workbench
        try:
            if parsed.path == '/api/state':
                self._send(200, workbench.state())
            elif parsed.path == '/api/result':
                self._send(200, workbench.result(value('id')))
            elif parsed.path == '/api/record/export':
                name, document = workbench.record_export(value('id'))
                self._send(200, document, 'application/octet-stream', {
                    'Content-Disposition': "attachment; filename=Journal.gpjournal; filename*=UTF-8''" + quote(name),
                })
            elif parsed.path == '/api/artifact':
                path = workbench.artifact(value('run'), value('path'))
                image = path.suffix.lower() in ('.png', '.jpg', '.jpeg', '.webp')
                content_type = mimetypes.guess_type(path.name)[0] if image else 'application/octet-stream'
                self._send(200, path.read_bytes(), content_type or 'application/octet-stream',
                    None if image else {'Content-Disposition': 'attachment'})
            else:
                self._send(404, dict(error='接口不存在'))
        except FileNotFoundError as exc:
            self._send(404, dict(error=str(exc)))
        except (WorkbenchError, ValueError, KeyError, OSError) as exc:
            self._send(400, dict(error=str(exc)))

    def do_POST(self):
        if not self._local_request() or not self._origin_allowed():
            self._send(403, dict(error='请求来源与工作台不一致'))
            self.close_connection = True
            return
        try:
            length = int(self.headers.get('Content-Length', '0'))
            if not 0 < length <= 65536:
                raise WorkbenchError('请求大小无效')
            if self.headers.get_content_type() != 'application/json':
                raise WorkbenchError('请求必须为 JSON')
            data = json.loads(self.rfile.read(length))
            if not isinstance(data, dict):
                raise WorkbenchError('请求必须为 JSON 对象')
        except (ValueError, OSError) as exc:
            self._send(400, dict(error=str(exc)))
            self.close_connection = True
            return
        path = urlsplit(self.path).path
        if path == '/api/login':
            # Older scripts may still call this endpoint and read a cookie.
            self._send(200, dict(ok=True), headers={'Set-Cookie':
                'journal_session=local; HttpOnly; SameSite=Strict; Path=/'})
            return
        w = self.server.workbench
        operations = {'/api/config': lambda: w.configure(data), '/api/run': lambda: w.run(data),
            '/api/pause': w.pause, '/api/resume': w.resume, '/api/cancel': w.cancel,
            '/api/record/reconnect': w.reconnect_recording, '/api/record/start': lambda: w.record_start(data),
            '/api/record/checkpoint': lambda: w.record_checkpoint(data),
            '/api/record/stop': lambda: w.record_stop(data),
            '/api/record/replay': lambda: w.record_replay(data), '/api/review': lambda: w.review(data),
            '/api/result/open': lambda: w.open_result(data)}
        if path not in operations:
            self._send(404, dict(error='接口不存在'))
            return
        command = data.get('commandId')
        if not isinstance(command, str) or not 1 <= len(command) <= 100:
            self._send(400, dict(error='缺少操作标识，请刷新网页'))
            return
        fingerprint = json.dumps([path, data], sort_keys=True, ensure_ascii=False)
        with self.server.command_lock:
            previous = self.server.commands.get(command)
            if previous:
                if previous[0] != fingerprint:
                    self._send(409, dict(error='操作标识已用于另一个请求'))
                else:
                    self._send(previous[1], previous[2])
                return
            try:
                result = operations[path]()
                response, code = dict(ok=True, **(result or {})), 202
            except (ValueError, OSError, KeyError, TypeError) as exc:
                response, code = dict(error=str(exc)), 409
            self.server.commands[command] = (fingerprint, code, response)
            while len(self.server.commands) > 256:
                self.server.commands.popitem(last=False)
            self._send(code, response)


def skip_empty_regression(workbench):
    application = workbench.application
    if not application or not Path(application).is_file() or not os.access(application, os.X_OK):
        raise WorkbenchError('Regression requires an executable App file')
    if os.name == 'nt':
        import ctypes
        binary_type = ctypes.c_uint32()
        if (not ctypes.windll.kernel32.GetBinaryTypeW(ctypes.c_wchar_p(application), ctypes.byref(binary_type))
                or binary_type.value not in (0, 6)):  # SCS_32BIT_BINARY, SCS_64BIT_BINARY
            raise WorkbenchError('Regression requires a Windows executable App file')
    # The CTest fixture verifies the checkout. An apparent empty selection must
    # also never hide tracked scene inputs missing from its working directory.
    assets = workbench.assets
    if not (assets / '.git').exists() or subprocess.run([
            'git', '-C', str(assets), 'diff', '--quiet', 'HEAD', '--',
            f':(glob)scenarios/**/{JOURNAL_FILENAME}', ':(glob)scenarios/*/metadata.json',
    ]).returncode:
        raise WorkbenchError('Cannot verify empty regression selection against the TestAssets checkout')
    _, output = workbench._allocate_result()
    output.mkdir(parents=True, exist_ok=False)
    summary = dict(schemaVersion=1, applicationPath=application, assetsRoot=str(assets),
                   selectionScope='all', plannedCases=[], cases=[])
    update_run_summary(summary)
    summary.update(status='skipped', executionStatus='skipped', skipReason='no_scenarios')
    write_json(output / 'summary.json', summary)
    print(f'Journal skipped (no_scenarios): no active scenarios in {assets / "scenarios"}; '
          'planned=0, executed=0', flush=True)
    return output


def _journal_passed(summary, assets, *, expected_cases=None, full=True):
    if not isinstance(summary, dict):
        return False
    planned, cases = summary.get("plannedCases"), summary.get("cases")
    if (summary.get("assetsRoot") != str(assets)
            or type(summary.get("schemaVersion")) is not int or summary["schemaVersion"] != 1
            or any(summary.get(key) for key in ("candidateCollection", "cancelled", "error", "cleanupError"))
            or summary.get("notRunCases") != [] or not isinstance(planned, list)
            or not isinstance(cases, list) or not planned):
        return False
    if full and summary.get("selectionScope") != "all":
        return False
    if not full and summary.get("selectionScope") not in ("all", "explicit"):
        return False
    if expected_cases is not None and planned != expected_cases:
        return False
    for field, rows in (("plannedCaseCount", planned), ("completedCaseCount", cases)):
        if type(summary.get(field)) is not int or summary[field] != len(rows):
            return False
    return (summary.get("status") == "passed" and summary.get("executionStatus") == "passed"
            and "skipReason" not in summary and summary.get("runComplete") is True
            and all(isinstance(name, str) and name for name in planned)
            and len(set(planned)) == len(planned) == len(cases)
            and all(isinstance(row, dict) and row.get("id") == name and row.get("status") == "passed"
                    for name, row in zip(planned, cases)))

def run_regression(workbench):
    selected = os.environ.get('GPLATFORM_REGRESSION_CASES', '') if sys.platform == 'darwin' else ''
    request = {'compactEvidence': True}
    if selected:
        request['cases'] = selected.split(',')
    expected_cases = request['cases'] if selected else [case['id'] for case in workbench.cases]
    try:
        if not selected and not workbench.cases:
            output = skip_empty_regression(workbench)
            code = REGRESSION_SKIP_RETURN_CODE
        else:
            workbench.run(request, full_regression=not bool(selected))
            while workbench.worker.is_alive():
                workbench.worker.join(.25)
            task = workbench.task
            output = Path(task['output'])
            if task.get('error'):
                print(task['error'], flush=True)
            summary = task.get('summary', {})
            code = 0 if (task['state'] == 'completed' and _journal_passed(
                summary, workbench.assets, expected_cases=expected_cases, full=not bool(selected))) else 1
    finally:
        workbench.close()
    if receipt := os.environ.get('GPLATFORM_CI_JOURNAL_RECEIPT'):
        path = Path(receipt)
        temporary = path.with_suffix('.json.tmp')
        session = output.resolve(strict=True)
        summary_bytes = (session / 'summary.json').read_bytes()
        full_passed = (code == 0 and not selected and _journal_passed(
            json.loads(summary_bytes), workbench.assets, expected_cases=expected_cases))
        data = {'task_key': os.environ.get('GPLATFORM_CI_TASK_KEY'), 'session': session.as_posix(),
                'full_passed': full_passed,
                'summary_sha256': hashlib.sha256(summary_bytes).hexdigest()}
        temporary.write_text(json.dumps(data) + '\n', encoding='utf-8')
        temporary.replace(path)
    print('Journal report: ' + str(output), flush=True)
    return code


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--application', type=Path, help='A 电脑上的 GPlatform 可执行文件')
    parser.add_argument('--app-root', type=Path, help='包含 tests/TestAssets 的 App 源码目录')
    parser.add_argument('--assets', type=Path, help='显式测试资产目录，默认使用 App 的 tests/TestAssets')
    parser.add_argument('--exports', type=Path, help='可选导出目录；默认在执行电脑的系统临时目录中为每次回放创建独立目录')
    parser.add_argument('--output-root', type=Path, help='回放结果保存目录')
    parser.add_argument('--parallelism', type=int, default=DEFAULT_PARALLELISM, help='默认同时回放的场景数（正整数，默认3）')
    parser.add_argument('--listen', default='127.0.0.1', help='本机默认127.0.0.1；局域网访问指定受信任网卡的 IPv4 地址')
    parser.add_argument('--port', type=int, default=8765, help='网页服务端口；不同于 GPlatform 的 Journal 端口')
    parser.add_argument('--token', help=argparse.SUPPRESS)  # Legacy launch scripts.
    parser.add_argument('--no-browser', action='store_true')
    parser.add_argument('--regression', action='store_true', help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.parallelism < 1:
        parser.error('并行数量必须为正整数')
    try:
        workbench = JournalWorkbench(args.application, args.app_root, args.exports, assets=args.assets,
                                     output_root=args.output_root, parallelism=args.parallelism)
    except WorkbenchError as exc:
        parser.error(str(exc))
    # Only one workbench may own this application/session repository at a time.
    lock_path = workbench.repository.recordings / '.workbench.lock'
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    lock_file = lock_path.open('a+b')
    try:
        if os.name == 'nt':
            import msvcrt
            lock_file.seek(0)
            lock_file.write(b'0')
            lock_file.flush()
            lock_file.seek(0)
            msvcrt.locking(lock_file.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(lock_file, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        parser.error('此电脑已经启动 Journal 工作台，请使用现有服务')
    server = WorkbenchServer((args.listen, args.port), workbench)
    port = server.server_address[1]
    local = f'http://{args.listen if args.listen not in ("0.0.0.0", "") else "127.0.0.1"}:{port}'
    if args.regression:
        # CTest on Windows may decode child output with the local code page.
        print('Journal Server: ' + local, flush=True)
        serving = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': .25})
        serving.start()
        try:
            return run_regression(workbench)
        except WorkbenchError as exc:
            parser.error(str(exc))
        finally:
            server.shutdown()
            serving.join()
            server.server_close()
            lock_file.close()
    print('Journal 工作台（执行电脑：' + socket.gethostname() + '）', flush=True)
    print('本机访问：' + local, flush=True)
    if args.listen != '127.0.0.1':
        try:
            addresses = sorted({item[4][0] for item in socket.getaddrinfo(socket.gethostname(), port,
                socket.AF_INET, socket.SOCK_STREAM) if not item[4][0].startswith('127.')})
        except OSError:
            addresses = []
        for address in addresses:
            print(f'其他电脑访问：http://{address}:{port}', flush=True)
        if not addresses:
            print(f'其他电脑访问：http://<此电脑局域网IP>:{port}', flush=True)
    print('关闭网页不会停止任务。结束录制后按 Ctrl+C 停止服务。', flush=True)
    if not args.no_browser:
        webbrowser.open(local)
    while True:
        try:
            server.serve_forever(poll_interval=.25)
        except KeyboardInterrupt:
            try:
                workbench.close()
            except WorkbenchError as exc:
                print(str(exc), flush=True)
                continue
            break
    server.server_close()
    lock_file.close()


if __name__ == '__main__':
    raise SystemExit(main())
