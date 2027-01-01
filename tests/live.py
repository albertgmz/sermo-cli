#!/usr/bin/env python3
"""Guest integration checks against https://fcuba.net (needs network, no key)."""
import os
import re
import subprocess
import sys
import tempfile

BINARY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "sermo_cli")


def run(env, *args):
    done = subprocess.run([BINARY, *args], env=env, capture_output=True, text=True, timeout=60)
    if done.returncode != 0:
        sys.exit(f"FAIL {args}: exit {done.returncode}: {done.stderr}")
    return done.stdout.splitlines()


def rows(env, pattern, *args):
    lines = run(env, *args)
    bad = [line for line in lines if not re.fullmatch(pattern, line)]
    if not lines or bad:
        sys.exit(f"FAIL {args}: {len(lines)} lines, unexpected: {bad[:3]}")
    print(f"ok   {' '.join(args)}: {len(lines)} lines")
    return [line.split("\t") for line in lines]


def main():
    with tempfile.TemporaryDirectory() as config:
        env = {k: v for k, v in os.environ.items() if k != "SERMO_CLI_BASE_URL"}
        env["XDG_CONFIG_HOME"] = config
        rows(env, r"\d+\t[a-z]+\t\d+\t[^\t]+\t\d+", "forums")
        threads = rows(env, r"\d+\t\d+\t[01]\t[^\t]+\t[^\t]+\t(\d{4}-\d\d-\d\d \d\d:\d\d)?", "threads", "44")
        tid = next(t[0] for t in threads if t[2] == "0")
        lines = run(env, "thread", tid)
        header = re.fullmatch(rf"#{tid} .+ \(página 1 de \d+\)", lines[0])
        post = re.compile(r"--- \d+ #\d+ .+ \d{4}-\d\d-\d\d \d\d:\d\d")
        if not header or not any(post.fullmatch(line) for line in lines[1:]) or len(lines) < 3:
            sys.exit(f"FAIL thread {tid}: {lines[:5]}")
        print(f"ok   thread {tid}: {lines[0]}")
        rows(env, r"\d+\t\d+\t[^\t]+\t[^\t]*", "search", "hola")


if __name__ == "__main__":
    main()
