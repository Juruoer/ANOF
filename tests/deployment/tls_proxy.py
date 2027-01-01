#!/usr/bin/env python3
"""有界真实 nginx/TLS + ANOF 进程验收；不安装服务，不修改系统信任库。"""
from contextlib import contextmanager
from datetime import datetime, timedelta, timezone
import argparse
import fcntl
import http.client
import json
import os
from pathlib import Path
import pty
import re
import select
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import termios
import time
import uuid

import transfer_policy

PASSWORD = "isolated-TLS-fixture-password"


def wait_for_share_time(created, *, stable=False):
    """回拨时先等 UTC 恢复，再验证会话、撤销及恢复。不得用尚未生效的链接证明撤销成功。"""
    now = time.time()
    if now >= created and not stable:
        return
    if now < created:
        print(f'UTC behind share creation by {created - now:.3f}s', file=sys.stderr)
    deadline = time.monotonic() + 12
    # UTC 瞬时前跳后可能马上回拨。连续请求可在首次使用前显式检查生效窗口。
    valid_since = None
    while time.monotonic() < deadline:
        if time.time() < created:
            valid_since = None
        elif valid_since is None:
            valid_since = time.monotonic()
        elif time.monotonic() - valid_since >= 0.5:
            return
        time.sleep(0.05)
    raise RuntimeError('UTC did not recover after share creation')


@contextmanager
def share_exchange_time(link):
    """只在请求前检查分享已生效。请求期间发生回拨时保留失败，不自动重发。"""
    created = datetime.fromisoformat(link["share"]["created_at"].replace("Z", "+00:00")).timestamp()
    wait_for_share_time(created)
    before = time.time()
    started = time.monotonic()
    try:
        yield
    except Exception:
        after = time.time()
        elapsed = time.monotonic() - started
        print(f"share age before/after exchange: {before-created:.3f}/{after-created:.3f}s, "
              f"monotonic elapsed: {elapsed:.3f}s", file=sys.stderr)
        raise


def localhost_certificate(base, openssl):
    # 系统校时可能让验证时刻早于签发时刻。有效窗口两端都由本次测试生成。
    now = datetime.now(timezone.utc)
    start = (now - timedelta(minutes=5)).strftime("%Y%m%d%H%M%SZ")
    end = (now + timedelta(days=1)).strftime("%Y%m%d%H%M%SZ")
    (base / "cert-index").touch()
    (base / "cert.conf").write_text(
        "[ca]\ndefault_ca=local\n[local]\ndatabase=cert-index\nserial=cert-serial\nnew_certs_dir=.\n"
        "default_md=sha256\npolicy=identity\nx509_extensions=server\n"
        "[identity]\ncommonName=supplied\n[server]\nsubjectAltName=DNS:localhost\n"
        "basicConstraints=critical,CA:FALSE\nextendedKeyUsage=serverAuth\n")
    with (base / "openssl.log").open("wb") as log:
        for args in (["req", "-new", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost",
                      "-keyout", "key.pem", "-out", "cert.csr"],
                     ["ca", "-selfsign", "-batch", "-rand_serial", "-config", "cert.conf",
                      "-keyfile", "key.pem", "-in", "cert.csr", "-out", "cert.pem", "-notext",
                      "-startdate", start, "-enddate", end]):
            subprocess.run([openssl, *args], cwd=base, stdout=log, stderr=log, check=True, timeout=10)
    return base / "cert.pem", base / "key.pem"


def require(ok, label):
    if not ok:
        raise RuntimeError(label)  # 不打印响应、密码或Cookie。


def initialize(executable, root, nodes=100, key_file=None):
    args = [executable, "init", "--root", str(root), "--admin-login", "administrator",
            "--admin-display-name", "Administrator", "--development-http",
            "--content-budget-bytes", "1048576", "--disk-safety-min-bytes", "0",
            "--disk-safety-percent", "0"]
    if key_file:
        args.extend(["--content-key-file", str(key_file)])
    for name in ("private", "public", "contribution"):
        args += [f"--{name}-bytes", "1048576", f"--{name}-nodes", str(nodes)]
    terminal_password(args)


def terminal_password(args):
    master, slave = pty.openpty()

    def terminal():
        os.setsid()
        fcntl.ioctl(0, termios.TIOCSCTTY, 0)

    proc = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave, preexec_fn=terminal)
    os.close(slave)
    captured = b""
    try:
        for prompt in (b"Administrator password: ", b"Confirm password: "):
            deadline = time.monotonic() + 10
            while prompt not in captured:
                require(time.monotonic() < deadline, "password terminal deadline")
                if select.select([master], [], [], 0.05)[0]:
                    captured += os.read(master, 4096)
                    require(len(captured) < 16384, "password terminal output limit")
            os.write(master, (PASSWORD + "\n").encode())
        require(proc.wait(timeout=10) == 0, "password command failed")
        require(PASSWORD.encode() not in captured, "terminal secret echoed")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        os.close(master)


def ready(proc):
    data = b""
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        require(proc.poll() is None, "ANOF stopped before ready")
        if not select.select([proc.stdout], [], [], 0.05)[0]:
            continue
        data += os.read(proc.stdout.fileno(), 4096)
        require(len(data) < 32768, "startup log bound")
        for line in data.splitlines():
            try:
                record = json.loads(line)
            except ValueError:
                continue
            if record.get("event") == "ANOF_READY":
                return int(record["port"]), data
    raise RuntimeError("ANOF readiness deadline")


def stop(proc, sig=signal.SIGTERM, check=True):
    if proc.poll() is None:
        proc.send_signal(sig)
    try:
        out, _ = proc.communicate(timeout=8)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.communicate(timeout=5)
        raise RuntimeError("process shutdown deadline") from None
    if check:
        require(proc.returncode == 0, "process shutdown failed")
    return out or b""


def proxy_config(deploy, base, tls_port, backend, cert, key):
    # 修改部署示例的环境值；代理/安全策略本身不另写一套。
    template = (deploy / 'nginx/anof.conf').read_text()
    for old, new in [('listen 443 ssl;', f'listen 127.0.0.1:{tls_port} ssl;'),
                     ('cloud.example.test', f'localhost:{tls_port}'),
                     ('/etc/anof/tls/fullchain.pem', str(cert)), ('/etc/anof/tls/privkey.pem', str(key)),
                     ('/var/log/anof/nginx/access.log', str(base / 'access.log')),
                     ('127.0.0.1:8080', f'127.0.0.1:{backend}')]:
        template = template.replace(old, new)
    template = template.replace(f'server_name localhost:{tls_port};', 'server_name localhost;')
    paths = '\n'.join(f'{n}_temp_path {base}/{n};' for n in ['client_body', 'proxy', 'fastcgi', 'uwsgi', 'scgi'])
    text = f'daemon off; master_process off; pid {base}/nginx.pid; error_log {base}/startup.log crit; events {{ worker_connections 32; }} http {{ {paths}\n{template}\n}}'
    return text


def run(args, key_file=None):
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="anof-tls-") as directory:
        base = Path(directory)
        root = base / "instance"
        root.mkdir(mode=0o700)
        initialize(args.anof, root, key_file=key_file)
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        origin = f"https://localhost:{port}"
        config = root / ".anof/config.toml"
        text = config.read_text()
        # 双向传输用例显式对齐两组限额，验证两个方向各自饱和时互不占位。
        for name, value in {"port": "0", "max_concurrent_downloads_total": "5", "default_concurrent_downloads": "2",
                            "lifetime_days": "2", "max_active_per_user": "2",
                            "development_http": "false", "web_enabled": "true",
                            "public_origin": json.dumps(origin), "trusted_proxies": '["127.0.0.1"]'}.items():
            text, count = re.subn(rf"^{name}\s*=.*$", f"{name} = {value}", text, flags=re.MULTILINE)
            require(count == 1, "fixture configuration key missing")
        config.write_text(text)
        cert, key = localhost_certificate(base, args.openssl)
        context = ssl.create_default_context(cafile=str(cert))
        server = proxy = None
        with (base / "server.err").open("wb") as server_err, (base / "proxy.err").open("wb") as proxy_err:
            try:
                server = subprocess.Popen([args.anof, "serve", "--root", str(root)], stdout=subprocess.PIPE,
                                          stderr=server_err)
                backend, startup = ready(server)
                deploy = Path(__file__).resolve().parents[2] / "deploy"
                nginx = proxy_config(deploy, base, port, backend, cert, key)
                conf = base / "nginx.conf"
                conf.write_text(nginx)
                checked = subprocess.run(
                    [args.nginx, "-t", "-e", str(base / "startup.log"), "-p", str(base) + "/", "-c", str(conf)],
                    capture_output=True, timeout=5)
                require(checked.returncode == 0,
                        "private nginx config: " + checked.stderr.decode(errors="replace")[:2048])
                proxy = subprocess.Popen(
                    [args.nginx, "-e", str(base / "startup.log"), "-p", str(base) + "/", "-c", str(conf)],
                    stdout=subprocess.PIPE, stderr=proxy_err)
                deadline = time.monotonic() + 5
                while True:
                    require(proxy.poll() is None, "nginx startup failed")
                    try:
                        with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                            break
                    except OSError:
                        require(time.monotonic() < deadline, "nginx readiness deadline")
                        time.sleep(0.02)

                def call(method, path, expected, data=None, headers=None, direct=False):
                    h = dict(headers or {})
                    if isinstance(data, dict):
                        data = json.dumps(data).encode()
                        h["Content-Type"] = "application/json"
                    conn = http.client.HTTPConnection("127.0.0.1", backend,
                                                      timeout=5) if direct else http.client.HTTPSConnection("localhost",
                                                                                                            port,
                                                                                                            context=context,
                                                                                                            timeout=5)
                    try:
                        conn.request(method, path, body=data, headers=h)
                        response = conn.getresponse()
                        content = response.read(524289)
                        require(len(content) <= 524288, "response limit")
                        require(response.status == expected,
                                f"{method} expected {expected}, received {response.status}")
                        if not direct:
                            cache = response.headers.get_all("Cache-Control", [])
                            private = path.endswith(("/preview", "/content")) and expected in (200, 206, 304, 416)
                            require(cache == (["private, no-store"] if private else ["no-store"]),
                                    f"unexpected proxy cache policy for {method} {expected}: {cache}")
                            require(response.headers.get_all("X-Content-Type-Options") == ["nosniff"],
                                    "missing or duplicate nosniff")
                        fields = {k.lower(): v for k, v in response.getheaders()}
                        value = json.loads(content) if content and fields.get("content-type", "").startswith(
                            "application/json") else content
                        return fields, value
                    finally:
                        conn.close()

                same = {"Origin": origin, "X-ANOF-Request": "1"}
                credentials = {"login": "administrator", "password": PASSWORD, "credential_mode": "cookie"}
                sessions = "/api/v1/auth/sessions"
                info = "/api/v1/server/info"
                _, public = call("GET", info, 200)
                require(public["capabilities"]["cookie_login"] is True, "proxy cookie capability")
                start = time.time()
                agent = "ANOF-Proxy-Sample/17 Linux Firefox/100"
                client = "private-test-device"
                fields, value = call("POST", sessions, 201, dict(credentials, client_name=client),
                                     {**same, "User-Agent": agent, "X-Forwarded-For": "192.0.2.39"})
                require(set(value) == {"user", "expires_at", "credential_mode"}, "cookie login exposed extra fields")
                end = time.time()
                session = fields["set-cookie"]
                age = int(next(x.removeprefix("Max-Age=") for x in session.split("; ") if x.startswith("Max-Age=")))
                expires = datetime.fromisoformat(value["expires_at"]).timestamp()
                require(int(expires - max(start, end)) <= age <= int(expires - min(start, end)), "cookie remaining seconds")
                require(
                    all(x in session for x in ("Secure", "HttpOnly", "SameSite=Strict", "Path=/")),
                    "cookie attributes")
                require("Domain=" not in session, "host cookie domain")
                cookie = session.split(";", 1)[0]
                read = {"Cookie": cookie}
                write = dict(read, **same)
                _, me = call("GET", "/api/v1/users/me", 200, headers=read)
                require(str(uuid.UUID(me["instance_id"])) == me["instance_id"], "instance identity")
                credentials["credential_mode"] = "bearer"
                fields, bearer = call("POST", "/api/v1/auth/sessions", 201, credentials)
                require("set-cookie" not in fields, "bearer set cookie")
                auth = {"Authorization": "Bearer " + bearer["access_token"]}
                call("GET", info, 400, headers={**auth, **read})
                _, devices = call("GET", sessions, 200, headers=read)
                rows = devices["items"]
                require(devices["max_active_sessions"] == 2 and len(rows) == 2 and
                        {r["credential_mode"] for r in rows} == {"cookie", "bearer"}, "mixed sessions")
                for r in rows:
                    current = r["credential_mode"] == "cookie"
                    expiry = (value if current else bearer)["expires_at"]
                    require(r["current"] == current and r["expires_at"] == expiry and
                            datetime.fromisoformat(expiry) - datetime.fromisoformat(r["created_at"]) == timedelta(days=2),
                            "current session or expiry mismatch")
                _, result = call("GET", sessions, 200, headers=auth)
                require(result["items"] == [dict(r, current=not r["current"]) for r in rows], "bearer perspective")
                # 代理覆盖伪造地址，显式名称和推断平台只出现在登录详情及本人会话。
                current = next(r for r in rows if r["current"])
                require((current["source_ip"], current["client_name"], current["platform"]) ==
                        ("127.0.0.1", client, "linux"), "proxy login origin")
                events = "/api/v1/users/me/security-events?type=login_succeeded&limit=1"
                _, page = call("GET", events, 200, headers=read)
                cursor = page["next_cursor"]
                require(cursor, "missing login cursor")
                _, older = call("GET", events + "&cursor=" + cursor, 200, headers=auth)
                details = [p["items"][0]["details"] for p in (page, older)]
                require(any(d["credential_mode"] == "cookie" and d["client_name"] == client and
                            d["source_ip"] == "127.0.0.1" and d["platform"] == "linux" for d in details),
                        "login event lost origin")
                for route in ("/admin/audit-events", "/admin/storage/statistics",
                              "/admin/users/" + value["user"]["id"] + "/security-events"):
                    path = "/api/v1" + route
                    call("GET", path, 200, headers=read)
                    call("GET", path, 403, headers=dict(read, Origin="https://evil.test"))
                target = sessions + "/" + next(r["session_id"] for r in rows if not r["current"])
                call("DELETE", target, 403, headers=read)
                call("GET", "/api/v1/users/me", 200, headers=dict(auth, Cookie="theme=dark"))
                call("GET", "/api/v1/users/me", 401,
                     headers={"Cookie": "__Host-anof_session=" + bearer["access_token"]})
                call("GET", "/api/v1/users/me", 401, headers={"Authorization": "Bearer " + cookie.split("=", 1)[1]})
                call("GET", "/api/v1/users/me", 400, headers=dict(auth, **read))
                bad = dict(write, Origin="https://evil.test")
                fields, _ = call("DELETE", "/api/v1/auth/session", 403, headers=bad)
                require("set-cookie" not in fields, "unsafe origin cleared cookie")
                call("DELETE", "/api/v1/auth/session", 403, headers=dict(read, Origin=origin))
                call("GET", "/api/v1/users/me", 400, headers=read, direct=True)
                call("GET", "/api/v1/users/me", 403, headers=dict(read, Host="evil.test",
                                                                  **{"X-Forwarded-For": "127.0.0.1",
                                                                     "X-Forwarded-Proto": "https"}), direct=True)
                call("GET", "/api/v1/users/me", 421, headers=dict(read, Host="evil.test"))
                # 白名单转发清洗客户端伪造来源，不让它们成为后台身份。
                spoof = dict(read, Forwarded="for=evil",
                             **{"X-Real-IP": "evil", "X-Forwarded-For": "evil", "X-Forwarded-Proto": "http",
                                "X-Forwarded-Host": "evil"})
                call("GET", "/api/v1/users/me", 200, headers=spoof)
                _, spaces = call("GET", "/api/v1/spaces", 200, headers=read)
                space = next(s for s in spaces["items"] if s["kind"] == "private")
                payload = b"\xff\xfe" + ("测" * 16383).encode("utf-16le")
                _, upload = call("POST", "/api/v1/uploads", 201,
                                 {"client_upload_id": str(uuid.uuid4()), "space_id": space["id"],
                                  "parent_id": space["root_node_id"], "name": "content.txt",
                                  "length": str(len(payload))}, write)
                path = "/api/v1/uploads/" + upload["id"]
                call("PATCH", path, 204, payload,
                     dict(write, **{"Content-Type": "application/offset+octet-stream", "Upload-Offset": "0"}))
                call("POST", path + "/complete", 202, {}, write)
                deadline = time.monotonic() + 5
                while True:
                    _, upload = call("GET", path, 200, headers=read)
                    if upload["state"] == "COMPLETED":
                        break
                    require(time.monotonic() < deadline, "upload publication deadline")
                    time.sleep(0.01)
                content_path = "/api/v1/nodes/" + upload["result_node_id"] + "/content"
                fields, downloaded = call("GET", content_path, 200, headers=read)
                require(downloaded == payload, "download bytes differ")
                require(fields["content-disposition"].startswith("attachment"), "download is not attachment")
                call("HEAD", content_path, 200, headers=read)
                _, partial = call("GET", content_path, 206, headers=dict(read, Range="bytes=0-2"))
                require(partial == payload[:3], "range bytes differ")
                # 经代理验证短令牌、限路径 Cookie 与账户 Cookie 的组合。原生下载无需自定义头。
                _, link = call("POST", "/api/v1/shares", 201, {
                    "client_share_id": str(uuid.uuid4()), "node_id": upload["result_node_id"],
                    "password": PASSWORD}, write)
                created = datetime.fromisoformat(link["share"]["created_at"]).timestamp()
                wait_for_share_time(created, stable=True)
                share_id = link["share"]["id"]
                guest = "/api/v1/shared/" + share_id
                shared_file = guest + content_path.removeprefix("/api/v1")
                body = {"mode": "cookie", "token": link["token"]}
                with share_exchange_time(link):
                    fields, challenge = call("POST", guest + "/access", 403, body, same)
                require("set-cookie" not in fields and challenge["error"]["details"] == {"sharer_masked_name": "A***"},
                        "password prompt must not issue credentials")
                body["password"] = PASSWORD
                with share_exchange_time(link):
                    fields, grant = call("POST", guest + "/access", 200, body, same)
                issued = fields["set-cookie"]
                require(grant["access_token"] is None and grant["viewer"] == "anonymous" and
                        all(x in issued.split("; ") for x in ("Secure", "HttpOnly", "SameSite=Strict", "Path=" + guest)),
                        "share cookie attributes")
                share_cookie = issued.split(";", 1)[0]
                anonymous = {"Cookie": share_cookie}
                dual = {"Cookie": share_cookie + "; " + cookie}
                require(call("GET", guest, 200, headers=dual)[1]["viewer"] == "member", "account not recognized")
                # 同源原生请求只带 Cookie。经代理仍须保留判型、安全头、条件与字节边界。
                require(grant["sharer_masked_name"] == "A***", "share origin")
                for route, creds in ((content_path, read), (shared_file, anonymous), (shared_file, dual)):
                    resource = route.removesuffix("content") + "preview"
                    fields, empty = call("HEAD", resource, 200, headers=dict(creds, Range="bytes=0-1"))
                    tag = fields["etag"]
                    require(not empty and fields["content-length"] == str(len(payload)) and
                            fields["content-type"] == "text/plain; charset=utf-16" and
                            fields["content-disposition"] == "inline", "proxy preview HEAD")
                    fields, sample = call("GET", resource, 206,
                                          headers={**creds, "If-Range": tag, "Range": "bytes=7-99"})
                    require(sample == payload[7:100] and fields["content-range"] == f"bytes 7-99/{len(payload)}"
                            and fields["content-type"] == "text/plain; charset=utf-16" and fields["etag"] == tag
                            and fields["content-disposition"] == "inline"
                            and fields["x-content-type-options"] == "nosniff"
                            and fields["content-security-policy"] == "sandbox; default-src 'none'; frame-ancestors 'none'"
                            and fields["cache-control"].replace(" ", "") == "private,no-store", "proxy preview headers")
                    call("GET", resource, 304, headers={**creds, "If-None-Match": tag})
                    call("GET", resource, 412, headers={**creds, "If-Match": '"stale"'})
                    call("GET", resource, 416, headers=dict(creds, Range=f"bytes={len(payload)}-"))
                # 保存要求账户与分享 Cookie 同时有效，且必须携带写保护头。
                _, dest = call("POST", "/api/v1/nodes", 201, {
                    "name": "saved", "space_id": space["id"], "parent_id": space["root_node_id"]}, write)
                save = {"parent_id": dest["id"], "items": [{"node_id": upload["result_node_id"]}]}
                call("POST", guest + "/save", 403, save, dual)
                _, saved = call("POST", guest + "/save", 200, save, {**dual, **same})
                saved_id = saved["items"][0]["result_node_id"]
                require(saved_id != upload["result_node_id"], "save reused node")
                call("HEAD", shared_file, 200, headers=anonymous)
                _, part = call("GET", shared_file, 206, headers=dict(dual, Range="bytes=1-5"))
                require(part == payload[1:6], "shared range")
                with share_exchange_time(link):
                    _, token_grant = call("POST", guest + "/access", 200, dict(body, mode="token"), same)
                token_headers = {"X-ANOF-Share": token_grant["access_token"]}
                require(call("GET", shared_file, 200, headers=token_headers)[1] == payload, "shared token download")
                call("GET", shared_file, 400, headers={**anonymous, **token_headers})
                call("POST", "/api/v1/shares/" + share_id + "/revoke", 204, headers=write)
                call("GET", shared_file, 404, headers=dict(dual, Range="bytes=1-5"))
                call("GET", shared_file, 404, headers=token_headers)
                call("GET", shared_file.removesuffix("content") + "preview", 404, headers=dict(dual, Range="bytes=7-99"))
                require(call("GET", "/api/v1/nodes/" + saved_id + "/preview", 200, headers=read)[1] == payload,
                        "revocation affected saved copy")
                _, invite = call("POST", "/api/v1/admin/invites", 201, {}, auth)
                member = {"login": "member", "password": PASSWORD, "credential_mode": "bearer"}
                call("POST", "/api/v1/auth/register", 201, {**member, "display_name": "Member", "invite_token": invite["token"]})
                _, session = call("POST", "/api/v1/auth/sessions", 201, member)
                other = {"Authorization": "Bearer " + session["access_token"]}
                _, member_spaces = call("GET", "/api/v1/spaces", 200, headers=other)
                other_space = next(s for s in member_spaces["items"] if s["kind"] == "private")
                # 传输策略夹具用明文 .part 的精确字节数同步请求，密文槽不具有相同布局。
                if key_file is None:
                    transfer_policy.exercise(call, lambda: http.client.HTTPSConnection("localhost", port, context=context, timeout=8),
                                             root, space, read, write, auth, other, other_space, content_path, payload)
                call("DELETE", target, 404, headers=other)
                fields, _ = call("DELETE", target, 204, headers=write)
                require("set-cookie" not in fields, "revoking another session changed the cookie")
                call("DELETE", target, 404, headers=write)
                call("GET", sessions, 401, headers=auth)
                call("POST", sessions + "/revoke-others", 403, headers=read)
                fields, _ = call("POST", sessions + "/revoke-others", 204, headers=write)
                require("set-cookie" not in fields, "no-op changed the cookie")
                _, fresh = call("POST", sessions, 201, credentials)
                fields, _ = call("DELETE", "/api/v1/auth/session", 204, headers=write)
                require("Max-Age=0" in fields["set-cookie"], "logout did not clear")
                call("GET", "/api/v1/users/me", 401, headers=read)
                call("GET", "/api/v1/users/me", 200, headers=other)
                call("GET", sessions, 200, headers={"Authorization": "Bearer " + fresh["access_token"]})
                stop(proxy, signal.SIGQUIT)
                proxy = None
                logs = startup + stop(server)
                server = None
                logs += (base / "access.log").read_bytes()
                logs += (base / "server.err").read_bytes() + (base / "startup.log").read_bytes()
                for secret in (agent, client, cursor, PASSWORD, cookie, bearer["access_token"], fresh["access_token"], link["token"],
                               share_cookie.split("=", 1)[1], token_grant["access_token"]):
                    require(secret.encode() not in logs, "secret found in process logs")
                # 正常停止后锁已释放，真实本地校验无需恢复或重建。
                result = subprocess.run([args.anof, "--json", "config", "validate", "--root", str(root)],
                                        capture_output=True, timeout=5)
                require(result.returncode == 0, "instance lease not released")
            finally:
                failing = sys.exc_info()[0] is not None
                cleanup_failed = False
                for proc in (proxy, server):
                    if proc is not None:
                        try:
                            stop(proc, check=False)
                        except RuntimeError:
                            cleanup_failed = True
                if cleanup_failed and not failing:
                    raise RuntimeError("child process cleanup deadline")
    print("TLS proxy, mode isolation, same-origin, upload/download and shutdown acceptance passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for name in ("anof", "nginx", "openssl"):
        parser.add_argument("--" + name, required=True)
    options = parser.parse_args()
    run(options)
    with tempfile.TemporaryDirectory(dir=Path.home()) as keys:
        master = Path(keys) / "master"
        master.write_bytes(os.urandom(32))
        master.chmod(0o400)
        run(options, master)
