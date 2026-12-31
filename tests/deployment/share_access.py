"""在同一实例中验证树范围、不同身份的下载额度和已经获准的读取。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, closing
import http.client
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import uuid

from account_deletion import serving, user_match
from tls_proxy import initialize, require, PASSWORD
from upload_window import configure, private, PATCH


def check_configuration(exe, root):
    """验证普通加载与内容绑定使用相同的分享缺省规则，不能改写用户配置。"""
    path = root / ".anof/config.toml"
    original = path.read_text()
    base, section, _ = original.partition("[sharing]")
    require(section and "[content]" in base, "missing initialized configuration")
    validate = [exe, "--json", "config", "validate", "--root", root]
    for fields, days, rate in (("", 7, 1024),
                               ("[sharing]\ndefault_expiration_days = 3\nmax_anonymous_download_rate_kib_s = 99\n", 3, 99)):
        path.write_text(base + fields)
        require(subprocess.run(validate, capture_output=True, timeout=10).returncode == 0, "optional sharing")
        with serving(exe, root) as (api, _):
            overview = api.call("GET", "/admin/overview", auth=api.login())
            require(overview["sharing_limits"] == {
                "default_expiration_days": days, "max_expiration_days": 365,
                "max_active_shares_per_user": 1000, "max_active_shares_total": 10000,
                "share_history_retention_days": 30, "access_session_lifetime_minutes": 120,
            }, "effective sharing limits")
            limits = overview["transfer_limits"]
            require(limits["max_concurrent_downloads_total"] == 8 and limits["default_concurrent_downloads"] == 4 and
                    limits["max_concurrent_anonymous_downloads"] == 3 and
                    limits["max_anonymous_download_rate_kib_s"] == rate, "effective anonymous limits")
        require(path.read_text() == base + fields, "configuration rewritten")
    for invalid in ("unknown = 1", "default_expiration_days = 0",
                    "default_expiration_days = 3\ndefault_expiration_days = 4"):
        path.write_text(base + "[sharing]\n" + invalid + "\n")
        require(subprocess.run(validate, capture_output=True, timeout=10).returncode != 0, "invalid sharing accepted")
    path.write_text(original)


def exercise(api):
    admin = api.login()
    invites = "/admin/invites"
    invitation = api.call("POST", invites, 201, admin, {})
    user = api.register(invitation["token"])
    member = api.login(True)
    # 注册与管理员删除同一邀请并发，注册只能发生在删除前。
    invite = api.call("POST", invites, 201, admin, {})
    target = invites + "/" + invite["invite"]["id"]
    with ThreadPoolExecutor(max_workers=1) as pool:
        deleting = pool.submit(api.call, "DELETE", target + "/history", 204, admin)
        with closing(http.client.HTTPConnection("127.0.0.1", api.port, timeout=5)) as conn:
            conn.request("POST", "/api/v1/auth/register", json.dumps({
                "login": "racing", "display_name": "Racing", "password": "valid-test-password",
                "invite_token": invite["token"]}), {"Content-Type": "application/json"})
            result = conn.getresponse()
            require(result.status in (201, 409), "registration outcome")
            if result.status == 409:
                require(json.load(result)["error"]["code"] == "INVITE_UNAVAILABLE", "registration rejection")
        deleting.result()
    api.call("POST", target + "/reveal", 404, admin, {})
    overview = api.call("GET", "/admin/overview", auth=admin)
    require(overview["users"]["registered"] == 2 + (result.status == 201), "registration was lost")
    space = private(api, admin)
    root = space["root_node_id"]
    directory = api.call("POST", "/nodes", 201, admin,
                         {"parent_id": root, "space_id": space["id"], "name": "shared"})
    folder = directory["id"]
    data = b"abcdefgh01234567" * 4096
    path = "/uploads/" + api.upload(admin, space, "payload", len(data))
    api.call("PATCH", path, 204, admin, data, PATCH)
    api.call("POST", path + "/complete", 202, admin, {})
    file = api.wait(path, admin, "COMPLETED")["result_node_id"]
    node = "/nodes/" + file
    content = node + "/content"
    preview = node + "/preview"

    def move(parent):
        current = api.call("GET", node, auth=admin)
        api.call("PATCH", node, 200, admin, {"parent_id": parent}, {"If-Match": current["etag"]})

    def create():
        key = str(uuid.uuid4())
        cmd = {"node_id": folder, "client_share_id": key}
        link = api.call("POST", "/shares", 201, admin, cmd)
        sid = link["share"]["id"]
        guest = "/shared/" + sid
        api.call("POST", "/shares", 409, admin, cmd)
        listing = api.call("GET", "/shares?client_share_id=" + key, auth=admin)
        require(listing["items"] == [link["share"]], "share lookup")
        grant = api.call("POST", guest + "/access", 200, body={"token": link["token"], "mode": "token"})
        return sid, guest, {"X-ANOF-Share": grant["access_token"]}

    first, a, one = create()
    second, b, two = create()
    api.call("GET", a + content, 404, admin, headers=one)
    move(folder)
    children = api.call("GET", a + "/nodes/" + folder + "/children", headers=one)
    require(children["items"] == [{"id": file, "name": "payload", "size": str(len(data)), "kind": "file"}],
            "children outside shared view")
    api.call("GET", a + content, 404, headers=two)
    api.call("GET", content, 404, member)
    api.call("GET", a + content, 401, "invalid", headers=one)

    def usage():
        return api.call("GET", "/admin/runtime", auth=admin)

    with ExitStack() as stack:
        def hold(resource, headers):
            conn = stack.enter_context(closing(http.client.HTTPConnection("127.0.0.1", api.port, timeout=8)))
            conn.request("GET", "/api/v1" + resource, headers=headers)
            response = stack.enter_context(conn.getresponse())
            expected = 206 if "Range" in headers else 200
            require(response.status == expected, f"download admission expected {expected}, got {response.status}")
            require(response.read(1) == data[:1], "missing or incorrect first byte")
            return response

        # 两个匿名流、同账户两个设备和另一账户共用实例的五个名额。
        started = time.monotonic()
        pending = hold(a + content, one)
        # 模拟已有 Range 未退出时拖动，后续请求不能抢占已有下载。
        hold(b + preview, dict(two, Range="bytes=0-"))
        api.call("GET", b + preview, 429, headers=dict(two, Range="bytes=16000-"))
        api.call("GET", a + preview, 429, headers=one)
        api.call("GET", a + content, 429, headers=one)
        hold(content, {"Authorization": "Bearer " + admin})
        hold(b + preview, {**two, "Authorization": "Bearer " + api.login()})
        api.call("GET", preview, 429, admin)
        api.call("GET", b + content, 429, admin, headers=two)
        hold(b + content, {**two, "Authorization": "Bearer " + member})
        api.call("GET", a + content, 503, headers=one)
        api.call("GET", preview, 503, admin)
        api.call("GET", a + preview, 503, headers=one)
        api.call("GET", b + preview, 503, headers=dict(two, Range="bytes=32000-"))
        api.call("HEAD", b + preview, 200, headers=two)
        api.call("HEAD", b + content, 200, headers=two)
        current = usage()
        require(current["concurrent_downloads"] == 5 and current["anonymous_downloads"] == 2, "pool usage")
        api.call("POST", "/shares/" + first + "/revoke", 204, admin)
        move(root)
        api.call("GET", a + content, 404, headers={**one, "Range": "bytes=1-"})
        api.call("GET", b + content, 404, headers=two)
        # 曾在列表出现的文件已经移出，保存必须重查当前范围。
        api.call("POST", b + "/save", 404, member,
                 {"parent_id": private(api, member)["root_node_id"], "items": [{"node_id": file}]}, two)
        api.call("GET", a + preview, 404, headers={**one, "Range": "bytes=1-"})
        require(pending.read() == data[1:], "revocation interrupted authorized bytes")
        require(time.monotonic() - started >= 1.95, "anonymous rate exceeded")

    deadline = time.monotonic() + 5
    while usage()["concurrent_downloads"]:
        require(time.monotonic() < deadline, "leaked download slots")
        time.sleep(.01)
    move(folder)
    require(api.call("GET", b + preview, 206, headers={**two, "Range": "bytes=10-24"}) == data[10:25],
            "preview not readmitted")
    api.call("HEAD", b + content, 200, headers=two)
    folder_path = "/nodes/" + folder
    tag = api.call("GET", folder_path, auth=admin)["etag"]
    trash = api.call("DELETE", folder_path, 200, admin, headers={"If-Match": tag})
    api.call("POST", "/trash/" + trash["id"] + "/restore", 200, admin, {}, {"If-Match": trash["etag"]})
    api.call("GET", b, 404, headers=two)
    items = [{"share_id": sid} for sid in (first, second)]
    for action in ("revoke", "delete"):
        reply = api.call("POST", "/shares/batch/" + action, 200, admin, {"items": items})
        require([r["outcome"] for r in reply["items"]] == ["SUCCEEDED"] * 2, action)
    require(not api.call("GET", "/shares", auth=admin)["items"], "deleted links listed")

    # 暂停不改原分享，恢复启用后可继续访问。注销和同名重建都不能把它交给新账户。
    member_space = private(api, member)
    owned = api.call("POST", "/nodes", 201, member, {
        "space_id": member_space["id"], "parent_id": member_space["root_node_id"], "name": "private"})
    link = api.call("POST", "/shares", 201, member, {
        "client_share_id": str(uuid.uuid4()), "node_id": owned["id"]})
    visit = "/shared/" + link["share"]["id"]
    token = {"token": link["token"], "mode": "token"}
    header = {"X-ANOF-Share": api.call("POST", visit + "/access", 200, body=token)["access_token"]}
    account = "/admin/users/" + user["id"]
    disabled = api.call("PATCH", account, 200, admin, {"enabled": False}, user_match(user))
    api.call("GET", visit, 404, headers=header)
    enabled = api.call("PATCH", account, 200, admin, {"enabled": True}, user_match(disabled["user"]))
    api.call("GET", visit, 200, headers=header)
    return user, enabled["user"], visit, header, token, link["share"]["id"]


def delete_owner(api, user, enabled, visit, previous, token, sid):
    # 重启划分独立的身份限流窗口。同时验证重启后长期链接仍有效，短会话已清空。
    admin = api.login()
    require(api.call("GET", "/admin/runtime", auth=admin)["concurrent_downloads"] == 0, "restart")
    api.call("GET", visit, 404, headers=previous)
    grant = api.call("POST", visit + "/access", 200, body=token)
    header = {"X-ANOF-Share": grant["access_token"]}
    api.call("GET", visit, 200, headers=header)
    # 管理员按正式流程禁用并注销，旧成员和重建账户不共享测试登录额度。
    account = "/admin/users/" + user["id"]
    disabled = api.call("PATCH", account, 200, admin, {"enabled": False}, user_match(enabled))
    api.call("POST", account + "/deletion", 202, admin,
             {"current_password": PASSWORD}, user_match(disabled["user"]))
    api.call("GET", visit, 404, headers=header)
    api.wait("/admin/users/" + user["id"] + "/deletion", admin, "COMPLETED")
    replacement = api.register(api.call("POST", "/admin/invites", 201, admin, {})["token"])
    require(replacement["id"] != user["id"], "reused owner")
    api.call("POST", visit + "/access", 404, body=token)
    api.call("GET", "/shares/" + sid, 404, api.login(True))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="anof-share-") as base:
        root = Path(base) / "instance"
        root.mkdir(mode=0o700)
        initialize(sys.argv[1], root)
        configure(root, port=0)
        check_configuration(sys.argv[1], root)
        # 显式缩小三个池，验证旧的自定义值仍参与实际准入。
        configure(root, max_concurrent_downloads_total=5, default_concurrent_downloads=2,
                  max_concurrent_anonymous_downloads=2, default_download_rate_kib_s=4, max_anonymous_download_rate_kib_s=32)
        with serving(sys.argv[1], root) as (api, _):
            owner = exercise(api)
        with serving(sys.argv[1], root) as (api, _):
            delete_owner(api, *owner)
