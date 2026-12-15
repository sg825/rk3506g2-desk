#!/usr/bin/env python3
"""Differential command tests against Python's JSON decoder and schema oracle.

Run under Linux/WSL. No board, socket, pair, or service state is modified.
"""

import ctypes
import itertools
import json
import os
import pathlib
import random
import re
import shlex
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
NOW = 1000000
LAST = NOW - 4000
ACTIONS = (
    "previous",
    "next",
    "play_pause",
    "seek",
    "volume",
    "music_open",
    "music_close",
)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate key")
        result[key] = value
    return result


def oracle(payload):
    if not 0 < len(payload) <= 512:
        return False
    try:
        obj = json.loads(
            payload,
            object_pairs_hook=unique_object,
            parse_constant=lambda value: (_ for _ in ()).throw(ValueError(value)),
        )
        if type(obj) is not dict:
            return False
        action = obj.get("action")
        if action not in ACTIONS:
            return False
        keys = {"id", "action"}
        if action == "seek":
            keys.add("position_ms")
            value = obj.get("position_ms")
            if type(value) is not int or not 0 <= value <= 10000000000:
                return False
            if "track_id" in obj:
                keys.add("track_id")
                track = obj["track_id"]
                if type(track) is not str or not re.fullmatch(
                    r"[0-9a-fA-F]{16}", track
                ):
                    return False
        if action == "volume":
            keys.add("volume_pct")
            value = obj.get("volume_pct")
            if type(value) is not int or not 0 <= value <= 100:
                return False
        ident = obj.get("id")
        return (
            set(obj) == keys
            and type(ident) is int
            and LAST < ident <= NOW
            and NOW - ident <= 5000
        )
    except (ValueError, UnicodeError, TypeError):
        return False


def main():
    rng = random.Random(3506)
    checked = accepted = 0
    with tempfile.TemporaryDirectory(prefix="hworb-command-") as temp:
        library = pathlib.Path(temp) / "parser.so"
        subprocess.run(
            [
                "gcc",
                *shlex.split(os.getenv("CPPFLAGS", "")),
                "-std=c99",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-O1",
                "-fsanitize=undefined",
                "-shared",
                "-fPIC",
                str(HERE / "command-parser-test.c"),
                "-o",
                str(library),
            ],
            check=True,
        )
        validate = ctypes.CDLL(str(library)).command_test_validate
        validate.argtypes = (
            ctypes.c_char_p,
            ctypes.c_size_t,
            ctypes.c_uint64,
            ctypes.c_uint64,
        )
        validate.restype = ctypes.c_int

        def check(payload, must_accept=False):
            nonlocal checked, accepted
            actual = bool(validate(payload, len(payload), NOW, LAST))
            checked += 1
            accepted += actual
            if actual and not oracle(payload):
                raise AssertionError(f"Invalid accepted frame: {payload!r}")
            if must_accept and not actual:
                raise AssertionError(f"Canonical valid frame rejected: {payload!r}")

        seeds = []
        for action in ACTIONS:
            obj = {"id": NOW, "action": action}
            if action == "seek":
                obj["position_ms"] = 42342
                obj["track_id"] = "0123456789ABCDEF"
            if action == "volume":
                obj["volume_pct"] = 67
            for order in itertools.permutations(obj):
                for indent in (None, 0, 2):
                    payload = json.dumps(
                        {k: obj[k] for k in order}, indent=indent
                    ).encode()
                    check(payload, must_accept=True)
                    seeds.append(payload)
        alphabet = b'{}[],:"0123456789abcdefghijklmnopqrstuvwxyz\\ \t\r\n\0+-.'
        for _ in range(60000):
            data = bytearray(rng.choice(seeds))
            for _ in range(rng.randrange(1, 5)):
                mode = rng.randrange(3)
                p = rng.randrange(len(data) + 1)
                if mode == 0:
                    data[p:p] = bytes([rng.choice(alphabet)])
                elif mode == 1 and p < len(data):
                    del data[p]
                elif p < len(data):
                    data[p] = rng.choice(alphabet)
            check(bytes(data))
        for _ in range(10000):
            check(bytes(rng.randrange(256) for _ in range(rng.randrange(0, 600))))
    print(
        json.dumps(
            {
                "checked": checked,
                "accepted_and_independently_valid": accepted,
                "invalid_accepted": 0,
                "seed": 3506,
            },
            indent=2,
        )
    )


if __name__ == "__main__":
    main()
