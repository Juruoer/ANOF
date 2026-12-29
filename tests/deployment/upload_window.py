"""Check registration, independent bandwidth budgets and restart through the public API."""
import argparse
import hashlib
import http.client
import json
import re
import subprocess
import tempfile
import time
import uuid
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from pathlib import Path
from threading import Barrier

from account_deletion import serving
from tls_proxy import initialize, require

CAPACITY = "/users/me/upload-capacity"
PATCH = {"Content-Type": "application/offset+octet-stream", "Upload-Offset": "0"}


def configure(root, **settings):
    path = root / ".anof/config.toml"
    text = path.read_text()
    for key, value in settings.items():
        text, count = re.subn(rf"^{key} = .*", f"{key} = {value}", text, flags=re.M)
        require(count == 1, key)
    path.write_text(text)


def private(api, token):
    return next(s for s in api.call("GET", "/spaces", auth=token)["items"] if s["kind"] == "private")


def request(space, name, data):
    return {"client_upload_id": str(uuid.uuid4()), "space_id": space["id"], "parent_id": space["root_node_id"],
            "name": name, "length": str(len(data)), "sha256": hashlib.sha256(data).hexdigest()}


def check_limits(exe, root):
    configure(root, port=0, max_active_uploads_per_user=2, max_active_uploads_total=2,
              max_upload_records_per_user=2, max_upload_records_total=2, upload_scan_batch_size=1)

    def denied(token, body, reason):
        error = api.call("POST", "/uploads", 429, token, body)["error"]
        require(error["code"] == "UPLOAD_LIMIT_REACHED" and error["details"] == {"reason": reason}, reason)

    with serving(exe, root) as (api, _):
        admin = api.login()
        api.register(api.call("POST", "/admin/invites", 201, admin, {})["token"])
        member = api.login(True)
        space = private(api, admin)
        other = request(private(api, member), "member", b"x")
        first = request(space, "first", b"abc")
        extra = request(space, "extra", b"x")
        row = api.call("POST", "/uploads", 201, admin, first)
        path = "/uploads/" + row["id"]
        doomed = request(space, "to-cancel", b"x")
        cancel = "/uploads/" + api.call("POST", "/uploads", 201, admin, doomed)["id"]
        denied(admin, extra, "USER_ACTIVE")
        denied(member, other, "INSTANCE_ACTIVE")
        api.call("DELETE", cancel, 204, admin)
        denied(admin, extra, "USER_RECORDS")
        denied(member, other, "INSTANCE_RECORDS")
        require(api.call("POST", "/uploads", 200, admin, first)["id"] == row["id"], "replay")
        api.call("POST", "/uploads", 409, admin, {**first, "name": "changed"})
        api.call("GET", CAPACITY, 401)
        cap = api.call("GET", CAPACITY, auth=admin)
        require(cap["active_count"] == "1" and cap["record_count"] == "2", "cancelled upload occupies a record")
        require(api.call("GET", CAPACITY, auth=member)["record_count"] == "0", "account isolation")
        api.call("DELETE", cancel + "/history", 204, admin)
        api.call("DELETE", cancel + "/history", 404, admin)
        require(api.call("GET", CAPACITY, auth=admin)["record_count"] == "1", "user slot not released")
        # 另一账户在原实例已满时被拒，删除后应立即取得唯一空位。
        reused = api.call("POST", "/uploads", 201, member, other)
        reused_path = "/uploads/" + reused["id"]
        api.call("DELETE", reused_path, 204, member)
        api.call("DELETE", reused_path + "/history", 204, member)
    # 提高活动上限，确保接下来的拒绝只来自记录名额。
    configure(root, max_active_uploads_total=3)
    with serving(exe, root) as (api, _):
        gate = Barrier(2)

        def compete(owner, candidate):
            with closing(http.client.HTTPConnection("127.0.0.1", api.port, timeout=5)) as conn:
                gate.wait(timeout=3)
                conn.request("POST", "/api/v1/uploads", json.dumps(candidate),
                             {"Authorization": "Bearer " + owner, "Content-Type": "application/json"})
                response = conn.getresponse()
                return owner, response.status, json.load(response)

        # 两个账户同时争用最后的实例名额。哪一方胜出都要清掉新增任务。
        # 获胜任务删除后仍有防重证据，两个竞争者都不能复用后续额度检查的键。
        candidate = request(space, "admin-contender", b"x")
        contender = request(private(api, member), "contender", b"x")
        with ThreadPoolExecutor(max_workers=2) as pool:
            jobs = [pool.submit(compete, admin, candidate), pool.submit(compete, member, contender)]
            outcomes = sorted((job.result() for job in jobs), key=lambda result: result[1])
        require([result[1] for result in outcomes] == [201, 429], "last record admitted twice")
        require(outcomes[1][2]["error"]["details"]["reason"] == "INSTANCE_RECORDS", "last record slot")
        owner, _, winner = outcomes[0]
        resource = "/uploads/" + winner["id"]
        api.call("DELETE", resource, 204, owner)
        api.call("DELETE", resource + "/history", 204, owner)
        api.call("POST", "/uploads", 409, admin, doomed)
    limit = [exe, "--json", "users", "limit", "set", "--root", root, "--max-users"]
    require(subprocess.run([*limit, "1"], capture_output=True, timeout=10).returncode == 3, "occupied users")
    configure(root, upload_idle_timeout_days=1, upload_max_lifetime_days=2, upload_history_retention_days=1,
              max_upload_records_per_user=1)
    with serving(exe, root) as (api, _):
        admin = api.login()
        cap = api.call("GET", CAPACITY, auth=admin)
        require(cap["upload_idle_timeout_days"] == 1 and cap["record_count"] == "1", "new configuration")
        require(api.call("GET", path, auth=admin)["expires_at"] == row["expires_at"], "shortened deadline")
        api.call("GET", cancel, 404, admin)
        conflict = api.call("POST", "/uploads", 409, admin, doomed)
        require(conflict["error"]["code"] == "UPLOAD_KEY_CONFLICT", "lost deletion evidence")
        api.call("PATCH", path, 204, admin, b"abc", PATCH)
        api.call("POST", path + "/complete", 202, admin, {})
        api.wait(path, admin, "COMPLETED")
        denied(admin, extra, "USER_RECORDS")


def check_rates(exe, root):
    configure(root, max_upload_records_per_user=0, max_upload_records_total=0,
              max_upload_rate_kib_s_total=4, max_download_rate_kib_s_total=4)
    data = bytes(range(256)) * 32
    for rate in (0, 2):
        configure(root, default_upload_rate_kib_s=rate, default_download_rate_kib_s=rate)
        with serving(exe, root) as (api, _), ThreadPoolExecutor(max_workers=2) as pool:
            tokens = [api.login(), api.login(True)]
            paths = ["/uploads/" + api.upload(t, private(api, t), f"rate-{rate}", len(data)) for t in tokens]

            def timed(action):
                start = time.monotonic()
                jobs = [pool.submit(action, i) for i in range(2)]
                for job in jobs:
                    job.result()
                elapsed = time.monotonic() - start
                require(elapsed >= 2.95, f"aggregate rate exceeded in {elapsed:.3f}s")
                print(f"account={rate} instance=4 KiB/s elapsed={elapsed:.3f}s")

            timed(lambda i: api.call("PATCH", paths[i], 204, tokens[i], data, PATCH))
            resources = []
            for path, token in zip(paths, tokens):
                api.call("POST", path + "/complete", 202, token, {})
                resources.append("/nodes/" + api.wait(path, token, "COMPLETED")["result_node_id"] + "/content")
            timed(lambda i: require(api.call("GET", resources[i], auth=tokens[i]) == data, "download bytes"))


def check_window(exe, root):
    configure(root, port=0, max_active_uploads_per_user=8, upload_scan_batch_size=3,
              upload_history_prune_batch_size=5)
    db = root / ".anof/metadata.sqlite3"
    wal = db.with_name(db.name + "-wal")
    start = time.monotonic()
    peaks = [0, 0]

    def sample():
        for i, file in enumerate((db, wal)):
            peaks[i] = max(peaks[i], file.stat().st_size if file.exists() else 0)

    def batch(begin, end):
        rows = []
        for n in range(begin, end):
            data = n.to_bytes(4, "big") * 32
            body = request(space, f"file-{n}", data)
            row = api.call("POST", "/uploads", 201, admin, body)
            rows.append(("/uploads/" + row["id"], body, data))
        return rows

    def finish(rows):
        for path, body, data in rows:
            offset = int(api.call("GET", path, auth=admin)["offset"])
            if offset < len(data):
                api.call("PATCH", path, 204, admin, data[offset:], {**PATCH, "Upload-Offset": str(offset)})
            api.call("POST", path + "/complete", 202, admin, {})
        for path, body, data in rows:
            record = api.wait(path, admin, "COMPLETED")
            node = "/nodes/" + record["result_node_id"]
            require(record["actual_sha256"] == body["sha256"] and record["offset"] == body["length"], path)
            require(api.call("GET", node, auth=admin)["name"] == body["name"], node)
            require(api.call("GET", node + "/content", auth=admin) == data, node)
        sample()

    with serving(exe, root) as (api, _):
        admin = api.login()
        space = private(api, admin)
        for begin in range(0, 496, 8):
            finish(batch(begin, begin + 8))
        pending = batch(496, 504)
        path, body, data = pending[-1]
        retry = request(space, "file-504", b"x")
        api.call("POST", "/uploads", 429, admin, retry)
        api.call("PATCH", path, 204, admin, data[:32], PATCH)
        with closing(http.client.HTTPConnection("127.0.0.1", api.port, timeout=5)) as conn:
            conn.request("PATCH", "/api/v1" + path, data[32:64],
                         {**PATCH, "Upload-Offset": "32", "Content-Length": "96", "Authorization": "Bearer " + admin})
        api.call("GET", path, auth=admin)
    restart = time.monotonic()
    with serving(exe, root) as (api, _):
        ready = time.monotonic()
        admin = api.login()
        require(api.call("POST", "/uploads", 200, admin, body)["offset"] == "32", "resume offset")
        finish(pending)
        print(f"ready={ready-restart:.3f}s drain8={time.monotonic()-ready:.3f}s", flush=True)
        row = api.call("POST", "/uploads", 201, admin, retry)
        finish([("/uploads/" + row["id"], retry, b"x")])
        for begin in range(505, 1001, 8):
            finish(batch(begin, begin + 8))
        quota = private(api, admin)["quota"]
        require(quota["used"] == {"bytes": str(1000 * 128 + 1), "nodes": "1002"}, "published quota")
        print(f"files=1001 elapsed={time.monotonic()-start:.3f}s", flush=True)
        for n in range(1001, 4097):
            path = "/uploads/" + api.upload(admin, space, f"cancel-{n}", 0)
            api.call("DELETE", path, 204, admin)
            if n % 64 == 0:
                sample()
        cap = api.call("GET", CAPACITY, auth=admin)
        require(cap["active_count"] == "0" and cap["record_count"] == "4097", "history limit")
        require(private(api, admin)["quota"]["reserved"] == {"bytes": "0", "nodes": "0"}, "leaked quota")
    restart = time.monotonic()
    with serving(exe, root) as (api, _):
        ready = time.monotonic()
        require(api.call("GET", CAPACITY, auth=api.login())["record_count"] == "4097", "lost history")
        sample()
        print(f"records=4097 elapsed={ready-start:.3f}s ready={ready-restart:.3f}s db/wal={peaks}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("anof")
    parser.add_argument("--large", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="anof-window-") as tmp:
        instance = Path(tmp) / "instance"
        instance.mkdir(mode=0o700)
        initialize(args.anof, instance, nodes=1100 if args.large else 100)
        if args.large:
            check_window(args.anof, instance)
        else:
            check_limits(args.anof, instance)
            check_rates(args.anof, instance)
