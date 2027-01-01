"""Exercise permanent account deletion across a server crash and two offline restores."""
import hashlib
import http.client
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from contextlib import contextmanager
from pathlib import Path

from tls_proxy import PASSWORD, initialize, ready, require

MEMBER = "retiring_member"
MEMBER_PASSWORD = "fixture-member-password"
ME = "/users/me"


class Api:
    def __init__(self, port):
        self.port = port

    def call(self, method, path, status=200, auth=None, body=None, headers=None, discard=False):
        fields = dict(headers or {})
        if auth:
            fields["Authorization"] = "Bearer " + auth
        if isinstance(body, dict):
            fields["Content-Type"] = "application/json"
            body = json.dumps(body)
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        try:
            conn.request(method, "/api/v1" + path, body, fields)
            response = conn.getresponse()
            require(response.status == status, f"{method} {path}: expected {status}, got {response.status}")
            if discard:
                return
            raw = response.read(524289)
            require(len(raw) <= 524288, "response exceeded bound")
            if raw and "application/json" in response.getheader("Content-Type", ""):
                return json.loads(raw)
            return raw
        finally:
            conn.close()

    def login(self, member=False):
        return self.call("POST", "/auth/sessions", 201, body={
            "login": MEMBER if member else "administrator", "password": MEMBER_PASSWORD if member else PASSWORD,
            "credential_mode": "bearer"})["access_token"]

    def register(self, invite):
        return self.call("POST", "/auth/register", 201, body={
            "login": MEMBER, "password": MEMBER_PASSWORD, "display_name": "Member", "invite_token": invite})

    def upload(self, token, space, name, length):
        return self.call("POST", "/uploads", 201, token, {
            "client_upload_id": str(uuid.uuid4()), "space_id": space["id"],
            "parent_id": space["root_node_id"], "name": name, "length": str(length)})["id"]

    def wait(self, path, token, state):
        deadline = time.monotonic() + 10
        while True:
            record = self.call("GET", path, auth=token)
            if record["state"] == state:
                return record
            require(time.monotonic() < deadline, f"{path}: expected {state}, got {record['state']}")
            time.sleep(0.03)


@contextmanager
def serving(exe, root):
    proc = subprocess.Popen([exe, "serve", "--root", root], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    drain = None
    try:
        port, _ = ready(proc)
        def drain_output():
            for _ in proc.stdout:
                pass
        drain = threading.Thread(target=drain_output)
        drain.start()
        yield Api(port), proc
    finally:
        stop_process = proc.poll() is None
        if stop_process:
            proc.terminate()
        try:
            proc.wait(timeout=10)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
            if drain:
                drain.join()
            proc.stdout.close()
        if stop_process:
            require(proc.returncode == 0, "unclean server shutdown")


def user_match(user):
    return {"If-Match": f'"user-{user["id"]}-{user["revision"]}"'}


def fingerprint(root):
    files = {}
    for p in root.rglob("*"):
        if p.is_file():
            with p.open("rb") as content:
                files[p.relative_to(root)] = hashlib.file_digest(content, "sha256").digest()
    return files


def exercise(exe, base):
    root = base / "source"
    root.mkdir()
    initialize(exe, root)
    config = root / ".anof/config.toml"
    config.write_text(re.sub(r"^port = .*", "port = 0", config.read_text(), flags=re.M))
    scratch = base / "scratch"
    scratch.mkdir()

    def offline(*args, pending_uploads=None):
        r = subprocess.run([exe, "--json", *args, "--work-dir", scratch], capture_output=True, timeout=30)
        if pending_uploads and r.returncode == 4:
            records = [json.loads(line) for line in r.stdout.splitlines()]
            findings = [row for row in records if row["type"] == "finding"]
            require(records[-1]["complete"] and not records[-1]["details_truncated"] and findings and
                    all(row["code"] == "MAINTENANCE_PENDING" and row["repairable"] and
                        row["resource_id"] in pending_uploads for row in findings), "unexpected FSCK finding")
            return
        require(r.returncode == 0, f"{args[0]} exit={r.returncode}: {r.stdout[-3000:]!r} {r.stderr[-500:]!r}")

    password = {"current_password": MEMBER_PASSWORD}
    with serving(exe, root) as (api, _):
        admin = api.login()
        invite = api.call("POST", "/admin/invites", 201, admin, {"max_uses": 4})["token"]
        user = api.register(invite)
        member = api.login(True)
        target = "/admin/users/" + user["id"]
        task = target + "/deletion"
        spaces = {s["kind"]: s for s in api.call("GET", "/spaces", auth=member)["items"]}
        private, public = spaces["private"], spaces["public"]
        data = b"shared deletion fixture"
        upload = "/uploads/" + api.upload(member, private, "original.txt", len(data))
        api.call("PATCH", upload, 204, member, data, {"Content-Type": "application/offset+octet-stream", "Upload-Offset": "0"})
        api.call("POST", upload + "/complete", 202, member, {})
        original = "/nodes/" + api.wait(upload, member, "COMPLETED")["result_node_id"]
        source = api.call("GET", original, auth=member)
        shared = api.call("POST", original + "/copy", 201, member, {
            "space_id": public["id"], "parent_id": public["root_node_id"], "name": "shared.txt"},
            {"If-Match": source["etag"]})
        public_path = "/nodes/" + shared["id"]
        api.call("DELETE", original, 200, member, headers={"If-Match": source["etag"]})
        mixed = api.call("POST", "/nodes", 201, member, {
            "space_id": public["id"], "parent_id": public["root_node_id"], "name": "mixed"})
        api.call("POST", "/nodes", 201, admin, {"space_id": public["id"], "parent_id": mixed["id"], "name": "child"})
        mixed_path = "/nodes/" + mixed["id"]
        mixed_tag = api.call("GET", mixed_path, auth=admin)["etag"]
        public_trash = api.call("DELETE", mixed_path, 200, admin, headers={"If-Match": mixed_tag})
        api.call("POST", ME + "/deletion", 403, admin, {"current_password": PASSWORD},
                 user_match(api.call("GET", ME, auth=admin)))
        api.call("POST", task, 403, member, password, user_match(user))

    before, during = base / "before", base / "during"
    offline("backup", "--root", root, "--output", before)
    unchanged = fingerprint(before)
    with serving(exe, root) as (api, proc):
        # Multiple file responsibilities keep the task in progress when the acceptance response is discarded.
        pending_uploads = {api.upload(member, private, f"pending-{i}", 3) for i in range(8)}
        api.call("POST", ME + "/deletion", 403, member, {"current_password": "incorrect-password"}, user_match(user))
        api.call("POST", ME + "/deletion", 412, member, password, user_match(dict(user, revision="999")))
        api.call("POST", ME + "/deletion", 202, member, password, user_match(user), discard=True)
        api.call("GET", ME, 401, member)
        api.call("POST", task, 412, admin, {"current_password": PASSWORD}, user_match(user))
        pending = api.call("GET", task, auth=admin)
        require(pending["state"] == "PROCESSING", "missing intermediate task")
        proc.kill()
        proc.wait(timeout=5)
    offline("fsck", "--root", root, "--full", pending_uploads=pending_uploads)
    offline("backup", "--root", root, "--output", during)
    during_hash = fingerprint(during)
    old, resumed = base / "old", base / "resumed"
    for backup, dest in [(before, old), (during, resumed)]:
        offline("restore", "--root", dest, "--backup", backup, "--config", config)
        offline("fsck", "--root", dest, "--full")
    with serving(exe, old) as (api, _):
        old_admin = api.login()
        require(api.call("GET", ME, auth=api.login(True))["id"] == user["id"], "pre-deletion restore lost identity")
        api.call("GET", task, 404, old_admin)
        disabled = api.call("PATCH", target, 200, old_admin, {"enabled": False}, user_match(user))
        api.call("POST", task, 202, old_admin, {"current_password": PASSWORD}, user_match(disabled["user"]))
        api.wait(task, old_admin, "COMPLETED")

    batch_root = base / "batch-restart"
    offline("restore", "--root", batch_root, "--backup", before, "--config", config)
    with serving(exe, batch_root) as (api, proc):
        old_admin = api.login()
        old_member = api.login(True)
        for i in range(8):
            api.upload(old_member, private, f"batch-pending-{i}", 3)
        disabled = api.call("PATCH", target, 200, old_admin, {"enabled": False}, user_match(user))
        api.call("POST", "/admin/user-deletions/batch", 200, old_admin, {
            "current_password": PASSWORD,
            "items": [{"user_id": user["id"], "if_match": user_match(disabled["user"])["If-Match"]}],
        }, discard=True)
        in_progress = api.call("GET", task, auth=old_admin)
        require(in_progress["state"] == "PROCESSING", "missing accepted batch task")
        proc.kill()
        proc.wait(timeout=5)
    with serving(exe, batch_root) as (api, _):
        final = api.wait(task, old_admin, "COMPLETED")
        require(final["accepted_at"] == in_progress["accepted_at"], "batch acceptance changed after restart")
        page = api.call("GET", "/admin/user-deletions?state=COMPLETED", auth=old_admin)
        require(page == {"items": [dict(final, login_name=None)], "next_cursor": None},
                "lost batch receipt did not reconcile to exactly one task")
    for dest in [root, resumed]:
        with serving(exe, dest) as (api, _):
            administrator = api.login()
            final = api.wait(task, administrator, "COMPLETED")
            require(final["accepted_at"] == pending["accepted_at"] and final["phase"] == "DONE", "task identity changed")
            denied = api.call("POST", "/auth/sessions", 401, body={
                "login": MEMBER, "password": MEMBER_PASSWORD, "credential_mode": "bearer"})
            require(denied["error"]["code"] == "INVALID_CREDENTIALS", "deleted account disclosed")
            fresh_invite = api.call("POST", "/admin/invites", 201, administrator, {})["token"]
            reuse = api.register(fresh_invite)
            require(reuse["id"] != user["id"], "historical ID reused")
            new_member = api.login(True)
            # 登录名可复用。旧 ID 保留注销历史，但不再展示登录来源。
            history = target + "/security-events"
            old = api.call("GET", history, auth=administrator)["items"]
            logins = [row["details"] for row in old if row["type"] == "login_succeeded"]
            require(logins and all(d["source_ip"] is d["client_name"] is d["platform"] is None for d in logins),
                    "deleted user origin visible")
            require(any(row["type"] == "deletion_completed" for row in old), "missing deletion history")
            new = api.call("GET", ME + "/security-events", auth=new_member)["items"]
            require(not {r["event_id"] for r in new}.intersection(r["event_id"] for r in old), "history reused")
            require(api.call("GET", task, auth=administrator) == final, "registration changed historical task")
            new_spaces = api.call("GET", "/spaces", auth=new_member)["items"]
            require(all(s["id"] != private["id"] for s in new_spaces), "private space reused")
            api.call("GET", original, 404, new_member)
            api.call("GET", upload, 404, new_member)
            require(api.call("GET", public_path + "/content", auth=new_member) == data, "shared content changed")
            trash_path = "/trash/" + public_trash["id"]
            require(api.call("GET", trash_path, auth=administrator)["node_count"] == "2", "mixed trash changed")
            api.call("GET", trash_path, 404, new_member)
            api.call("DELETE", trash_path, 204, administrator, headers={"If-Match": public_trash["etag"]})
            fresh = api.call("GET", public_path, auth=administrator)
            require(fresh["created_by"] == user["id"], "public node creator changed")
            api.call("DELETE", public_path, 403, new_member, headers={"If-Match": fresh["etag"]})
            trash = api.call("DELETE", public_path, 200, administrator, headers={"If-Match": fresh["etag"]})
            api.call("DELETE", "/trash/" + trash["id"], 204, administrator, headers={"If-Match": trash["etag"]})
            ledger = api.call("GET", "/admin/storage", auth=administrator)
            require(ledger["reserved_bytes"] == ledger["reserved_nodes"] == "0", "orphaned reservations")
        offline("fsck", "--root", dest, "--full")
    require(fingerprint(before) == unchanged and fingerprint(during) == during_hash, "backup contents changed")


if __name__ == "__main__":
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="anof-account-deletion-") as tmp:
        exercise(sys.argv[1], Path(tmp))
