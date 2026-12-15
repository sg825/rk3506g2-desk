"""Sign a complete application tree with an external Ed25519 key."""

import argparse
import contextlib
import hashlib
import json
import os
import re
import shutil
import struct
import tempfile
from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

REQUIRED = {"bin/hw-orb-desktop"} | {
    "libexec/hw-orb-" + name
    for name in (
        "audio-meter",
        "quotes-fetch",
        "radio-scan",
        "stock-fetch",
        "weather-fetch",
        "wifi-connect",
    )
}
OPTIONAL = {"libexec/hw-orb-voice"}


def valid_path(name):
    parts = name.split("/")
    safe = (
        len(name) <= 160
        and len(parts) <= 8
        and all(re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]{0,63}", p) for p in parts)
    )
    return safe and (name in REQUIRED or name in OPTIONAL or name.startswith("share/"))


@contextlib.contextmanager
def sequence_lock(path):
    with path.with_suffix(".lock").open("a+b") as f:
        if os.name == "nt":
            import msvcrt

            if f.tell() == 0:
                f.write(b"0")
                f.flush()
            f.seek(0)
            msvcrt.locking(f.fileno(), msvcrt.LK_LOCK, 1)
        else:
            import fcntl

            fcntl.flock(f, fcntl.LOCK_EX)
        try:
            yield
        finally:
            if os.name == "nt":
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                fcntl.flock(f, fcntl.LOCK_UN)


def atomic_counter(path, value):
    fd, name = tempfile.mkstemp(prefix="sequence-", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="ascii") as f:
            f.write(str(value) + "\n")
            f.flush()
            os.fsync(f.fileno())
        os.replace(name, path)
    finally:
        if os.path.exists(name):
            os.unlink(name)


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(65536), b""):
            h.update(block)
    return h.hexdigest()


def pack(version, sequence, files, key_path, dest):
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,47}", version):
        raise ValueError("Invalid version")
    if not 1 <= sequence <= 2**53 - 1:
        raise ValueError("Invalid sequence")
    if set(REQUIRED) - files.keys() or len(files) > 128:
        raise ValueError("Bundle must include the complete seven-file application set")
    rows = []
    size = 0
    for name, path in sorted(files.items()):
        if not valid_path(name) or path.is_symlink() or not path.is_file():
            raise ValueError("Unsafe or missing payload: " + name)
        count = path.stat().st_size
        size += count
        if count == 0:
            raise ValueError("Empty payload")
        rows.append(
            (
                name,
                path,
                count,
                digest(path),
                493 if name in REQUIRED or name in OPTIONAL else 420,
            )
        )
    manifest = (
        "HWORB-OTA-V1\nboard=hw-orb-rk3506g2\nabi=armv7-linux-gnueabihf\nversion="
        + version
        + "\nsequence="
        + str(sequence)
        + "\n"
        + "".join(f"file\t{n}\t{s}\t{h}\t{m}\n" for n, p, s, h, m in rows)
    ).encode("ascii")
    if len(manifest) > 16384 or size + 76 + len(manifest) > 64 * 1024 * 1024:
        raise ValueError("Bundle exceeds device limits")
    key = serialization.load_pem_private_key(key_path.read_bytes(), password=None)
    if not isinstance(key, Ed25519PrivateKey):
        raise TypeError("Expected Ed25519")
    signature = key.sign(manifest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    fd, temp = tempfile.mkstemp(prefix=dest.name + ".", dir=dest.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(
                b"HWORBOTA" + struct.pack("<I", len(manifest)) + signature + manifest
            )
            for n, p, s, h, m in rows:
                verify = hashlib.sha256()
                written = 0
                with p.open("rb") as source:
                    for block in iter(lambda: source.read(65536), b""):
                        f.write(block)
                        verify.update(block)
                        written += len(block)
                if written != s or verify.hexdigest() != h:
                    raise ValueError("Payload changed while packing: " + n)
            f.flush()
            os.fsync(f.fileno())
        os.replace(temp, dest)
    finally:
        if os.path.exists(temp):
            os.unlink(temp)
    evidence = {
        "version": version,
        "sequence": sequence,
        "package": dest.name,
        "bytes": dest.stat().st_size,
        "sha256": digest(dest),
        "manifest_sha256": hashlib.sha256(manifest).hexdigest(),
        "files": [
            {"path": n, "size": s, "sha256": h, "mode": m} for n, p, s, h, m in rows
        ],
    }
    dest.with_suffix(".json").write_text(
        json.dumps(evidence, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return evidence


def export_baseline(bundle, evidence, files, destination):
    """Stage a new data directory from the bundle just signed in this process."""
    if os.name != "posix" or destination.exists() or destination.is_symlink():
        raise ValueError("Choose a new directory on a Linux filesystem")
    sequence = str(evidence["sequence"])
    version = evidence["version"]
    with bundle.open("rb") as source:
        if source.read(8) != b"HWORBOTA":
            raise ValueError("Invalid bundle")
        length = struct.unpack("<I", source.read(4))[0]
        signature = source.read(64)
        manifest = source.read(length)
    if hashlib.sha256(manifest).hexdigest() != evidence["manifest_sha256"]:
        raise ValueError("Manifest changed during staging")
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as temp:
        base = Path(temp)
        target = Path("releases") / ("base-" + sequence)
        release = base / target
        release.mkdir(parents=True)
        for row in evidence["files"]:
            name = row["path"]
            out = release / name
            out.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(files[name], out)
            if digest(out) != row["sha256"]:
                raise ValueError("Payload changed during staging")
            out.chmod(row["mode"])
        (release / "bundle.manifest").write_bytes(manifest)
        (release / "bundle.sig").write_bytes(signature)
        (release / "version.txt").write_text(version + "\n", encoding="ascii")
        (release / "sequence.txt").write_text(sequence + "\n", encoding="ascii")
        (base / "highest-sequence").write_text(sequence + "\n", encoding="ascii")
        (base / "current").symlink_to(target)
        base.rename(destination)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument(
        "--key",
        type=Path,
        required=True,
        help="External private key in a dedicated folder",
    )
    p.add_argument("--input-tree", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--sequence", type=int)
    p.add_argument(
        "--initial-tree", type=Path, help="Stage a new offline baseline on Linux"
    )
    a = p.parse_args()
    root = a.input_tree.resolve()
    key = a.key.resolve()
    if not root.is_dir() or a.input_tree.is_symlink():
        p.error("Specify a regular application folder")
    if (
        not key.is_file()
        or key.is_relative_to(root)
        or key.is_relative_to(Path(__file__).resolve().parents[2])
    ):
        p.error("Store your private key outside both project and input tree")
    if (
        a.output.suffix != ".hwota"
        or a.output.resolve().is_relative_to(root)
        or a.output.resolve().is_relative_to(Path(__file__).resolve().parents[2])
        or a.output.is_symlink()
        or a.output.with_suffix(".json").is_symlink()
    ):
        p.error("Choose an external .hwota output")
    if a.initial_tree:
        dest = a.initial_tree.resolve()
        if (
            os.name != "posix"
            or dest.exists()
            or a.initial_tree.is_symlink()
            or dest.is_relative_to(root)
            or dest.is_relative_to(Path(__file__).resolve().parents[2])
            or a.output.resolve().is_relative_to(dest)
        ):
            p.error("Choose a new external baseline directory on Linux")
    files = {}
    for path in root.rglob("*"):
        if path.is_symlink():
            p.error("Symlinks are not supported")
        if path.is_dir():
            continue
        if not path.is_file() or path.samefile(key):
            p.error("Unexpected input")
        files[path.relative_to(root).as_posix()] = path
    counter = key.parent / "sequence.txt"
    with sequence_lock(counter):
        prior = int(counter.read_text()) if counter.exists() else 0
        sequence = a.sequence if a.sequence is not None else prior + 1
        if not 0 <= prior < sequence <= 2**53 - 1:
            p.error("Sequence must increase and fit the device range")
        if a.output.exists() or a.output.with_suffix(".json").exists():
            p.error("Choose a new output filename")
        # Reserve before signing. A failed build may consume one sequence.
        atomic_counter(counter, sequence)
        evidence = pack(a.version, sequence, files, key, a.output)
        if a.initial_tree:
            export_baseline(a.output, evidence, files, a.initial_tree)
    print(
        json.dumps(
            {
                k: evidence[k]
                for k in ("version", "sequence", "package", "bytes", "sha256")
            }
        )
    )


if __name__ == "__main__":
    main()
