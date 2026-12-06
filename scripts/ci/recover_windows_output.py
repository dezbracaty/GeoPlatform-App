"""Independent runner recovery. Schedule once at startup and every 15 minutes."""
import argparse
import json
from pathlib import Path
import sys
import time

APP = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(APP / 'tools'))
from acceptance_artifacts import write_receipt
from output_scope import SCAN_SECONDS, absolute_directory, lock_file, recover_output


def scan(root):
    root = absolute_directory(root)
    registry = absolute_directory(root / '.work' / '.registry')
    registry.mkdir(parents=True, exist_ok=True)
    with lock_file(registry / 'scan.lock', wait=True):
        started = time.time()
        results = recover_output(root, now=started)
        finished = time.time()
        receipt = dict(started=started, finished=finished, maximumIntervalSeconds=SCAN_SECONDS,
                       reclaimed=[f'{row["run"]}/{row["attempt"]}' for row in results
                                  if row['phase'] == 'reclaimed' and row.get('reclaimed') == started],
                       blocked=[dict(run=row['run'], attempt=row['attempt'], **row['cleanup_blocked'])
                                for row in results if 'cleanup_blocked' in row])
        previous = registry / 'scan.json'
        if previous.is_file():
            receipt['previousStarted'] = json.loads(previous.read_text(encoding='utf-8'))['started']
            receipt['intervalOverdue'] = started - receipt['previousStarted'] > SCAN_SECONDS
        write_receipt(previous, receipt)
        return receipt


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(scan(args.root), ensure_ascii=False))
