#!/usr/bin/env python3
"""Same-client HTTP benchmark for local Bloodbox/Firecracker and TachyonVM SDK builds.

Run against a dedicated, idle Bloodbox service. See --help for options.
"""
import argparse
from contextlib import contextmanager, ExitStack
import json
import math
import os
from pathlib import Path
import secrets
import statistics
import subprocess
import sys
from time import perf_counter_ns as clock
import urllib.error
import urllib.request


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        raise RuntimeError("Unexpected redirect from benchmark server")


opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())


def elapsed(start):
    return (clock() - start) / 1e6


@contextmanager
def adapter(root, image):
    key = secrets.token_hex(32)
    env = {**os.environ, "COMPARISON_KEY": key}
    env.pop("BLOODBOX_API_KEY", None)
    script = Path(__file__).with_name("adapter.mjs")
    with subprocess.Popen(["node", script, root, image], env=env, text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
        try:
            port = int(server.stdout.readline())
            yield Client(port, key, False)
        finally:
            server.stdin.close()
            try:
                server.wait(30)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()
                raise RuntimeError("SDK adapter failed to stop")
            if server.returncode != 0:
                raise RuntimeError(f"SDK adapter exited with code {server.returncode}")


class Client:
    def __init__(self, port, key, bloodbox):
        self.url = f"http://127.0.0.1:{port}/v1"
        self.key = key
        self.bloodbox = bloodbox
        self.snapshot = None

    def call(self, method, path, body=None):
        data = body if isinstance(body, bytes) or body is None else json.dumps(body).encode()
        request = urllib.request.Request(self.url + path, data=data, method=method)
        request.add_header("Authorization", "Bearer " + self.key)
        try:
            with opener.open(request, timeout=120) as response:
                payload = response.read()
        except urllib.error.HTTPError as error:
            detail = error.read(512).decode(errors="replace")
            raise RuntimeError(f"{method} {path}: HTTP {error.code} {detail}") from None
        if payload and response.headers.get("Content-Type", "").startswith("application/json"):
            return json.loads(payload)
        return payload

    @contextmanager
    def prepare(self):
        if not self.bloodbox:
            self.call("POST", "/prepare")
            self.snapshot = "template"
            yield
            return
        path = "/sandboxes/" + self.call("POST", "/sandboxes", {"internet": False})["id"]
        try:
            try:
                self.snapshot = self.call("POST", path + "/snapshot", {})["id"]
            finally:
                self.call("DELETE", path)
            yield
        finally:
            if self.snapshot is not None:
                self.call("DELETE", "/snapshots/" + self.snapshot)


def check(answer, expected):
    if (answer["stdout"] != expected or answer["stderr"] or answer["exit_code"] != 0
            or answer["timed_out"] or answer["truncated"]):
        raise RuntimeError(f"Unexpected command result: {str(answer)[:300]}")


def trial(client, mode, args, payload):
    times = {}

    def timed(name, *request):
        start = clock()
        result = client.call(*request)
        times[name] = elapsed(start)
        return result

    body = {"internet": False} if mode == "cold" else {"snapshot": client.snapshot}
    begin = clock()
    box = timed("start", "POST", "/sandboxes", body)
    path = "/sandboxes/" + box["id"]
    try:
        command = path + "/exec"
        first = timed("first", "POST", command, {"command": "echo hi"})
        times["startToFirst"] = elapsed(begin)
        check(first, "hi\n")
        if box["cpus"] != 1 or box["memory_mb"] != 512 or box["internet"] is not False:
            raise RuntimeError("Unexpected resources or network access")
        check(timed("repeat", "POST", command, {"command": "echo hi"}), "hi\n")
        check(timed("shell", "POST", command, {
            "command": "x=6; y=7; printf '%s\\n' \"$((x * y))\""}), "42\n")
        check(timed("external", "POST", command, {"command": "uname -s"}), "Linux\n")
        if args.suite == "full":
            check(timed("node", "POST", command, {"command": "node -e 'console.log(6*7)'"}), "42\n")
            file = path + "/files?path=/tmp/bench.bin"
            timed("write", "PUT", file, payload)
            if timed("read", "GET", file) != payload:
                raise RuntimeError("File mismatch")
            timed("pause", "POST", path + "/pause")
            begin = clock()
            timed("resume", "POST", path + "/resume", {})
            reply = timed("afterResume", "POST", command, {"command": "echo hi"})
            times["resumeToFirst"] = elapsed(begin)
            check(reply, "hi\n")
            if client.call("GET", file) != payload:
                raise RuntimeError("File mismatch after resume")
    finally:
        timed("delete", "DELETE", path)
    return times


def summary(samples):
    result = {}
    for key in samples[0]:
        values = [row[key] for row in samples]
        # Match upstream scripts/bench.py, and also give nearest rank for our SDK.
        p95 = statistics.quantiles(values, n=20)[18] if len(values) > 1 else values[0]
        rank = sorted(values)[math.ceil(0.95 * len(values)) - 1]
        result[key] = dict(median=statistics.median(values), p95=p95, p95Rank=rank)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", action="append", default=[], metavar="NAME=CHECKOUT",
                        help="Repeat once for each built TachyonVM checkout")
    parser.add_argument("--bloodbox", action="store_true", help="Use local Bloodbox via BLOODBOX_API_KEY")
    parser.add_argument("--port", type=int, default=8080, help="Bloodbox port on 127.0.0.1")
    parser.add_argument("--rounds", type=int, default=30)
    parser.add_argument("--warmups", type=int, default=0)
    parser.add_argument("--modes", default="cold,template", choices=["cold", "template", "cold,template"])
    parser.add_argument("--suite", choices=["exec", "full"], default="full",
                        help="full adds Node.js, files, durable pause and resume")
    parser.add_argument("--image", help="TachyonVM guest (defaults to base for exec, node for full)")
    parser.add_argument("--bytes", type=int, default=512, help="Bytes transferred in each direction")
    parser.add_argument("--journal", type=Path, help="Also save each completed trial to a new JSONL file")
    args = parser.parse_args()
    image = args.image or ("base" if args.suite == "exec" else "node")
    if args.rounds < 1 or args.warmups < 0 or not (1 <= args.bytes <= 5_000_000):
        parser.error("Invalid sample count or payload size")
    if not args.sdk and not args.bloodbox:
        parser.error("Pass --sdk NAME=CHECKOUT and/or --bloodbox")
    modes = args.modes.split(",")
    payload = os.urandom(args.bytes)
    with ExitStack() as stack:
        clients = {}
        if args.bloodbox:
            clients["bloodbox"] = Client(args.port, os.environ["BLOODBOX_API_KEY"], True)
        for spec in args.sdk:
            name, sep, root = spec.partition("=")
            if not (sep and root and name) or name in clients:
                parser.error("Each --sdk needs a unique NAME=CHECKOUT")
            clients[name] = stack.enter_context(adapter(root, image))
        log = stack.enter_context(args.journal.open("x")) if args.journal else None
        prep = {}
        if "template" in modes:
            for name, client in clients.items():
                start = clock()
                stack.enter_context(client.prepare())
                prep[name] = elapsed(start)
        # Rotate product and mode order so the same build does not always go first.
        order = [(name, mode) for mode in modes for name in clients]
        results = {f"{name}.{mode}": {"warmups": [], "samples": []} for name, mode in order}
        for i in range(-args.warmups, args.rounds):
            k = i % len(order)
            for name, mode in order[k:] + order[:k]:
                label = f"{name}.{mode}"
                print(f"round {i + 1}/{args.rounds} {label}", file=sys.stderr, flush=True)
                values = trial(clients[name], mode, args, payload)
                results[label]["warmups" if i < 0 else "samples"].append(values)
                if log:
                    print(json.dumps(dict(trial=i + 1, product=label, ms=values)), file=log, flush=True)
        for rows in results.values():
            rows["summary"] = summary(rows["samples"])
    print(json.dumps(dict(unit="ms", transport="fresh loopback urllib HTTP request through parsed reply",
                          suite=args.suite, sdkImage=image if args.sdk else None,
                          fileBytes=args.bytes if args.suite == "full" else None,
                          rounds=args.rounds, warmups=args.warmups, prepareMs=prep, results=results,
                          p95="statistics.quantiles(n=20, method='exclusive')[18], as in Bloodbox",
                          p95Rank="nearest rank", cpus=1, memoryMiB=512, internet=False), indent=2))


if __name__ == "__main__":
    main()
