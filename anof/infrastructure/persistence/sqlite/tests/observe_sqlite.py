"""串行运行隔离探针，保留预热数据，汇总单调时钟耗时和 SQLite 指令计数。"""

import csv
import statistics
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path

SIZES = {
    "empty": [0],
    "users": [1, 8, 32],
    "nodes": [100, 1000, 10000],
    "active": [1, 8, 32],
    "history": [100, 1000, 10000],
    "trash": [10, 100, 1000],
    "audit": [100, 1000, 10000],
    "reach": [10, 100, 1000],
}


def sample(exe, axis, size, plans, raw, summary):
    groups = defaultdict(list)
    print(axis, size, file=plans, flush=True)
    start = time.monotonic()
    run = subprocess.run([exe, axis, str(size)], stdout=subprocess.PIPE,
                         stderr=plans, check=True, timeout=30, text=True)
    print("process_s", time.monotonic() - start, file=plans)
    for name, *fields in csv.reader(run.stdout.splitlines()):
        values = tuple(map(int, fields))
        if len(values) != 8:
            raise ValueError(name)
        group = groups[name]
        group.append(values)
        raw.writerow([axis, size, name, len(group), *values])
    expected = {"open", "login.verify", "storage.index", "storage.scan"}
    if axis == "formal":
        expected = {"base.self", "index.admin", "index.member", "index.delete"}
    if axis == "reach":
        expected = {"base.verify", "edges.verify"}
    if axis in ("nodes", "empty"):
        expected.add("publish.commit")
    if axis in ("audit", "empty"):
        expected.update(["expiry.member.first", "extra.split.first"])
    if not expected.issubset(groups):
        raise ValueError("missing series")
    for name, group in groups.items():
        if len(group) != (5 if name == "open" else 22):
            raise ValueError(name)
        rows = group if name == "open" else group[2:]
        if len({r[-1] for r in rows}) != 1:
            raise ValueError("inconsistent candidates")
        elapsed = sorted(r[0] for r in rows)
        summary.writerow([axis, size, name, len(rows), statistics.median(elapsed)/1000,
                          elapsed[18]/1000 if len(rows) == 20 else "", max(elapsed)/1000,
                          *(statistics.median(v) for v in list(zip(*rows))[1:6]),
                          statistics.median(r[6] for r in rows)/1000, rows[0][-1]])


def main(exe, output):
    directory = Path(output)
    directory.mkdir(parents=True, exist_ok=False)
    with ((directory / "plans.log").open("w") as plans,
          (directory / "raw.csv").open("w", newline="") as records,
          (directory / "summary.csv").open("w", newline="") as totals):
        raw = csv.writer(records, lineterminator="\n")
        summary = csv.writer(totals, lineterminator="\n")
        raw.writerow("axis size name round ns sql fullscan vm sort syncs sync_ns candidates".split())
        summary.writerow("axis size name runs median_us p95_us max_us sql fullscan vm sort syncs sync_us candidates".split())
        sizes_by_axis = ({"formal": [100, 1000, 10000], "reach": SIZES["reach"]}
                         if Path(exe).name == "anof_sqlite_activity_probe" else SIZES)
        for axis, sizes in sizes_by_axis.items():
            for size in sizes:
                sample(exe, axis, size, plans, raw, summary)
                print(axis, size, "ok", flush=True)


if __name__ == "__main__":
    main(*sys.argv[1:])
