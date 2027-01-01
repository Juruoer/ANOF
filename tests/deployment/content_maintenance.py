"""Exercise offline commands against real content and independent recovery material."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from account_deletion import ME, MEMBER, MEMBER_PASSWORD, fingerprint, serving
from tls_proxy import initialize, require, terminal_password
from upload_window import PATCH, configure, private


def publish(api, token, space, name, data):
    path = "/uploads/" + api.upload(token, space, name, len(data))
    api.call("PATCH", path, 204, token, data, PATCH)
    api.call("POST", path + "/complete", 202, token, {})
    return "/nodes/" + api.wait(path, token, "COMPLETED")["result_node_id"] + "/content"


def exercise(exe, base, key, limits):
    source, backup, restored, scratch = (base / n for n in ("source", "backup", "restored", "work"))
    source.mkdir(mode=0o700)
    scratch.mkdir(mode=0o700)
    secret = os.urandom(32)
    if key:
        key.touch(mode=0o600)
        key.write_bytes(secret)
    initialize(exe, source, key_file=key)
    configure(source, port=0)
    config = source / ".anof/config.toml"
    marker = os.urandom(64)
    data = marker * 1400

    def check_storage(*roots):
        if key:
            for root in roots:
                for path in root.rglob("*"):
                    if path.is_file():
                        contents = path.read_bytes()
                        require(secret not in contents and marker not in contents, "plaintext in storage")

    def command(name, *args, root=source, expected=(0,)):
        work = ["--work-dir", scratch] if name in ("fsck", "backup", "restore") else []
        proc = subprocess.run([exe, "--json", name, *args, "--root", root, *work],
                              capture_output=True, timeout=25)
        output = proc.stdout + proc.stderr
        require(all(x not in output for x in (secret, marker, secret.hex().encode(), str(key).encode() if key else secret)),
                "offline output exposed sensitive material")
        if proc.returncode not in expected:
            error = json.loads(proc.stderr or b"{}")
            raise RuntimeError(f"{error.get('code')} at {error.get('stage')} {name} exit={proc.returncode}, encrypted={bool(key)}")
        if name == "users" and proc.returncode:
            error = json.loads(proc.stderr)
            require(error["code"] == "INTEGRITY_ERROR" and error["outcome"] == "not_started",
                    "unexpected rejection for mismatched content key")
        return proc.stdout

    if limits:
        shown = json.loads(command("users", "limit", "show"))
        require(shown["occupied_users"] == 1, "unexpected occupancy")
        changed = json.loads(command("users", "limit", "set", "--max-users", "20"))
        require(changed["changed"] and changed["max_users"] == 20, "user limit not updated")
        if key:
            key.write_bytes(os.urandom(32))
            try:
                command("users", "limit", "show", expected=(4,))
                command("users", "limit", "set", "--max-users", "21", expected=(4,))
            finally:
                key.write_bytes(secret)
        with serving(exe, source) as (api, _):
            api.login()
        require(json.loads(command("users", "limit", "show"))["max_users"] == 20,
                "user limit not persisted after restart")
        return
    command("config", "validate")
    sessions = {"lifetime_days": 3, "max_active_per_user": 5}
    configure(source, **sessions)
    require(json.loads(command("config", "show"))["sessions"] == sessions, "session policy")
    with serving(exe, source) as (api, _):
        admin = api.login()
        invite = api.call("POST", "/admin/invites", 201, admin, {})["token"]
        space = private(api, admin)
        node = publish(api, admin, space, "old", data)
        used = private(api, admin)["quota"]["used"]
        pending = "/uploads/" + api.upload(admin, space, "partial", 40000)
        api.call("PATCH", pending, 204, admin, marker, PATCH)
        check_storage(source)
    untouched = fingerprint(source)
    command("fsck")
    header = json.loads(command("fsck", "--full").splitlines()[0])
    require(header["format"] == 2 and header["schema"] == header["instance_format"] == 15
            and bool(header["key_id"]) == bool(key), "report identity")
    require(untouched == fingerprint(source), "inspection changed source")
    part, = source.rglob("*.part")
    initial = part.read_bytes()
    part.write_bytes(initial + b"interrupted")
    before = fingerprint(source)
    command("backup", "--output", backup)
    after = fingerprint(source)
    # A SQLite reader may create an empty WAL and its shared-memory index.
    for suffix in ("-wal", "-shm"):
        sidecar = Path(".anof/metadata.sqlite3" + suffix)
        if sidecar not in before and sidecar in after:
            if suffix == "-wal":
                require((source / sidecar).stat().st_size == 0, "backup wrote to source WAL")
            del after[sidecar]
    require(before == after, "backup changed source files")
    plan = base / "repair.json"
    command("fsck", "--full", "--repair", "--plan-out", plan, expected=(4,))
    require(len(json.loads(plan.read_text())["actions"]) == 1, "missing tail action")
    require(part.read_bytes() == initial + b"interrupted", "backup changed source")
    require(not list(backup.rglob("*.part*")), "backup included staging")
    if key:
        check_storage(source, backup, scratch)
        key.unlink()
        for missing in (True, False):
            if not missing:
                key.touch(mode=0o600)
                key.write_bytes(os.urandom(32))
            command("fsck", "--repair", "--plan-out", base / "unsafe", expected=(3, 4))
            command("restore", "--backup", backup, "--config", config, root=restored, expected=(3, 4))
            require(not restored.exists() and not (base / "unsafe").exists(), "invalid key accepted")
        key.write_bytes(secret)
    command("fsck", "--apply-plan", plan, "--confirm-repair", "--backup-dir", base / "original")
    require(part.read_bytes() == initial, "repair removed confirmed bytes")
    command("fsck", "--full")
    obj, = [p for p in (backup / "objects").rglob("*") if p.is_file()]
    original = obj.read_bytes()
    damaged = bytearray(original)
    damaged[512] ^= 1
    if key:
        live, = [p for p in (source / ".anof/objects").rglob("*") if p.is_file()]
        require(live.read_bytes() == original, "backup did not preserve ciphertext")
        live.write_bytes(damaged)
        command("fsck")
        command("fsck", "--full", "--repair", "--plan-out", base / "damaged", expected=(4,))
        require(not (base / "damaged").exists(), "authentication failure generated plan")
        live.write_bytes(original)

        # An unowned ciphertext file must be preserved byte-for-byte, without decrypting it.
        orphan = source / ".anof/uploads/12345678-1234-4234-8234-123456789abc.part"
        orphan.touch(mode=0o600)
        orphan.write_bytes(original)
        quarantine_plan = base / "quarantine.json"
        command("fsck", "--full", "--repair", "--plan-out", quarantine_plan, expected=(4,))
        report = command("fsck", "--apply-plan", quarantine_plan, "--confirm-repair",
                         "--backup-dir", base / "before-quarantine", expected=(4,))
        require(b"QUARANTINE_PRESENT" in report and not orphan.exists(), "ciphertext quarantine failed")
        held, = (source / ".anof/quarantine").iterdir()
        require(held.read_bytes() == original, "quarantine changed ciphertext")
        check_storage(source, base / "before-quarantine", base / "original")
    obj.write_bytes(damaged)
    command("restore", "--backup", backup, "--config", config, root=restored, expected=(3, 4))
    require(not restored.exists(), "damaged object published")
    obj.write_bytes(original)
    command("restore", "--backup", backup, "--config", config, root=restored)
    command("fsck", "--full", root=restored)
    require(json.loads(command("config", "show", root=restored))["sessions"] == sessions, "restored session policy")
    with serving(exe, restored) as (api, _):
        api.call("GET", ME, 401, admin)
        token = api.login()
        space = private(api, token)
        require(space["quota"]["used"] == used and space["quota"]["reserved"] == {"bytes": "0", "nodes": "0"},
                "restored quota mismatch")
        api.call("POST", "/auth/register", 409, body={"login": MEMBER, "password": MEMBER_PASSWORD,
                 "display_name": "Member", "invite_token": invite})
        api.register(api.call("POST", "/admin/invites", 201, token, {})["token"])
        require(api.call("GET", node, auth=token) == data, "old object unreadable")
        new_node = publish(api, token, space, "new", marker)
    with serving(exe, restored) as (api, _):
        require(api.call("GET", new_node, auth=api.login()) == marker, "new object unreadable")
    command("fsck", "--full", root=restored)
    terminal_password([exe, "admin", "reset-password", "--root", restored])
    with serving(exe, restored) as (api, _):
        api.call("GET", ME, 401, token)
        api.login()


if __name__ == "__main__":
    for encrypted in (False, True):
        with tempfile.TemporaryDirectory() as work, tempfile.TemporaryDirectory(dir=Path.home()) as keys:
            exercise(sys.argv[1], Path(work), Path(keys) / "master" if encrypted else None, "--limits" in sys.argv)
