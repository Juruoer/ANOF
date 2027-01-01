"""用真实实例验证个人记录、管理审计、游标隔离及明文和加密对象的独立计量。"""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import sys
import tempfile
import uuid

from account_deletion import MEMBER, MEMBER_PASSWORD, serving, user_match
from content_maintenance import publish
from tls_proxy import initialize, require, share_exchange_time
from upload_window import configure, private, PATCH

SELF = "/users/me/security-events"
AUDIT = "/admin/audit-events"
STATS = "/admin/storage/statistics"
LOGIN = "/auth/sessions"


def identities(api, admin):
    invite = api.call("POST", "/admin/invites", 201, admin, {"max_uses": 2})
    user = api.register(invite["token"])
    target = "/admin/users/" + user["id"]
    second = dict(login="other_member", password=MEMBER_PASSWORD)
    api.call("POST", "/auth/register", 201, body=dict(second, display_name="Other", invite_token=invite["token"]))
    other = api.call("POST", LOGIN, 201, body=dict(second, credential_mode="bearer"))["access_token"]
    login = dict(login=MEMBER, password=MEMBER_PASSWORD, credential_mode="bearer")
    member = api.call("POST", LOGIN, 201, body=login, headers={"User-Agent": "Linux Firefox/100"})["access_token"]
    origin = api.call("GET", LOGIN, auth=member)["items"][0]
    require((origin["source_ip"], origin["client_name"], origin["platform"]) ==
            ("127.0.0.1", "Firefox", "linux"), "direct origin")
    for path in (STATS, AUDIT, target + "/security-events"):
        api.call("GET", path, 403, member)
    api.call("GET", "/admin/users/" + str(uuid.uuid4()) + "/security-events", 404, admin)
    return target, user, member, other


def history(api, admin, target, user, member, other):
    # 停机排空后再查失败样本，不假定异步写入早于登录失败响应。
    path = target + "/security-events"
    rows = api.call("GET", SELF, auth=member)["items"]
    require(api.call("GET", path, auth=admin)["items"] == rows, "member projection differs")
    failed = [r for r in rows if r["type"] == "login_failed"]
    require(len(failed) == 1 and failed[0]["details"]["client_name"] == "BadLogin", "failure aggregation")
    require(all("actor" not in r and "subject_id" not in r for r in rows), "personal projection")
    first = api.call("GET", SELF + "?limit=1", auth=member)
    cursor = first["next_cursor"]
    suffix = "?limit=1&cursor=" + cursor
    api.call("GET", SELF + suffix, 400, other)
    api.call("GET", path + suffix, 400, admin)
    api.call("GET", SELF + suffix + "&category=session", 400, member)
    api.call("GET", SELF + suffix + "a", 400, member)
    # 新登录插入首页以后，旧游标仍指向下一条历史记录。
    fresh = api.login(True)
    require(api.call("GET", SELF + suffix, auth=member)["items"] == rows[1:2], "cursor skipped old event")
    with ThreadPoolExecutor(max_workers=1) as pool:
        read = pool.submit(api.call, "GET", SELF + suffix, 200, member)
        api.call("POST", LOGIN + "/revoke-others", 204, member)
        require(read.result()["items"] == rows[1:2], "revocation changed previous page")
    api.call("GET", SELF, 401, fresh)
    api.call("PATCH", target, 200, admin, {"enabled": False}, user_match(user))
    api.call("GET", SELF, 401, member)
    api.call("GET", path, 200, admin)
    query = AUDIT + "?user_id=" + user["id"]
    audit = api.call("GET", query, auth=admin)["items"]
    require(any(r["type"] == "user_disabled" for r in audit) and
            all(user["id"] in (r["actor_id"], r["subject_id"]) for r in audit), "audit scope")
    require(not any(k in json.dumps(audit) for k in ("source_ip", "client_name", "platform", "BadLogin")),
            "origin in audit")


def storage(api, admin, member, encrypted):
    def snapshot():
        stats = api.call("GET", STATS, auth=admin)
        ledger = api.call("GET", "/admin/storage", auth=admin)
        require(all(stats[k] == ledger[k] for k in ("retained_bytes", "reserved_bytes")), "ledger mismatch")
        return stats

    def get(node):
        return api.call("GET", "/nodes/" + node, auth=admin)

    def trash(node, token):
        path = "/nodes/" + node
        tag = api.call("GET", path, auth=token)["etag"]
        entry = api.call("DELETE", path, 200, token, headers={"If-Match": tag})
        return "/trash/" + entry["id"], {"If-Match": entry["etag"]}

    def purge(node, token):
        path, headers = trash(node, token)
        api.call("DELETE", path, 204, token, headers=headers)

    def tree(files, directories, size):
        return dict(files=str(files), directories=str(directories), logical_bytes=str(size))

    empty = snapshot()
    require(empty["live"] == empty["trash"] == tree(0, 0, 0) and empty["unique_objects"] == "0", "empty")
    owner, destination = private(api, admin), private(api, member)
    folder = api.call("POST", "/nodes", 201, admin, dict(space_id=owner["id"],
                      parent_id=owner["root_node_id"], name="source"))["id"]
    data = b"a" * 32769
    a = publish(api, admin, dict(owner, root_node_id=folder), "a", data).split("/")[2]
    b = publish(api, admin, owner, "b", data).split("/")[2]
    zero = "/uploads/" + api.upload(admin, owner, "empty", 0)
    api.call("POST", zero + "/complete", 202, admin, {})
    api.wait(zero, admin, "COMPLETED")
    copy = api.call("POST", "/nodes/" + folder + "/copy", 201, admin,
                    dict(parent_id=owner["root_node_id"], space_id=owner["id"], name="copy"),
                    {"If-Match": get(folder)["etag"]})
    require(snapshot()["saved_bytes"] == "32769", "copied directory")
    purge(copy["id"], admin)
    link = api.call("POST", "/shares", 201, admin, dict(node_id=folder, client_share_id=str(uuid.uuid4())))
    guest = "/shared/" + link["share"]["id"]
    with share_exchange_time(link):
        grant = api.call("POST", guest + "/access", 200, body=dict(token=link["token"], mode="token"))
    parent = api.call("POST", "/nodes", 201, member, dict(space_id=destination["id"],
                      parent_id=destination["root_node_id"], name="saved"))["id"]
    for node in (folder, a):
        saved = api.call("POST", guest + "/save", 200, member, dict(parent_id=parent, items=[dict(node_id=node)]),
                         {"X-ANOF-Share": grant["access_token"]})
        require(saved["items"][0]["outcome"] == "SUCCEEDED", "save failed")
    path, headers = trash(parent, member)
    partial = "/uploads/" + api.upload(admin, owner, "partial", 10)
    api.call("PATCH", partial, 204, admin, b"test", PATCH)
    stats = snapshot()
    require(stats["live"] == tree(3, 1, 65538) and stats["trash"] == tree(2, 2, 65538), "tree membership")
    expected = dict(unique_objects=3, unique_bytes=65538, shared_objects=1, extra_references=2, saved_bytes=65538,
                    active_uploads=1, confirmed_upload_bytes=4, unwritten_bytes=6, pending_objects=0,
                    reserved_bytes=299 if encrypted else 10, retained_bytes=66322 if encrypted else 65538,
                    envelope_bytes=688 if encrypted else 0, index_bytes=96 if encrypted else 0)
    for k, value in expected.items():
        require(stats[k] == str(value), f"{k} mismatch: {stats[k]} expected {value}")
    api.call("POST", path + "/restore", 200, member, {}, headers)
    restored = snapshot()
    require(restored["live"] == tree(5, 3, 131076) and restored["trash"] == tree(0, 0, 0), "restore")
    purge(parent, member)
    require(snapshot()["shared_objects"] == "0", "shared object count")
    purge(b, admin)
    pending = snapshot()
    require(pending["pending_bytes"] == ("33073" if encrypted else "32769") and
            pending["unique_objects"] == "2" and pending["retained_bytes"] == stats["retained_bytes"],
            "pending GC charge")


def exercise(exe, base, encrypted):
    root = base / "instance"
    root.mkdir(mode=0o700)
    key = None
    if encrypted:
        key = base / "key"
        key.write_bytes(os.urandom(32))
        key.chmod(0o400)
    initialize(exe, root, key_file=key)
    configure(root, port=0)
    with serving(exe, root) as (api, _):
        admin = api.login()
        target, user, member, other = identities(api, admin)
    # 注册和登录已消耗同来源突发额度。独立启动后采样，避免依赖口令计算耗时补充额度。
    with serving(exe, root) as (api, _):
        for _ in range(2):
            api.call("POST", LOGIN, 401, body=dict(login=MEMBER, credential_mode="bearer",
                                                  password="wrong-test-password", client_name="BadLogin"))
        storage(api, admin, other, encrypted)
    with serving(exe, root) as (api, _):
        history(api, admin, target, user, member, other)


if __name__ == "__main__":
    os.umask(0o077)
    for mode in (False, True):
        with tempfile.TemporaryDirectory(dir=Path.home()) as work:
            exercise(sys.argv[1], Path(work), mode)
