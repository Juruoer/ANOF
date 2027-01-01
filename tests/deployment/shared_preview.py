"""用两个账户在明文和加密实例中验证分享保存、预览与原件清理后的独立读取。"""
from datetime import datetime
import hashlib
import http.client
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid

from account_deletion import serving
from content_maintenance import publish
from tls_proxy import initialize, require, share_exchange_time, wait_for_share_time, PASSWORD
from upload_window import configure, private


def read(api, path, status, token=None, headers=None, method="GET"):
    """读取有界响应，失败时不打印实际链接、文件或令牌。"""
    fields = dict(headers or {})
    if token:
        fields["Authorization"] = "Bearer " + token
    conn = http.client.HTTPConnection("127.0.0.1", api.port, timeout=5)
    try:
        conn.request(method, "/api/v1" + path, headers=fields)
        response = conn.getresponse()
        require(response.status == status, f"{method} {path.rsplit('/', 1)[-1]} expected {status}, got {response.status}")
        data = response.read(524289)
        require(len(data) <= 524288 and (method != "HEAD" or not data), "response bounds")
        return {k.lower(): v for k, v in response.getheaders()}, data
    finally:
        conn.close()


def preview(api, path, token, headers, data, mime="text/plain"):
    """从首部跳到尾部，再跨认证块回读，核对所有范围都来自同一对象。"""
    tag = '"sha256-' + hashlib.sha256(data).hexdigest() + '"'
    head, _ = read(api, path, 200, token, dict(headers, Range="bytes=9-12"), "HEAD")
    require(head["etag"] == tag and head["content-length"] == str(len(data)) and
            head["content-type"] == mime and head["content-disposition"] == "inline", "preview metadata")
    fields, body = read(api, path, 200, token, headers)
    require(fields["content-type"] == mime and fields["etag"] == tag and body == data, "full preview")
    parts = {}
    for lo, hi in ((0, 101), (65537, len(data) - 1), (102, 65536)):
        fields, part = read(api, path, 206, token, {**headers, "Range": f"bytes={lo}-{hi}", "If-Range": tag})
        require(fields["content-type"] == mime and fields["etag"] == tag and fields["content-range"] == f"bytes {lo}-{hi}/{len(data)}" and
                fields["content-length"] == str(hi - lo + 1) and part == data[lo:hi + 1], "preview range")
        parts[lo] = part
    require(b"".join(parts[i] for i in sorted(parts)) == data, "preview concatenation")
    fields, body = read(api, path, 304, token, {**headers, "If-None-Match": tag})
    require(not body and fields["etag"] == tag, "conditional preview")
    read(api, path, 412, token, {**headers, "If-Match": '"stale"'})
    fields, body = read(api, path, 416, token, dict(headers, Range=f"bytes={len(data)}-"))
    require(not body and fields["content-range"] == f"bytes */{len(data)}", "unsatisfied range")
    fields, body = read(api, path, 200, token, {**headers, "Range": "bytes=1-3", "If-Range": '"old"'})
    require(body == data and "content-range" not in fields, "fallback must restart at zero")
    fields, body = read(api, path.removesuffix("preview") + "content", 200, token, headers)
    require(fields["etag"] == tag and fields["content-type"] == "application/octet-stream" and
            fields["content-disposition"].startswith("attachment") and body == data, "attachment regression")


def samples():
    """同一组区间跨过 UTF-16 代理对、ID3 填充区或 mdat。轨道结构只用于判型。"""
    for order, bom in (("le", b"\xff\xfe"), ("be", b"\xfe\xff")):
        data = bom + ("测" * 32766 + "😀尾").encode("utf-16" + order)
        yield order, data, "text/plain; charset=utf-16"
    frame = b"\xff\xfb\x90\x00" + bytes(413)
    yield "id3", b"ID3\x03\0\0\0\x08\0\0" + bytes(131072) + frame * 2, "audio/mpeg"

    def box(tag, body):
        return (len(body) + 8).to_bytes(4, "big") + tag + body

    def track(kind):
        return box(b"trak", box(b"mdia", box(b"hdlr", bytes(8) + kind + bytes(12))))

    movie = box(b"mdat", bytes(98304)) + box(b"moov", track(b"soun") + box(b"free", bytes(65536)) + track(b"vide"))
    for brand, mime in ((b"qt  ", "video/quicktime"), (b"isom", "video/mp4")):
        yield mime.split("/")[1], box(b"ftyp", brand + bytes(4)) + movie, mime


def exercise(exe, base, key):
    root, scratch = base / "instance", base / "work"
    root.mkdir(mode=0o700)
    scratch.mkdir(mode=0o700)
    if key:
        key.touch(mode=0o600)
        key.write_bytes(os.urandom(32))
    initialize(exe, root, key_file=key)
    configure(root, port=0)
    data = b"x" * 32767 + "测试".encode() + b"abcdef" * 7000
    with serving(exe, root) as (api, _):
        admin = api.login()
        owner = private(api, admin)
        user = api.register(api.call("POST", "/admin/invites", 201, admin, {})["token"])

        def directory(parent, name):
            return api.call("POST", "/nodes", 201, admin, {
                "parent_id": parent, "space_id": owner["id"], "name": name})["id"]

        folder = directory(owner["root_node_id"], "source")
        empty = directory(folder, "empty")
        source = dict(owner, root_node_id=folder)
        file = publish(api, admin, source, "source.html", data).split("/")[2]
        binary = publish(api, admin, source, "fake.png", b"%PDF-1.7").split("/")[2]
        link = api.call("POST", "/shares", 201, admin, {
            "client_share_id": str(uuid.uuid4()), "node_id": folder, "password": PASSWORD})
        # WSL 校时可能在创建与首次访问之间回拨。先确认分享连续生效，再验证整组请求。
        # 此后不重发失败请求，避免将 404 误当成密码错误或撤销成功。
        created = datetime.fromisoformat(link["share"]["created_at"].replace("Z", "+00:00")).timestamp()
        wait_for_share_time(created, stable=True)
        management = "/shares/" + link["share"]["id"]
        guest = "/shared/" + link["share"]["id"]
        request = {"mode": "token", "token": link["token"]}
        with share_exchange_time(link):
            challenge = api.call("POST", guest + "/access", 403, body=request)["error"]
        require(challenge["code"] == "SHARE_PASSWORD_REQUIRED" and
                challenge["details"] == {"sharer_masked_name": "A***"}, "challenge")
        with share_exchange_time(link):
            wrong = api.call("POST", guest + "/access", 403, body=dict(request, password="bad-password"))["error"]
        require(wrong["code"] == "SHARE_PASSWORD_INVALID" and not wrong["details"], "password failure")
        with share_exchange_time(link):
            grant = api.call("POST", guest + "/access", 200, body=dict(request, password=PASSWORD))
        require(grant["viewer"] == "anonymous" and grant["sharer_masked_name"] == "A***", "grant")
        access = {"X-ANOF-Share": grant["access_token"]}
        member = api.login(True)
        visit = api.call("GET", guest, 200, member, headers=access)
        require(visit["viewer"] == "member" and visit["sharer_masked_name"] == "A***", "reuse after login")
        path = "/nodes/" + file + "/preview"
        preview(api, path, admin, {}, data)
        headers, _ = read(api, path, 404, member)
        require(not {"etag", "content-disposition", "content-range"} & headers.keys(), "private metadata")
        routes = (("", admin, {}), (guest, None, access), (guest, member, access))
        for prefix, token, fields in routes:
            bad = prefix + "/nodes/" + binary + "/preview"
            read(api, bad, 415, token, fields, "HEAD")
            _, error = read(api, bad, 415, token, {**fields, "If-None-Match": "*"})
            require(json.loads(error)["error"]["code"] == "PREVIEW_UNSUPPORTED", "unsupported before conditions")
        read(api, guest + path, 206, None, dict(access, Range="bytes=32-99"))
        previous = private(api, member)
        target = previous["root_node_id"]

        def save(who, status, *ids):
            return api.call("POST", guest + "/save", status, who,
                            {"parent_id": target, "items": [{"node_id": i} for i in ids]}, access)

        save(None, 401, folder)
        save(admin, 404, folder)  # 其他账户的私有目标不可见。
        save(member, 400, folder, file)
        before = api.call("GET", "/admin/storage", auth=admin)
        first = save(member, 200, folder)["items"][0]
        require(first["id"] == folder and first["outcome"] == "SUCCEEDED", "directory save")
        copied = first["result_node_id"]
        page = api.call("GET", "/nodes/" + copied + "/children", auth=member)
        children = {n["name"]: n["id"] for n in page["items"]}
        require(set(children) == {"empty", "source.html", "fake.png"} and
                {copied, *children.values()}.isdisjoint({folder, empty, file, binary}), "independent subtree")
        rows = save(member, 200, file, empty)["items"]
        require([r["outcome"] for r in rows] == ["SUCCEEDED", "SUCCEEDED"], "save individual nodes")
        single = rows[0]["result_node_id"]
        partial = save(member, 200, file, binary)["items"]
        require(partial[0] == {"id": file, "outcome": "REJECTED", "code": "NAME_CONFLICT"} and
                partial[1]["id"] == binary and partial[1]["outcome"] == "SUCCEEDED", "conflict then success")
        # 只收到 HTTP 状态行和头，丢弃整批回执。另开连接查目录和扣账，不重发保存命令。
        destination = rows[1]["result_node_id"]
        api.call("POST", guest + "/save", 200, member,
                 {"parent_id": destination, "items": [{"node_id": file}]}, access, discard=True)
        found = api.call("GET", "/nodes/" + destination + "/children", auth=member)["items"]
        require(len(found) == 1 and found[0]["name"] == "source.html", "lost response changed saved subtree")
        copies = (single, copied, *children.values(), destination, partial[1]["result_node_id"], found[0]["id"])
        require(len(set(copies)) == 8, "saved nodes reused an ID")
        for new in copies:
            require(api.call("GET", "/nodes/" + new, auth=member)["created_by"] == user["id"], "recipient ownership")
        after = api.call("GET", "/admin/storage", auth=admin)
        quota = private(api, member)["quota"]
        require(int(quota["used"]["nodes"]) - int(previous["quota"]["used"]["nodes"]) == 8 and
                int(quota["used"]["bytes"]) == 3 * len(data) + 16 and quota["reserved"] == previous["quota"]["reserved"],
                "logical charges")
        require(after["retained_bytes"] == before["retained_bytes"] and
                int(after["used_nodes"]) - int(before["used_nodes"]) == 8, "physical accounting")
        require(api.call("GET", management, auth=admin)["download_count"] == "0", "preview or save counted")
        for token in (member, None):
            preview(api, guest + path, token, access, data)
        # 保存与扣账检查结束后再向被分享目录添加样本，避免改变上面的目录快照。
        for name, payload, mime in samples():
            resource = publish(api, admin, source, name, payload).removesuffix("content") + "preview"
            for prefix, token, fields in routes:
                preview(api, prefix + resource, token, fields, payload, mime)
        replacement = api.login(True)
        api.call("POST", "/auth/sessions/revoke-others", 204, replacement)
        read(api, guest + path, 401, member, access)
        read(api, guest + path, 200, None, access)
        member = replacement
        read(api, guest + path, 200, member, access)
        api.call("POST", management + "/revoke", 204, admin)
        read(api, guest + path, 404, member, dict(access, Range="bytes=0-1"))
        read(api, guest + path, 404, None, access, "HEAD")
        save(member, 404, file)
        original = "/nodes/" + folder
        tag = api.call("GET", original, auth=admin)["etag"]
        trash = api.call("DELETE", original, 200, admin, headers={"If-Match": tag})
        api.call("DELETE", "/trash/" + trash["id"], 204, admin, headers={"If-Match": trash["etag"]})
        saved = "/nodes/" + children["source.html"] + "/preview"
        preview(api, saved, member, {}, data)
    check = subprocess.run([exe, "--json", "fsck", "--full", "--root", root, "--work-dir", scratch],
                           capture_output=True, timeout=20)
    require(check.returncode == 0, f"FSCK exit {check.returncode}, encrypted={bool(key)}")
    with serving(exe, root) as (api, _):
        member = api.login(True)
        preview(api, saved, member, {}, data)
        require(api.call("GET", "/nodes/" + single + "/content", auth=member) == data, "restart lost file")
        require(private(api, member)["quota"]["used"] == quota["used"], "restart changed quota")


if __name__ == "__main__":
    for encrypted in (False, True):
        with tempfile.TemporaryDirectory() as work, tempfile.TemporaryDirectory(dir=Path.home()) as keys:
            exercise(sys.argv[1], Path(work), Path(keys) / "master" if encrypted else None)
