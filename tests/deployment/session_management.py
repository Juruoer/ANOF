"""跨进程检查登录名额、固定到期时间和公开能力。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from datetime import datetime, timedelta
import http.client
import json
from pathlib import Path
import sys
import tempfile
from threading import Barrier

from account_deletion import serving
from tls_proxy import initialize, PASSWORD, require
from upload_window import configure

SESSIONS = "/auth/sessions"
INFO = "/server/info"
LOGIN = {"login": "administrator", "password": PASSWORD, "credential_mode": "bearer"}


def compete(api):
    """两个独立连接同时申请最后一个名额，允许任意一方先提交。"""
    gate = Barrier(2, timeout=5)

    def login():
        with closing(http.client.HTTPConnection("127.0.0.1", api.port, timeout=8)) as connection:
            connection.connect()
            gate.wait()
            connection.request("POST", "/api/v1" + SESSIONS, json.dumps(LOGIN), {"Content-Type": "application/json"})
            response = connection.getresponse()
            return response.status, json.loads(response.read(16384))

    with ThreadPoolExecutor(max_workers=2) as pool:
        results = [pool.submit(login) for _ in range(2)]
        won, lost = sorted((f.result() for f in results), key=lambda r: r[0])
    require(won[0] == 201 and lost[0] == 409 and lost[1]["error"]["code"] == "SESSION_LIMIT_REACHED",
            f"last slot returned {won[0]} and {lost[0]}")
    return won[1]["access_token"]


def exercise(exe, root):
    initialize(exe, root)
    configure(root, port=0, lifetime_days=3, max_active_per_user=2)
    with serving(exe, root) as (api, _):
        public = api.call("GET", INFO)
        require(public == {"api_version": "v1", "capabilities": {
            "sharing": True, "share_save": True, "preview": True, "preview_utf16": True,
            "preview_quicktime": True, "session_management": True,
            "security_events": True, "admin_audit_events": True, "storage_statistics": True, "cookie_login": False}}, "capability mismatch")
        api.call("GET", INFO, 401, auth="invalid")
        api.call("POST", SESSIONS, 403, body=dict(LOGIN, credential_mode="cookie"))
        original = api.login()
        second = compete(api)
        before = api.call("GET", SESSIONS, auth=original)
        rows = before["items"]
        require(before["max_active_sessions"] == len(rows) == 2 and sum(r["current"] for r in rows) == 1,
                "wrong session count")
        for r in rows:
            require(datetime.fromisoformat(r["expires_at"]) - datetime.fromisoformat(r["created_at"]) ==
                    timedelta(days=3), "unexpected initial lifetime")
        current = next(r["session_id"] for r in rows if r["current"])
        api.call("DELETE", SESSIONS + "/" + current, 400, original)

    configure(root, lifetime_days=1, max_active_per_user=1)
    with serving(exe, root) as (api, _):
        require(api.call("GET", SESSIONS, auth=original) == dict(before, max_active_sessions=1),
                "policy change rewrote existing sessions")
        require(api.call("POST", SESSIONS, 409, body=LOGIN)["error"]["code"] == "SESSION_LIMIT_REACHED",
                "lowered ceiling not enforced")
        api.call("POST", SESSIONS + "/revoke-others", 204, second)
        api.call("GET", SESSIONS, 401, original)
        require(api.call("GET", INFO, auth=original) == public, "capabilities depend on session validity")
        api.call("POST", SESSIONS, 409, body=LOGIN)
        api.call("DELETE", "/auth/session", 204, second)
        fresh = api.login()
        rows = api.call("GET", SESSIONS, auth=fresh)["items"]
        require(len(rows) == 1 and rows[0]["current"] and
                datetime.fromisoformat(rows[0]["expires_at"]) - datetime.fromisoformat(rows[0]["created_at"]) ==
                timedelta(days=1), "new session did not adopt current policy")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as work:
        exercise(sys.argv[1], Path(work))
