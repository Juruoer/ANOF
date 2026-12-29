#!/usr/bin/env python3
"""安装到私有前缀，演练实际部署示例及停机备份/新目录恢复；不启用主机服务。"""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from threading import Barrier
import argparse
import ctypes
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import ssl
import sys
import subprocess
import tempfile
import time
import uuid
from tls_proxy import localhost_certificate, initialize, ready, stop, require, PASSWORD


def wait_for_share_time(created):
    """回拨时先等 UTC 恢复，再验证会话、撤销及恢复。不得用尚未生效的链接证明撤销成功。"""
    now = time.time()
    if now >= created:
        return
    print(f'UTC behind share creation by {created - now:.3f}s', file=sys.stderr)
    deadline = time.monotonic() + 12
    # 短暂向前跳变也可能马上回拨。只在已观察到回拨时检查连续有效的时间窗口。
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


def command(args, expected=0):
    result = subprocess.run([str(x) for x in args], capture_output=True, timeout=30)
    require(result.returncode == expected, f'command {args[0]} {args[1]} exited {result.returncode}, expected {expected}')
    require(len(result.stdout) + len(result.stderr) < 1024 * 1024, 'command output bound')
    return result


def unused_port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def run(args, content_key=None):
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix='anof-install-') as directory:
        base = Path(directory)
        stage = base / 'runtime'
        command([args.cmake, '--install', args.build, '--prefix', stage, '--component', 'Runtime'])
        # 移动整个安装前缀，确认不依赖安装时路径或构建机SQLite绝对位置。
        prefix = base / 'relocated'
        stage.rename(prefix)
        executable = prefix / args.bindir / 'anof'
        data = prefix / args.datadir / 'anof'
        deploy = data / 'deploy'
        require((data / 'CHANGELOG.md').is_file(), 'changelog installation absent')
        require((data / 'SECURITY.md').is_file(), 'security policy installation absent')
        for arguments in [['--version'], ['serve', '--version']]:
            result = command([executable, *arguments])
            require(result.stdout == f'ANOF {args.anof_version}\n'.encode() and result.stderr == b'',
                    'installed version output mismatch')
        spec = (data / 'api/openapi.yaml').read_bytes()
        require(spec == (Path(__file__).resolve().parents[2] / 'api/openapi.yaml').read_bytes()
                and f'  version: {args.anof_version}\n'.encode() in spec, 'installed API specification mismatch')
        needed = command(['readelf', '-d', executable]).stdout.decode()
        require(not re.search(r'NEEDED.*\[/[^]]*sqlite', needed), 'absolute SQLite DT_NEEDED')
        linked = command(['ldd', executable]).stdout.decode()
        require('not found' not in linked, 'missing dynamic dependency')
        sqlite_line = next(line for line in linked.splitlines() if 'sqlite' in line)
        require(str(prefix) in sqlite_line, 'SQLite did not resolve installed private library')
        library = next((prefix / args.libdir / 'anof').glob('libsqlite3.so*'))
        sqlite = ctypes.CDLL(str(library)); sqlite.sqlite3_libversion.restype = ctypes.c_char_p
        require(sqlite.sqlite3_libversion().decode() == args.sqlite_version, 'SQLite runtime version mismatch')
        root = base / 'instance'; root.mkdir(mode=0o700)
        initialize(str(executable), root, key_file=content_key)
        limit = [executable, '--json', 'users', 'limit']
        command([*limit, 'set', '--root', root, '--max-users', '23'])
        if not args.nginx:
            config = root / '.anof/config.toml'
            config.write_text(re.sub(r'^port = .*$', 'port = 0', config.read_text(), flags=re.M))
            server = subprocess.Popen([str(executable), 'serve', '--root', str(root)],
                                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            try:
                port, _ = ready(server)
                command([*limit, 'set', '--root', root, '--max-users', '24'], 3)
                connection = http.client.HTTPConnection('127.0.0.1', port, timeout=5)
                try:
                    connection.request('GET', '/health/ready')
                    response = connection.getresponse()
                    require(response.status == 200 and json.loads(response.read(1024)) == {'status':'ready'}, 'installed server not ready')
                finally:
                    connection.close()
            finally:
                stop(server)
            command([executable, '--json', 'config', 'validate', '--root', root])
            current = config.read_text()
            old_config = current.split('[content]')[0]
            require(old_config != current, 'missing content configuration')
            config.write_text(old_config)
            rejected = command([executable, '--json', 'config', 'validate', '--root', root], 3)
            reason = json.loads(rejected.stderr)
            require(reason['code'] == 'INVALID_ARGUMENT' and reason['outcome'] == 'not_started',
                    'unexpected old configuration rejection')
            require(config.read_text() == old_config, 'old configuration changed')
            config.write_text(current)
            marker = root / '.anof/instance.json'
            original = json.loads(marker.read_bytes())
            require(original['format_version'] == 13, 'instance format')
            marker.write_text(json.dumps({**original, 'format_version': 12}) + '\n')
            command([*limit, 'show', '--root', root], 3)
            require(json.loads(marker.read_bytes())['format_version'] == 12, 'old marker changed')
            return
        config = root / '.anof/config.toml'
        tls_port = unused_port()
        origin = f'https://localhost:{tls_port}'
        config_text = (deploy / 'config.toml').read_text().replace('https://cloud.example.test', origin)
        config_text = re.sub(r'^port = .*$', 'port = 0', config_text, flags=re.M)
        config_text = re.sub(r'^disk_safety_min_bytes = .*$', 'disk_safety_min_bytes = 0', config_text, flags=re.M)
        if content_key:
            config_text = config_text.replace('mode = "plain"', 'mode = "xchacha20poly1305-v1"\nkey_file = ' + json.dumps(str(content_key)))
        config.write_text(config_text)
        command([executable, '--json', 'config', 'validate', '--root', root])
        # 占用端口拒绝后实例锁必须可重新取得。
        with socket.socket() as blocker:
            blocker.bind(('127.0.0.1', 0)); blocker.listen()
            config.write_text(config_text.replace('port = 0', f'port = {blocker.getsockname()[1]}'))
            command([executable, 'serve', '--root', root], 4)
        config.write_text(config_text)
        command([executable, '--json', 'config', 'validate', '--root', root])
        cert, key = localhost_certificate(base, args.openssl)
        context = ssl.create_default_context(cafile=str(cert))
        server = proxy = None
        secrets = [PASSWORD]
        logs = b''
        try:
            server = subprocess.Popen([str(executable), 'serve', '--root', str(root)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            backend, startup = ready(server); logs += startup
            command([executable, '--json', 'config', 'validate', '--root', root], 3)
            def proxy_start(backend):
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
                conf = base / 'nginx.conf'; conf.write_text(text)
                command([args.nginx, '-t', '-e', str(base/'startup.log'), '-p', str(base)+'/', '-c', conf])
                proc = subprocess.Popen([args.nginx, '-e', str(base/'startup.log'), '-p', str(base)+'/', '-c', str(conf)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                try:
                    deadline = time.monotonic()+5
                    while True:
                        require(proc.poll() is None, 'proxy stopped')
                        try:
                            with socket.create_connection(('127.0.0.1',tls_port),timeout=.2): break
                        except OSError:
                            require(time.monotonic()<deadline, 'proxy startup deadline'); time.sleep(.02)
                    return proc
                except BaseException:
                    stop(proc, check=False)
                    raise
            proxy = proxy_start(backend)
            def call(method,path,status,body=None,headers=None):
                fields = dict(headers or {})
                if isinstance(body,dict): body=json.dumps(body).encode(); fields['Content-Type']='application/json'
                conn=http.client.HTTPSConnection('localhost',tls_port,context=context,timeout=5)
                try:
                    conn.request(method,path,body=body,headers=fields); response=conn.getresponse()
                    content=response.read(524289)
                    require(len(content)<=524288,'HTTP response bound')
                    require(response.status==status,f'{method} unexpected status {response.status} expected {status}')
                    h={k.lower():v for k,v in response.getheaders()}
                    require(h.get('strict-transport-security')=='max-age=31536000','HSTS absent')
                    return h,content
                finally: conn.close()
            for path in ['/', '/objects/x','/.anof/config.toml','/AGENTS.md','/unknown']:
                call('GET',path,404)
            call('GET','/api/unknown',404); call('GET','/health/ready',200)
            call('GET','/',421,headers={'Host':'other.invalid'})
            same={'Origin':origin,'X-ANOF-Request':'1'}
            def login():
                h,b=call('POST','/api/v1/auth/sessions',201,{'login':'administrator','password':PASSWORD,'credential_mode':'cookie'},same)
                require('access_token' not in json.loads(b),'Cookie response token')
                cookie=h['set-cookie'].split(';',1)[0]; secrets.append(cookie); return cookie
            cookie=login(); read={'Cookie':cookie}; write={**read,**same}
            invites = '/api/v1/admin/invites'
            def issue(headers):
                _, data = call('POST', invites, 201, {}, headers)
                issued = json.loads(data)
                secrets.append(issued['token'])
                return invites + '/' + issued['invite']['id'], issued['token']

            def reveal(path, token, headers):
                h, data = call('POST', path + '/reveal', 200, {}, headers)
                require(h.get('cache-control') == 'no-store', 'cacheable invitation')
                require(json.loads(data)['token'] == token, 'invitation changed')

            original_invite, original_token = issue(write)
            reveal(original_invite, original_token, write)
            for invalid in [read, {**write, 'Origin': 'https://evil.invalid'}]:
                _, error = call('POST', original_invite + '/reveal', 403, {}, invalid)
                require(original_token.encode() not in error, 'invitation in error')
            _, data = call('GET', invites, 200, headers=read)
            require(original_token.encode() not in data, 'invitation in list')
            discarded, _ = issue(write)
            call('POST', discarded + '/revoke', 204, headers=write)
            batch_path = invites + '/batch/delete'
            targets = [{'invite_id': discarded.rsplit('/', 1)[1]}]
            targets.extend({'invite_id': str(uuid.uuid4())} for _ in range(99))
            for invalid in ([], targets + [{'invite_id': str(uuid.uuid4())}], targets[:1] * 2):
                call('POST', batch_path, 400, {'items': invalid}, write)
            call('POST', discarded + '/reveal', 200, {}, write)
            _, data = call('POST', batch_path, 200, {'items': targets}, write)
            results = json.loads(data)['items']
            require([r['id'] for r in results] == [t['invite_id'] for t in targets], 'batch targets reordered')
            require(results[0]['outcome'] == 'SUCCEEDED' and
                    all(r.get('code') == 'NOT_FOUND' for r in results[1:]), 'unexpected batch outcomes')
            _, data = call('POST', batch_path, 200, {'items': targets[:1]}, write)
            require(json.loads(data)['items'][0]['code'] == 'NOT_FOUND', 'repeat delete failed')
            call('DELETE', discarded + '/history', 404, headers=write)
            call('POST', discarded + '/reveal', 404, {}, write)
            _,b=call('GET','/api/v1/users/me',200,headers=read); instance=json.loads(b)['instance_id']
            call('GET','/api/v1/users/me',200,headers={**read,'Forwarded':'for=bad','X-Real-IP':'bad','X-Forwarded-For':'bad','X-Forwarded-Proto':'http'})
            call('DELETE','/api/v1/auth/session',403,headers={**write,'Origin':'https://evil.invalid'})
            _,b=call('GET','/api/v1/spaces',200,headers=read); space=next(s for s in json.loads(b)['items'] if s['kind']=='private')
            payload=b'installed ANOF backup and restore'
            _,b=call('POST','/api/v1/uploads',201,{'client_upload_id':str(uuid.uuid4()),'space_id':space['id'],'parent_id':space['root_node_id'],'name':'installed.txt','length':str(len(payload)),'sha256':hashlib.sha256(payload).hexdigest()},write)
            upload='/api/v1/uploads/'+json.loads(b)['id']
            h,_=call('PATCH',upload,204,payload,{**write,'Upload-Offset':'0','Content-Type':'application/offset+octet-stream'})
            require(h['upload-offset']==str(len(payload)),'offset lost')
            call('POST',upload+'/complete',202,{},write)
            deadline=time.monotonic()+5
            while True:
                _,b=call('GET',upload,200,headers=read); u=json.loads(b)
                if u['state']=='COMPLETED': break
                require(time.monotonic()<deadline,'publication deadline');time.sleep(.02)
            content='/api/v1/nodes/'+u['result_node_id']+'/content'
            h,b=call('GET',content,200,headers=read);require(b==payload and h['cache-control']=='no-store','content corrupted/cacheable')
            require(h['content-disposition'].startswith('attachment'),'attachment missing')
            call('HEAD',content,200,headers=read);_,b=call('GET',content,206,headers={**read,'Range':'bytes=1-3','If-Range':h['etag']});require(b==payload[1:4],'range changed')
            call('GET',content,304,headers={**read,'If-None-Match':h['etag']})
            def node_call(method, path, status, body=None, tag=None):
                fields = dict(write if method != 'GET' else read)
                if tag:
                    fields['If-Match'] = tag
                h, b = call(method, '/api/v1/nodes' + path, status, body, fields)
                return h, json.loads(b) if b else None

            dest = {'space_id': space['id'], 'parent_id': space['root_node_id']}
            _, source = node_call('POST', '', 201, {**dest, 'name': 'source'})
            source_path = '/' + source['id']
            inside = {**dest, 'parent_id': source['id']}
            node_call('POST', '', 201, {**inside, 'name': 'empty'})
            _, left = node_call('POST', '', 201, {**inside, 'name': 'left'})
            _, right = node_call('POST', '', 201, {**inside, 'name': 'right'})
            _, marker = node_call('POST', '', 201, {**inside, 'parent_id': left['id'], 'name': 'marker'})
            _, marker = node_call('GET', '/' + marker['id'], 200)
            _, file_node = node_call('GET', '/' + u['result_node_id'], 200)
            for name in ('one', 'two'):
                node_call('POST', '/' + file_node['id'] + '/copy', 201, {**inside, 'name': name}, file_node['etag'])
            _, source = node_call('GET', source_path, 200)
            node_call('POST', source_path + '/copy', 409, {**inside, 'name': 'cycle'}, source['etag'])
            gate = Barrier(2)
            def move_marker():
                gate.wait(timeout=3)
                node_call('PATCH', '/' + marker['id'], 200, {'parent_id': right['id']}, marker['etag'])

            with ThreadPoolExecutor(max_workers=1) as pool:
                moving = pool.submit(move_marker)
                gate.wait(timeout=3)
                h, copied = node_call('POST', source_path + '/copy', 201, {**dest, 'name': 'copy'}, source['etag'])
                moving.result()
            require(h['etag'] == copied['etag'] and h['location'].endswith('/' + copied['id']), 'copy root headers')
            node_call('POST', source_path + '/copy', 409, {**dest, 'name': 'copy'}, source['etag'])
            _, children = node_call('GET', '/' + copied['id'] + '/children', 200)
            _, originals = node_call('GET', source_path + '/children', 200)
            old_ids = {n['id'] for n in originals['items']}
            require({n['name'] for n in children['items']} == {'empty', 'left', 'right', 'one', 'two'}, 'copy members')
            require(all(n['id'] not in old_ids and n['parent_id'] == copied['id'] for n in children['items']), 'copy mapping')
            markers = []
            for parent in children['items']:
                if parent['name'] in ('empty', 'left', 'right'):
                    _, page = node_call('GET', '/' + parent['id'] + '/children', 200)
                    if parent['name'] == 'empty':
                        require(not page['items'], 'empty directory copy')
                    for item in page['items']:
                        require(item['parent_id'] == parent['id'] and item['id'] != marker['id'], 'copied descendant identity')
                        markers.append(item['name'])
            require(markers == ['marker'], 'concurrent move duplicated or lost the marker')
            _, trash = node_call('DELETE', source_path, 200, tag=source['etag'])
            call('DELETE', '/api/v1/trash/' + trash['id'], 204, headers={**write, 'If-Match': trash['etag']})
            copied_files = ['/api/v1/nodes/' + n['id'] + '/content' for n in children['items'] if n['name'] in ('one', 'two')]
            for file_path in copied_files:
                require(call('GET', file_path, 200, headers=read)[1] == payload, 'copy after source purge')
            _, b = call('GET', '/api/v1/users/me/upload-concurrency', 200, headers=read)
            policy_path = '/api/v1/admin/users/' + json.loads(b)['user_id'] + '/upload-concurrency'
            h, _ = call('GET', policy_path, 200, headers=read)
            h, b = call('PUT', policy_path, 200, {'override': 4}, {**write, 'If-Match': h['etag']})
            expected_policy = json.loads(b)
            expected_tag = h['etag']
            _, response = call('GET', '/api/v1/admin/overview', 200, headers=read)
            limits = json.loads(response)['transfer_limits']
            require(len(limits) == 15 and limits['max_active_uploads_per_user'] == 128, 'transfer limits')
            quota_path = '/api/v1/admin/quota-defaults'
            h, response = call('GET', quota_path, 200, headers=read)
            defaults = json.loads(response)
            defaults['private']['nodes'] = '42'
            conditional = {**write, 'If-Match': h['etag']}
            call('PUT', quota_path, 403, defaults, {**conditional, 'Origin': 'https://evil.invalid'})
            h, response = call('PUT', quota_path, 200, defaults, conditional)
            require(json.loads(response) == defaults, 'changed quota defaults')
            call('PUT', quota_path, 412, defaults, conditional)
            saved_policies = {quota_path: (h['etag'], defaults)}
            for path, setting in ((policy_path.replace('upload-concurrency', 'download-concurrency'), {'override': 6}),
                                  ('/api/v1/admin/transfer-rate-defaults', {'upload_kib_s': 128, 'download_kib_s': None}),
                                  (policy_path.replace('upload-concurrency', 'transfer-rates'),
                                   {'upload_kib_s': None, 'download_kib_s': 256})):
                h, _ = call('GET', path, 200, headers=read)
                h, b = call('PUT', path, 200, setting, {**write, 'If-Match': h['etag']})
                saved_policies[path] = (h['etag'], json.loads(b))
            def share(headers):
                _, data = call('POST', '/api/v1/shares', 201,
                               {'node_id': content.split('/')[-2], 'client_share_id': str(uuid.uuid4())}, headers)
                result = json.loads(data)
                created = datetime.fromisoformat(result['share']['created_at'].replace('Z', '+00:00')).timestamp()
                secrets.append(result['token'])
                return result['share']['id'], {'mode': 'token', 'token': result['token']}, created

            sid, exchange, created = share(write)
            wait_for_share_time(created)
            owner = '/api/v1/shares/' + sid
            guest = '/api/v1/shared/' + sid
            _, grant = call('POST', guest + '/access', 200, exchange, same)
            visit = json.loads(grant)['access_token']
            secrets.append(visit)
            token_header = {'X-ANOF-Share': visit}
            call('GET', guest, 200, headers=token_header)
            call('GET','/api/unknown?secret_query_marker',404)
            logs+=stop(proxy,signal.SIGQUIT);proxy=None
            logs+=stop(server);server=None
            scratch=base/'scratch';scratch.mkdir(mode=0o700)
            command([executable,'--json','fsck','--root',root,'--full','--work-dir',scratch])
            backup=base/'backup'; restored=base/'restored'
            command([executable,'--json','backup','--root',root,'--output',backup,'--work-dir',scratch])
            # 先保存有效链接，再撤销源实例的链接，验证恢复不会复活旧凭据。
            server=subprocess.Popen([str(executable),'serve','--root',str(root)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            backend,startup=ready(server);logs+=startup;proxy=proxy_start(backend)
            wait_for_share_time(created)
            call('GET', guest, 404, headers=token_header)
            call('POST', guest + '/access', 200, exchange, same)
            call('POST', owner + '/revoke', 204, headers=write)
            call('POST', guest + '/access', 404, exchange, same)
            logs+=stop(proxy,signal.SIGQUIT);proxy=None
            logs+=stop(server);server=None
            old = base / 'old-backup'
            shutil.copytree(backup, old)
            manifest = old / 'manifest.json'
            info = json.loads(manifest.read_bytes())
            require(info['schema'] == info['format'] == 13 and info['backup_format'] == 3
                    and info['application_version'] == args.anof_version
                    and bool(info['key_id']) == bool(content_key), 'backup format')
            manifest.write_text(json.dumps({**info, 'schema': 12, 'format': 12, 'backup_format': 2}) + '\n')
            (old / 'COMPLETE').write_text(hashlib.sha256(manifest.read_bytes()).hexdigest() + '\n')
            # 明文恢复省略分享表，加密恢复仅覆盖期限。封存副本仍须包含全部设置。
            restore_text = config_text.split('[sharing]')[0]
            if content_key:
                restore_text += '[sharing]\ndefault_expiration_days = 3\n'
            config.write_text(restore_text.replace('max_active_uploads_per_user = 128', 'max_active_uploads_per_user = 12'))
            restore = [executable, '--json', 'restore', '--root', restored, '--config', config, '--work-dir', scratch]
            command([*restore, '--backup', old], 4)
            require(not restored.exists(), 'published incompatible backup')
            command([*restore, '--backup', backup])
            command([*restore, '--backup', backup], 3)
            effective = (restored / '.anof/config.toml').read_text()
            days = 3 if content_key else 7
            require(f'default_expiration_days = {days}\n' in effective and
                    'max_anonymous_download_rate_kib_s = 1024\n' in effective, 'restored sharing configuration')
            users = json.loads(command([*limit, 'show', '--root', restored]).stdout)
            require(users == {'max_users': 23, 'occupied_users': 1}, 'restored user limit')
            command([executable,'--json','fsck','--root',restored,'--full','--work-dir',scratch])
            server=subprocess.Popen([str(executable),'serve','--root',str(restored)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            backend,startup=ready(server);logs+=startup;proxy=proxy_start(backend)
            call('GET','/api/v1/users/me',401,headers=read)
            read={'Cookie':login()};_,b=call('GET','/api/v1/users/me',200,headers=read);require(json.loads(b)['instance_id']==instance,'restore changed instance identity')
            restored_write = {**read, **same}
            _, data = call('GET', owner, 200, headers=read)
            history = json.loads(data)
            require(history['state'] == 'restored' and not history['link_available'], 'restored live link')
            call('POST', owner + '/reveal', 404, {}, restored_write)
            wait_for_share_time(created)
            call('GET', guest, 404, headers=token_header)
            call('POST', guest + '/access', 404, exchange, same)
            new_id, new_body, new_created = share(restored_write)
            wait_for_share_time(new_created)
            call('POST', '/api/v1/shared/' + new_id + '/access', 200, new_body, same)
            call('POST', original_invite + '/reveal', 404, {}, restored_write)
            registration = {'login': 'old_invite', 'display_name': 'Old invite', 'password': PASSWORD,
                            'invite_token': original_token, 'credential_mode': 'cookie'}
            _, error = call('POST', '/api/v1/auth/register', 409, registration, same)
            require(json.loads(error)['error']['code'] == 'INVITE_UNAVAILABLE', 'source invitation accepted')
            replacement, replacement_token = issue(restored_write)
            reveal(replacement, replacement_token, restored_write)
            _,b=call('GET',content,200,headers=read);require(b==payload,'restored download differs')
            _, b = call('GET', '/api/v1/users/me/upload-capacity', 200, headers=read)
            capacity = json.loads(b)
            require(capacity['max_active_uploads_per_user'] == 12 and capacity['record_count'] == '0',
                    'restored target configuration or upload exclusion')
            for path, saved in saved_policies.items():
                h, b = call('GET', path, 200, headers=read)
                require((h['etag'], json.loads(b)) == saved, 'restored transfer settings or revision changed')
            for file_path in copied_files:
                require(call('GET', file_path, 200, headers=read)[1] == payload, 'restored copy content')
            h, b = call('GET', policy_path, 200, headers=read)
            require(json.loads(b) == expected_policy and h['etag'] == expected_tag, 'restored transfer policy')
            logs+=stop(proxy,signal.SIGQUIT);proxy=None;logs+=stop(server);server=None
            restored_config = restored / '.anof/config.toml'
            text, count = re.subn(r'^default_concurrent_uploads = 2$', 'default_concurrent_uploads = 3',
                                  restored_config.read_text(), flags=re.M)
            require(count == 1, 'restored default upload setting')
            restored_config.write_text(text)
            server = subprocess.Popen([str(executable), 'serve', '--root', str(restored)],
                                      stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            backend, startup = ready(server)
            logs += startup
            proxy = proxy_start(backend)
            read = {'Cookie': login()}
            reveal(replacement, replacement_token, {**read, **same})
            h, b = call('GET', policy_path, 200, headers=read)
            require(json.loads(b) == {**expected_policy, 'default': 3} and h['etag'] != expected_tag,
                    'startup configuration changed without updating effective policy representation')
            call('PUT', policy_path, 412, {'override': None}, {**read, **same, 'If-Match': expected_tag})
            logs += stop(proxy, signal.SIGQUIT); proxy = None
            logs += stop(server); server = None
            logs+=(base/'access.log').read_bytes()+(base/'startup.log').read_bytes()
            for secret in secrets+['secret_query_marker']:
                require(secret.encode() not in logs,'sensitive data in logs')
            command([executable,'--json','config','validate','--root',restored])
        finally:
            for proc in [proxy,server]:
                if proc is not None: stop(proc,check=False)
    print('Installed relocation, deployment template, TLS/content, lock and offline restore acceptance passed')


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    for name in ['cmake','build','bindir','libdir','datadir','sqlite-version','anof-version']:
        parser.add_argument('--'+name,required=True)
    for name in ['nginx', 'openssl']:
        parser.add_argument('--' + name)
    args = parser.parse_args()
    run(args)
    if args.nginx:
        with tempfile.TemporaryDirectory(dir=Path.home()) as keys:
            content_key = Path(keys) / 'content.key'
            content_key.write_bytes(os.urandom(32))
            run(args, content_key)
