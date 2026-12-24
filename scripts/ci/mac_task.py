"""Hold the existing physical Mac lease across execution, upload and finish."""

import os
from pathlib import Path
import signal
import subprocess
import sys
import threading


def main():
    if sys.platform != 'darwin' or sys.argv[1:3] != ['run', '--'] or not sys.argv[3:]:
        raise ValueError('Expected a Mac protected task')
    sys.path.insert(0, str(Path(os.environ['GEOPLATFORM_MAC_OWNERSHIP_ROOT']).resolve(strict=True)))
    from run_ownership import mac_lease, owned_popen

    with mac_lease(os.environ['GEOPLATFORM_MACHINE_BUILD_LOCK']) as env:
        task = owned_popen(sys.argv[3:], env=env)

        def cancel(*_):
            # Node completes its existing upload/finish protocol on cancellation.
            # Only this exact owned child receives a signal.
            if task.poll() is None:
                try:
                    task.send_signal(signal.SIGINT)
                except ProcessLookupError:
                    pass

        def cancellation_input():
            if sys.stdin.readline().strip() == 'cancel':
                cancel()

        for signo in (signal.SIGINT, signal.SIGTERM):
            signal.signal(signo, cancel)
        threading.Thread(target=cancellation_input, daemon=True).start()
        return task.wait()


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, KeyError, subprocess.SubprocessError):
        raise SystemExit('The protected Mac task could not finish; inspect local task receipts.')
