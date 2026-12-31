"""上传、下载在同一个真实实例和 TLS 代理上分别验证准入。"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, closing
from threading import Barrier
import json
import time
import uuid


def exercise(call, connect, root, space, read, write, auth, other, other_space, content, payload):
    api = "/api/v1"
    base = api + "/uploads"
    def create(target_space, headers, length=3):
        _, row = call("POST", base, 201, {"client_upload_id": str(uuid.uuid4()),
                      "space_id": target_space["id"], "parent_id": target_space["root_node_id"],
                      "name": str(uuid.uuid4()), "length": str(length)}, headers)
        return base + "/" + row["id"]

    def patch_headers(headers, offset=0):
        return {**headers, "Content-Type": "application/offset+octet-stream", "Upload-Offset": str(offset)}

    def denied(path, headers, status, code):
        _, body = call("PATCH", path, status, b"abc", patch_headers(headers))
        assert body["error"]["code"] == code
        assert call("HEAD", path, 200, headers=headers)[0]["upload-offset"] == "0"

    def set_policy(path, data):
        fields, _ = call("GET", path, 200, headers=read)
        return call("PUT", path, 200, data, {**write, "If-Match": fields["etag"]})

    def hold_patch(stack, headers, path):
        conn = stack.enter_context(closing(connect()))
        conn.request("PATCH", path, body=b"a", headers={**patch_headers(headers), "Content-Length": "3"})
        part = root / ".anof/uploads" / (path.rsplit("/", 1)[1] + ".part")
        deadline = time.monotonic() + 4
        while part.stat().st_size != 1:
            if time.monotonic() >= deadline:
                raise AssertionError("PATCH did not persist its first byte")
            time.sleep(.005)
        return conn

    def finish(conn):
        conn.send(b"bc")
        response = conn.getresponse()
        assert response.status == 204 and response.getheader("Upload-Offset") == "3"
        response.read()

    def publish(path, expected=b"abc", owner=auth):
        call("POST", path + "/complete", 202, {}, owner)
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            _, row = call("GET", path, 200, headers=owner)
            if row["state"] == "COMPLETED":
                resource = api + "/nodes/" + row["result_node_id"] + "/content"
                _, data = call("GET", resource, 200, headers=owner)
                assert data == expected
                return resource
        raise AssertionError("uploaded file not published")

    _, own = call("GET", api + "/users/me/upload-concurrency", 200, headers=read)
    count = api + "/admin/users/" + own["user_id"] + "/upload-concurrency"
    user_rates = api + "/admin/users/" + own["user_id"] + "/transfer-rates"
    defaults = api + "/admin/transfer-rate-defaults"
    assert own["effective"] == 2 and own["instance_max"] == 5
    spare = create(other_space, other)
    paths = [create(space, write) for _ in range(3)]
    with ExitStack() as stack:
        first = hold_patch(stack, write, paths[0])
        second = hold_patch(stack, auth, paths[1])
        denied(paths[0], auth, 409, "UPLOAD_BUSY")
        denied(paths[2], write, 429, "UPLOAD_CONCURRENCY_LIMIT_REACHED")
        call("PATCH", spare, 204, b"abc", patch_headers(other))
        finish(second)
        publish(paths[1])
        finish(first)
        publish(paths[0])

    member_file = publish(spare, owner=other)
    download = count.replace("upload-concurrency", "download-concurrency")
    self_download = api + "/users/me/download-concurrency"
    initial, policy = call("GET", download, 200, headers=read)
    assert policy == own and policy == call("GET", self_download, 200, headers=auth)[1]
    call("GET", download, 403, headers=other)
    for invalid in (0, 17):
        call("PUT", download, 400, {"override": invalid}, {**write, "If-Match": initial["etag"]})
    updated, policy = set_policy(download, {"override": 16})
    assert policy["effective"] == 5 and policy["override"] == 16
    assert set_policy(download, {"override": 16})[0]["etag"] == updated["etag"]
    for stale in (initial["etag"], call("GET", count, 200, headers=read)[0]["etag"]):
        call("PUT", download, 412, {"override": 16}, {**write, "If-Match": stale})

    old = call("GET", count, 200, headers=read)[0]["etag"]
    gate = Barrier(2)
    def compare_and_set(value, headers):
        with closing(connect()) as conn:
            gate.wait(timeout=3)
            conn.request("PUT", count, body=json.dumps({"override": value}),
                         headers={**headers, "Content-Type": "application/json", "If-Match": old})
            response = conn.getresponse()
            result = json.loads(response.read())
            if response.status == 412:
                assert result["error"]["code"] == "PRECONDITION_FAILED"
            return response.status, value

    with ThreadPoolExecutor(max_workers=2) as pool:
        updates = [pool.submit(compare_and_set, value, headers) for value, headers in ((9, auth), (10, write))]
        outcomes = sorted(job.result() for job in updates)
    assert [status for status, _ in outcomes] == [200, 412]
    assert call("GET", count, 200, headers=read)[1]["override"] == outcomes[0][1]
    set_policy(count, {"override": 10})
    for uploads, downloads in ((5, 0), (0, 5), (5, 5)):
        spare = create(other_space, other)
        set_policy(defaults, {"upload_kib_s": None, "download_kib_s": 1})
        with ExitStack() as stack:
            paths = [create(space, auth) for _ in range(uploads)]
            patches = [hold_patch(stack, auth, path) for path in paths]
            responses = []
            for i in range(downloads):
                conn = stack.enter_context(closing(connect()))
                conn.request("GET", content, headers=read if i % 2 else auth)
                response = stack.enter_context(conn.getresponse())
                assert response.status == 200 and response.read(1) == payload[:1]
                responses.append((conn, response))
            if downloads:
                set_policy(download, {"override": 1})
                assert call("GET", content, 503, headers=auth)[1]["error"]["code"] == "TEMPORARILY_UNAVAILABLE"
                assert call("GET", member_file, 503, headers=other)[1]["error"]["code"] == "TEMPORARILY_UNAVAILABLE"
                call("HEAD", content, 200, headers=read)
                conn, response = responses.pop()
                response.close()
                conn.close()
                set_policy(download, {"override": None})
                # 代理断连后等文件关闭，再接纳另一账户的下载。
                deadline = time.monotonic() + 5
                while True:
                    with closing(connect()) as probe:
                        probe.request("GET", member_file, headers=other)
                        reply = probe.getresponse()
                        body = reply.read()
                        if reply.status == 200:
                            assert body == b"abc"
                            break
                        assert reply.status == 503 and time.monotonic() < deadline
                        time.sleep(.01)
                set_policy(download, {"override": 5})
            else:
                call("GET", member_file, 200, headers=other)
            if uploads:
                denied(spare, other, 503, "TEMPORARILY_UNAVAILABLE")
                finish(patches.pop())
            call("PATCH", spare, 204, b"abc", patch_headers(other))
            set_policy(defaults, {"upload_kib_s": None, "download_kib_s": 0})
            for _, response in responses:
                assert response.read() == payload[1:]
            for conn in patches:
                finish(conn)
        if uploads == 5:
            for path in paths[:2]:
                publish(path)
    set_policy(download, {"override": None})
    set_policy(count, {"override": None})

    set_policy(defaults, {"upload_kib_s": 1, "download_kib_s": 1})
    effective = call("GET", api + "/users/me/transfer-rates", 200, headers=other)[1]["effective"]
    assert effective == {"upload_kib_s": 1, "download_kib_s": 1}
    # 两个凭据以附件和预览共同传送 4 KiB；即使从满桶开始也至少要 3 秒。
    start = time.monotonic()
    with ExitStack() as stack:
        pending = []
        for headers, resource in ((read, content), (auth, content.removesuffix("content") + "preview")):
            conn = stack.enter_context(closing(connect()))
            conn.request("GET", resource, headers={**headers, "Range": "bytes=0-2047"})
            pending.append(conn)
        for conn in pending:
            response = conn.getresponse()
            assert response.status == 206 and response.read() == payload[:2048]
    assert time.monotonic() - start >= 2.95
    # 断开未完成 PATCH，由另一会话按服务端确认的偏移续传。
    sample = payload[:1024]
    resumable = create(space, auth, len(sample))
    with closing(connect()) as conn:
        conn.request("PATCH", resumable, body=sample[:64],
                     headers={**patch_headers(write), "Content-Length": str(len(sample))})
        part = root / ".anof/uploads" / (resumable.rsplit("/", 1)[1] + ".part")
        deadline = time.monotonic() + 4
        while part.stat().st_size < 64:
            if time.monotonic() >= deadline:
                raise AssertionError("low-rate upload made no progress")
            time.sleep(.005)
    offset = int(call("HEAD", resumable, 200, headers=auth)[0]["upload-offset"])
    assert 0 <= offset <= 64
    deadline = time.monotonic() + 5
    while True:
        with closing(connect()) as conn:
            conn.request("PATCH", resumable, body=sample[offset:], headers=patch_headers(auth, offset))
            response = conn.getresponse()
            body = response.read()
            if response.status == 204:
                assert response.getheader("Upload-Offset") == str(len(sample))
                break
            if (response.status != 409 or json.loads(body)["error"]["code"] not in
                    ("UPLOAD_BUSY", "UPLOAD_OFFSET_MISMATCH") or time.monotonic() >= deadline):
                raise AssertionError(f"resume failed: {response.status} {body!r}")
            # 关闭处理可能晚于 HEAD。重新读取服务端偏移后再提交。
            offset = int(call("HEAD", resumable, 200, headers=auth)[0]["upload-offset"])
            time.sleep(.01)
    publish(resumable, sample)
    set_policy(user_rates, {"upload_kib_s": 0, "download_kib_s": 0})
    assert call("GET", api + "/users/me/transfer-rates", 200, headers=other)[1]["effective"] == effective
    set_policy(user_rates, {"upload_kib_s": None, "download_kib_s": None})
    assert call("GET", api + "/users/me/transfer-rates", 200, headers=auth)[1]["effective"] == effective
    set_policy(defaults, {"upload_kib_s": None, "download_kib_s": None})
