"""串行测量 SQLite 对账和真实进程启动。仅显式执行，输出目录必须尚不存在。"""
import argparse
import csv
import hashlib
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

# 同一维度共用相同的根目录、时间和操作编号。组合样本只用于辨别重复访问。
SCALES = {
    'empty': [0], 'users': [1, 8, 32], 'active': [1, 8, 32],
    'trash': [10, 100, 1000], 'audit': [100, 1000, 10000],
    'history': [100, 1000, 10000], 'nodes': [100, 1000, 10000],
    'users-active': [1, 8, 32], 'history-trash': [1, 10, 100],
}
# 只选单次调用或循环体内单次判断的行。源码改变时要求重新核对位置。
SITES = {
    'accounts': 'auto accessible = r.spaces().listAccessible(',
    'directories': 'auto node = r.nodes().find(parent)',
    'children_pages': 'auto page = r.nodes().listChildren(',
    'physical_scan_pages': 'auto page = r.uploads().scan(scan,',
    'reservation_rows': 'auto charged = index.charge(u.original.spaceId,',
    'checkpoints': 'auto point = reader->checkpoint(',
    'history_pages': 'auto page = r.uploads().list(user',
    'completed_checks': 'auto node = r.nodes().find(*u.resultNodeId)',
    'trash_pages': 'auto page = r.trash().expired(',
    'trash_trees': 'auto tree = r.tree().trashSubtree(',
    'result_member_checks': 'auto hidden = index.recycled.find(*u.resultNodeId)',
}


def run(argv, **kwargs):
    return subprocess.check_output(argv, text=True, timeout=30, **kwargs)


def counts(build, axis, n):
    notes, = build.rglob('TransferRecovery.cc.gcno')
    with tempfile.TemporaryDirectory(prefix='anof-gcov-') as tmp:
        local = shutil.copy(notes, tmp)
        run([build / 'anof_recovery_counts', axis, str(n), '1'],
            env=dict(os.environ, GCOV_PREFIX=tmp, GCOV_PREFIX_STRIP='100'))
        run(['gcov', local], cwd=tmp)
        lines = (Path(tmp) / 'TransferRecovery.cc.gcov').read_text().splitlines()
        values = {}
        for name, text in SITES.items():
            field, = [line.split(':', 1)[0].strip().rstrip('*') for line in lines if text in line]
            values[name] = 0 if field == '#####' else int(field)
        if values['accounts'] != (n + 1 if axis in ('users', 'users-active') else 1):
            raise ValueError('unexpected account count')
        return values


def record(path, row):
    with path.open('a', newline='') as stream:
        writer = csv.DictWriter(stream, fieldnames=row.keys())
        if stream.tell() == 0:
            writer.writeheader()
        writer.writerow(row)


def summary(out, axis, n, phase, samples):
    row = dict(axis=axis, size=n, phase=phase, samples=len(samples),
               median_us=statistics.median(samples), max_us=max(samples),
               p95_us=sorted(samples)[18] if len(samples) == 20 else '')
    record(out / 'summary.csv', row)


def metadata(build, out, smoke):
    binary = build / 'anof_recovery_probe'
    if not smoke:
        values = list(map(int, run([binary, 'password']).splitlines()))
        if len(values) != 22:
            raise ValueError('incomplete verification sample')
        for i, t in enumerate(values):
            record(out / 'verification.csv', dict(iteration=i, verify_us=t))
        summary(out, 'password', 0, 'verify', values[2:])
    for axis, sizes in SCALES.items():
        for n in sizes[:1] if smoke else sizes:
            print(axis, n, flush=True)
            visits = counts(build, axis, n)
            record(out / 'visits.csv', dict(axis=axis, size=n, **visits))
            repetitions = 1 if smoke else 22
            rows = run([binary, axis, str(n), str(repetitions)]).splitlines()
            if len(rows) != repetitions:
                raise ValueError('incomplete recovery sample')
            samples = []
            for i, row in enumerate(rows):
                setup, size, wal, connect, audit, close = map(int, row.split())
                record(out / 'database.csv', dict(axis=axis, size=n, iteration=i, setup_us=setup,
                       db_bytes=size, wal_bytes=wal, open_us=connect, audit_us=audit, close_us=close))
                samples.append(audit)
            if not smoke:
                summary(out, axis, n, 'audit', samples[2:])


def elapsed(start):
    return (time.monotonic_ns() - start) // 1000


def instances(exe, out, helpers):
    sys.path.insert(0, str(helpers))
    from account_deletion import serving
    from content_maintenance import publish
    from tls_proxy import initialize, require
    from upload_window import configure, private, PATCH

    (out / 'program.txt').write_text(run([exe, '--version']) + hashlib.sha256(exe.read_bytes()).hexdigest() + '\n')
    payload = b'x' * 32769
    for mode in ('plain', 'encrypted'):
        with tempfile.TemporaryDirectory(dir=Path.home(), prefix='anof-recovery-') as temp:
            folder = Path(temp)
            root = folder / 'instance'
            root.mkdir(mode=0o700)
            key = None
            if mode == 'encrypted':
                key = folder / 'key'
                key.write_bytes(os.urandom(32))
                key.chmod(0o400)
            start = time.monotonic_ns()
            initialize(str(exe), root, key_file=key)
            record(out / 'initialization.csv', dict(mode=mode, init_us=elapsed(start)))
            configure(root, port=0)
            for case in ('empty', 'content'):
                if case == 'content':
                    with serving(str(exe), root) as (api, _):
                        token = api.login()
                        space = private(api, token)
                        node = publish(api, token, space, 'published.bin', payload)
                        upload = '/uploads/' + api.upload(token, space, 'pending.bin', len(payload))
                        api.call('PATCH', upload, 204, token, payload[:8192], PATCH)
                # 只复制已停机实例；每轮登录和读取的副作用随副本一起丢弃。
                original = folder / case
                root.rename(original)
                ready = []
                for i in range(8):
                    shutil.copytree(original, root)
                    wal = sum(p.stat().st_size for p in root.rglob('*-wal'))
                    start = time.monotonic_ns()
                    with serving(str(exe), root) as (api, _):
                        startup = elapsed(start)
                        start = time.monotonic_ns()
                        token = api.login()
                        login = elapsed(start)
                        require(bool(private(api, token)), 'private space')
                        if case == 'content':
                            require(api.call('GET', node, auth=token) == payload, 'content mismatch')
                            require(api.call('GET', upload, auth=token)['offset'] == '8192', 'offset mismatch')
                        start = time.monotonic_ns()
                    shutdown = elapsed(start)
                    record(out / 'process.csv', dict(mode=mode, case=case, iteration=i, wal_bytes=wal,
                           ready_us=startup, login_us=login, shutdown_us=shutdown))
                    ready.append(startup)
                    shutil.rmtree(root)
                summary(out, mode + '-' + case, 0, 'ready', ready[3:])
                original.rename(root)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--build', type=Path, help='CMake tree with both GNU probes')
    mode.add_argument('--server', type=Path, help='executable for private loopback trials')
    parser.add_argument('--helpers', type=Path, default=Path(__file__).resolve().parents[1] / 'deployment')
    parser.add_argument('--smoke', action='store_true', help='only one small fixture per dimension')
    args = parser.parse_args()
    if args.smoke and not args.build:
        parser.error('--smoke requires --build')
    os.umask(0o077)
    args.output.mkdir(mode=0o700)
    if args.build:
        metadata(args.build.resolve() / 'tests/diagnostics', args.output, args.smoke)
    else:
        instances(args.server.resolve(strict=True), args.output, args.helpers.resolve(strict=True))


if __name__ == '__main__':
    main()
