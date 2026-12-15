"""Real filesystem, signed payload, process-health and crash recovery checks.

Runs only the OTA_TEST host executable under isolated /tmp directories. Never
touches a board or production root. Test keys never leave these temporary dirs.
"""

import fcntl
import hashlib
import json
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from package import pack

SOURCE = Path(__file__).resolve().parent

if not __debug__:
    raise RuntimeError("Tests require Python assertions")
# Build a dedicated host executable. Never run a deployed installer here.
build_root = tempfile.TemporaryDirectory(prefix="hw-orb-ota-build-")
EXE = Path(build_root.name) / "ota-install-host"
subprocess.run(
    [
        "gcc",
        "-O2",
        "-DOTA_TEST",
        str(SOURCE / "ota-install.c"),
        "-lcrypto",
        "-o",
        str(EXE),
    ],
    check=True,
)
REQUIRED = ["bin/hw-orb-desktop"] + [
    "libexec/hw-orb-" + x
    for x in [
        "audio-meter",
        "quotes-fetch",
        "radio-scan",
        "stock-fetch",
        "weather-fetch",
        "wifi-connect",
    ]
]
results = []
FAKE = r"""
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
int main(void){
#ifdef BAD
return 1;
#else
const char*r=getenv("OTA_TEST_ROOT");if(!r)return 2;char p[4096],tmp[4096];
snprintf(p,sizeof(p),"%s/run/hw-orb-desktop/state.json",r);snprintf(tmp,sizeof(tmp),"%s/run/hw-orb-desktop/state.tmp.%ld",r,(long)getpid());
for(;;){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);FILE*f=fopen(tmp,"w");if(!f)return 3;
fprintf(f,"{\"pid\":%ld,\"heartbeat_ms\":%llu,\"frames\":1}\n",(long)getpid(),(unsigned long long)t.tv_sec*1000+t.tv_nsec/1000000);fclose(f);rename(tmp,p);usleep(50000);}
#endif
}
"""


class Fixture:
    def __enter__(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="hw-orb-ota-test-")
        self.root = Path(self.tmp.name)
        self.base = self.root / "var/lib/hw-orb-ota"
        self.runtime = self.root / "run/hw-orb-ota"
        for p in [
            self.base / "releases",
            self.runtime,
            self.root / "run/hw-orb-desktop",
            self.root / "etc/hw-orb-ota",
        ]:
            p.mkdir(parents=True, exist_ok=True)
        self.env = {**os.environ, "OTA_TEST_ROOT": str(self.root)}
        self.key = Ed25519PrivateKey.generate()
        self.root.joinpath("etc/hw-orb-ota/public.pem").write_bytes(
            self.key.public_key().public_bytes(
                serialization.Encoding.PEM,
                serialization.PublicFormat.SubjectPublicKeyInfo,
            )
        )
        self.payload = {
            p: (GOOD if p == "bin/hw-orb-desktop" else b"#!/bin/sh\nexit 0\n")
            for p in REQUIRED
        }
        self.payload["share/theme/palette.txt"] = b"cream brown\n"
        self.baseline = self.base / "releases/base-0"
        self.baseline.mkdir()
        self.write_release(self.baseline, self.payload, 0, "base")
        (self.base / "current").symlink_to("releases/base-0")
        (self.base / "highest-sequence").write_text("0\n")
        app = subprocess.Popen(
            [str(self.baseline / "bin/hw-orb-desktop")],
            env=self.env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.root.joinpath("run/hw-orb-desktop/desktop.pid").write_text(
            str(app.pid) + "\n"
        )
        time.sleep(0.08)
        return self

    def stop_all(self):
        for exe in Path("/proc").glob("[0-9]*/exe"):
            try:
                if os.readlink(exe).startswith(str(self.root) + "/"):
                    pid = int(exe.parent.name)
                    os.kill(pid, signal.SIGTERM)
                    try:
                        os.waitpid(pid, os.WNOHANG)
                    except ChildProcessError:
                        pass
            except (FileNotFoundError, PermissionError, ProcessLookupError):
                pass
        time.sleep(0.08)

    def __exit__(self, *_):
        self.stop_all()
        self.tmp.cleanup()

    def manifest(self, payload, sequence=1, version="1.0", replace=None):
        lines = [
            "HWORB-OTA-V1",
            "board=hw-orb-rk3506g2",
            "abi=armv7-linux-gnueabihf",
            "version=" + version,
            "sequence=" + str(sequence),
        ]
        for path, data in sorted(payload.items()):
            mode = 420 if path.startswith("share/") else 493
            digest = hashlib.sha256(data).hexdigest()
            lines.append(f"file\t{path}\t{len(data)}\t{digest}\t{mode}")
        text = "\n".join(lines) + "\n"
        if replace:
            text = replace(text)
        return text.encode()

    def write_release(self, where, payload, sequence, version):
        for name, data in payload.items():
            p = where / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            p.chmod(0o644 if name.startswith("share/") else 0o755)
        manifest = self.manifest(payload, sequence, version)
        (where / "bundle.manifest").write_bytes(manifest)
        (where / "bundle.sig").write_bytes(self.key.sign(manifest))
        (where / "sequence.txt").write_text(str(sequence) + "\n")
        (where / "version.txt").write_text(version + "\n")

    def package(self, payload=None, sequence=1, replace=None, key=None):
        payload = self.payload if payload is None else payload
        m = self.manifest(payload, sequence, replace=replace)
        return (
            b"HWORBOTA"
            + struct.pack("<I", len(m))
            + (key or self.key).sign(m)
            + m
            + b"".join(data for _, data in sorted(payload.items()))
        )

    def run(self, command="install", body=None, fail=None, expect=0):
        args = [str(EXE), command]
        env = self.env.copy()
        if command == "install":
            p = self.base / "incoming.upload"
            p.write_bytes(self.package() if body is None else body)
            args.append(str(p))
        if fail:
            env["OTA_TEST_FAIL_AT"] = fail
        p = subprocess.run(args, env=env, capture_output=True, timeout=25, check=False)
        assert p.returncode == expect, (command, p.returncode, p.stdout, p.stderr)
        return p

    def current(self):
        return os.readlink(self.base / "current")

    def state(self):
        return json.loads((self.runtime / "status.json").read_text())

    def pid(self):
        return int(self.root.joinpath("run/hw-orb-desktop/desktop.pid").read_text())


def check(name, fn):
    start = time.monotonic()
    with Fixture() as f:
        fn(f)
    results.append(
        {"name": name, "passed": True, "seconds": round(time.monotonic() - start, 3)}
    )


def reject_case(f, body):
    before = f.current()
    pid = f.pid()
    f.run(body=body, expect=1)
    assert f.current() == before and f.pid() == pid
    assert not (f.base / "pending").exists()
    assert (f.base / "highest-sequence").read_text() == "0\n"


with tempfile.TemporaryDirectory(prefix="hw-orb-ota-fixture-build-") as build:
    build = Path(build)
    (build / "fake.c").write_text(FAKE)
    for name, flags in [("good", []), ("bad", ["-DBAD"])]:
        subprocess.run(
            ["gcc", "-O2", *flags, str(build / "fake.c"), "-o", str(build / name)],
            check=True,
        )
    GOOD = (build / "good").read_bytes()
    BAD = (build / "bad").read_bytes()

    def success(f):
        f.run()
        assert f.current() != "releases/base-0"
        assert f.state()["phase"] == "success"
        new = f.current()
        assert os.readlink(f.base / "previous") == "releases/base-0"
        assert not (f.base / "pending").exists()
        assert (f.base / "highest-sequence").read_text() == "1\n"
        f.run(expect=1)
        assert f.current() == new and f.state()["error"] == "replay"
        f.run("rollback")
        assert (
            f.current() == "releases/base-0" and os.readlink(f.base / "previous") == new
        )
        assert (f.base / "highest-sequence").read_text() == "1\n"
        f.run(body=f.package(sequence=2))
        assert (
            f.state()["phase"] == "success"
            and (f.base / "highest-sequence").read_text() == "2\n"
        )

    check("signed_install_replay_manual_rollback_forward", success)

    def optional_voice(f):
        payload = {**f.payload, "libexec/hw-orb-voice": b"#!/bin/sh\nexit 0\n"}
        f.run(body=f.package(payload=payload))
        assert f.state()["phase"] == "success"
        voice = f.base / f.current() / "libexec/hw-orb-voice"
        assert voice.is_file() and voice.stat().st_mode & 0o777 == 0o755
        f.run("rollback")
        assert f.current() == "releases/base-0"
        assert not (f.baseline / "libexec/hw-orb-voice").exists()
        f.run(body=f.package(sequence=2))
        assert f.state()["phase"] == "success"

    check("optional_voice_install_legacy_rollback_and_forward", optional_voice)

    def bad_optional_mode(f):
        payload = {**f.payload, "libexec/hw-orb-voice": b"#!/bin/sh\nexit 0\n"}

        def wrong_mode(text):
            return "\n".join(
                line.rsplit("\t", 1)[0] + "\t420"
                if line.startswith("file\tlibexec/hw-orb-voice\t")
                else line
                for line in text.split("\n")
            )

        reject_case(f, f.package(payload=payload, replace=wrong_mode))

    check("optional_voice_requires_executable_mode", bad_optional_mode)
    check(
        "unapproved_optional_executable_refused",
        lambda f: reject_case(
            f,
            f.package(
                payload={**f.payload, "libexec/hw-orb-other": b"#!/bin/sh\nexit 0\n"}
            ),
        ),
    )
    check(
        "wrong_signature",
        lambda f: reject_case(f, f.package(key=Ed25519PrivateKey.generate())),
    )
    check("damaged_payload", lambda f: reject_case(f, f.package()[:-1] + b"X"))
    check("truncated_payload", lambda f: reject_case(f, f.package()[:-9]))
    check("extra_payload", lambda f: reject_case(f, f.package() + b"EXTRA"))
    for name, repl in [
        ("wrong_board", lambda t: t.replace("hw-orb-rk3506g2", "other-board")),
        ("wrong_abi", lambda t: t.replace("armv7-linux-gnueabihf", "x86_64-linux")),
        ("bad_version", lambda t: t.replace("version=1.0", "version=../x")),
        ("zero_sequence", lambda t: t.replace("sequence=1", "sequence=0")),
        ("negative_sequence", lambda t: t.replace("sequence=1", "sequence=-1")),
        ("leading_zero_sequence", lambda t: t.replace("sequence=1", "sequence=01")),
        (
            "unsafe_integer",
            lambda t: t.replace("sequence=1", "sequence=9007199254740992"),
        ),
        (
            "traversal",
            lambda t: t.replace("share/theme/palette.txt", "share/../palette.txt"),
        ),
        ("absolute", lambda t: t.replace("share/theme/palette.txt", "/etc/inittab")),
        (
            "service_script",
            lambda t: t.replace("share/theme/palette.txt", "etc/init.d/S99display"),
        ),
        (
            "hidden_component",
            lambda t: t.replace("share/theme/palette.txt", "share/.theme/palette.txt"),
        ),
        ("executable_resource", lambda t: t.replace("\t420\n", "\t493\n")),
        (
            "missing_helper",
            lambda t: "\n".join(
                x
                for x in t.split("\n")
                if not x.startswith("file\tlibexec/hw-orb-audio-meter\t")
            ),
        ),
        ("duplicate_path", lambda t: t + t.splitlines()[5] + "\n"),
        (
            "unsorted_path",
            lambda t: (
                "\n".join(t.splitlines()[:5] + list(reversed(t.splitlines()[5:])))
                + "\n"
            ),
        ),
        ("crlf", lambda t: t.replace("\n", "\r\n")),
        ("nul", lambda t: t.replace("version=", "\0version=")),
        ("blank_line", lambda t: t.replace("sequence=1\n", "sequence=1\n\n")),
        ("missing_last_newline", lambda t: t[:-1]),
    ]:
        check(name, lambda f, repl=repl: reject_case(f, f.package(replace=repl)))

    def health_failure(f):
        payload = dict(f.payload)
        payload["bin/hw-orb-desktop"] = BAD
        f.run(body=f.package(payload), expect=1)
        assert f.current() == "releases/base-0" and f.state()["phase"] == "rolled_back"
        assert (
            f.state()["error"] == "health_rollback"
            and not (f.base / "pending").exists()
        )
        assert (f.base / "highest-sequence").read_text() == "0\n"
        s = json.loads(f.root.joinpath("run/hw-orb-desktop/state.json").read_text())
        assert s["pid"] == f.pid()

    check("bad_application_automatic_health_rollback", health_failure)

    def corrupt_baseline(f):
        p = f.baseline / "share/theme/palette.txt"
        p.write_bytes(b"changed")
        f.run(expect=1)
        assert f.current() == "releases/base-0" and not (f.base / "pending").exists()

    check("current_payload_integrity_before_switch", corrupt_baseline)

    def corrupt_previous(f):
        f.run()
        active = f.current()
        (f.baseline / "bin/hw-orb-desktop").write_bytes(b"corrupt")
        f.run("rollback", expect=1)
        assert f.current() == active

    check("rollback_payload_integrity", corrupt_previous)
    for point in [
        "staged",
        "pending",
        "stopped",
        "switched",
        "started",
        "previous",
        "highest",
        "confirmed",
    ]:

        def crash(f, point=point):
            f.run(fail=point, expect=93)
            active = f.current()
            f.stop_all()
            f.run("recover")
            assert f.current() == (
                active if point == "confirmed" else "releases/base-0"
            )
            assert not (f.base / "pending").exists()
            assert (f.base / "highest-sequence").read_text() == (
                "1\n" if point in ["highest", "confirmed"] else "0\n"
            )
            f.run("recover")

        check("power_cut_" + point, crash)
    for point in ["pending", "stopped", "switched", "started", "previous", "highest"]:

        def repair(f, point=point):
            f.run(fail=point, expect=93)
            f.run("repair")
            assert (
                f.current() == "releases/base-0" and not (f.base / "pending").exists()
            )
            s = json.loads(f.root.joinpath("run/hw-orb-desktop/state.json").read_text())
            assert s["pid"] == f.pid()

        check("live_worker_loss_repair_" + point, repair)

    def bad_pending(f):
        (f.base / "pending").write_bytes(b"")
        f.run(expect=1)
        assert f.current() == "releases/base-0"
        f.run("recover", expect=1)
        assert f.current() == "releases/base-0"

    check("malformed_pending_fails_closed", bad_pending)

    def wrong_highest(f):
        (f.base / "highest-sequence").write_text("oops\n")
        f.run(expect=1)
        assert f.current() == "releases/base-0"

    check("malformed_sequence_fails_closed", wrong_highest)

    def noop_repair(f):
        pid = f.pid()
        f.run("repair")
        assert f.pid() == pid

    check("repair_without_pending_does_not_restart", noop_repair)

    def low_space(f):
        f.env["OTA_TEST_LOW_SPACE"] = "1"
        f.run(expect=1)
        assert f.state()["error"] == "no_space" and f.current() == "releases/base-0"
        assert not list((f.base / "releases").glob(".stage-*"))

    check("insufficient_space_preserves_existing_release", low_space)

    def exclusive_lock(f):
        with (f.runtime / "install.lock").open("w") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            f.run(expect=3)
            assert f.current() == "releases/base-0"

    check("concurrent_installer_excluded", exclusive_lock)

    def symlink_package(f):
        target = f.root / "signed.ota"
        target.write_bytes(f.package())
        link = f.base / "incoming.upload"
        link.symlink_to(target)
        p = subprocess.run(
            [str(EXE), "install", str(link)],
            env=f.env,
            capture_output=True,
            timeout=10,
            check=False,
        )
        assert p.returncode == 1 and f.current() == "releases/base-0"

    check("symlink_upload_rejected", symlink_package)

    def oversized(f):
        p = f.base / "incoming.upload"
        with p.open("wb") as s:
            s.truncate(64 * 1024 * 1024 + 1)
        r = subprocess.run(
            [str(EXE), "install", str(p)],
            env=f.env,
            capture_output=True,
            timeout=10,
            check=False,
        )
        assert r.returncode == 1 and f.current() == "releases/base-0"

    check("oversized_sparse_package_rejected", oversized)

    def path_conflict(f):
        data = dict(f.payload)
        data["share/theme"] = b"file"
        reject_case(f, f.package(data))

    check("file_directory_path_conflict_rejected", path_conflict)

    def stale_temp(f):
        (f.base / ".pending.1.tmp").write_bytes(b"interrupted")
        (f.base / ".current.1.link").symlink_to("releases/missing")
        f.run()
        assert f.state()["phase"] == "success"

    check("leftover_old_temporary_names_do_not_block", stale_temp)

    def wrong_state(f):
        f.root.joinpath("run/hw-orb-desktop/state.json").write_text(
            '{"pid":1,"heartbeat_ms":999999999999,"frames":99}'
        )
        data = dict(f.payload)
        data["bin/hw-orb-desktop"] = BAD
        f.run(body=f.package(data), expect=1)
        assert (
            f.current() == "releases/base-0" and f.state()["error"] == "health_rollback"
        )

    check("stale_forged_heartbeat_cannot_confirm_candidate", wrong_state)

    def pack_and_install(f):
        key_path = f.root / "temporary.pem"
        key_path.write_bytes(
            f.key.private_bytes(
                serialization.Encoding.PEM,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            )
        )
        dest = f.root / "test.hwota"
        files = {path: f.baseline / path for path in f.payload}
        pack("1.0", 1, files, key_path, dest)
        assert dest.read_bytes() == f.package()
        f.run(body=dest.read_bytes())
        assert f.state()["phase"] == "success"

    check("packager_to_installer", pack_and_install)

    def stage_baseline(f):
        key_path = f.root / "temporary.pem"
        key_path.write_bytes(
            f.key.private_bytes(
                serialization.Encoding.PEM,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            )
        )
        payload = f.root / "application"
        for name, data in f.payload.items():
            target = payload / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        baseline = f.root / "baseline"
        args = [
            sys.executable,
            "-B",
            str(SOURCE / "package.py"),
            "--key",
            str(key_path),
            "--input-tree",
            str(payload),
            "--version",
            "1.0",
        ]
        subprocess.run(
            [
                *args,
                "--output",
                str(f.root / "first.hwota"),
                "--initial-tree",
                str(baseline),
            ],
            check=True,
            capture_output=True,
        )
        assert (f.root / "first.hwota").read_bytes() == f.package()
        assert (baseline / "highest-sequence").read_text() == "1\n"
        assert (baseline / "current/bundle.manifest").read_bytes() == f.manifest(
            f.payload
        )
        # Exercise startup from the staged tree in the isolated fixture.
        f.stop_all()
        f.base.rename(f.root / "original")
        baseline.rename(f.base)
        f.run(body=f.package(sequence=2))
        assert f.state()["phase"] == "success"
        replay = subprocess.run(
            [*args, "--output", str(f.root / "second.hwota"), "--sequence", "1"],
            check=False,
            capture_output=True,
        )
        assert replay.returncode and not (f.root / "second.hwota").exists()

    check("packager_cli_baseline_and_serial", stage_baseline)
build_root.cleanup()
print(json.dumps({"result": "PASS", "test_count": len(results)}))
