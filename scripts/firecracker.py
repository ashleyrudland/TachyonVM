#!/usr/bin/env python3
"""Firecracker v1.19 HTTP control for TachyonVM's single-vCPU board."""
import argparse
import json
import os
from pathlib import Path
import platform
import signal
import socketserver
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler

from api_worker import Worker, fingerprint
from api_devices import BEFORE_START, Devices, boolean, check, fields, integer, path, regular

VERSION = "1.19.0-tachyonvm"
FORMAT = "TachyonVM-1/" + sys.platform + "/" + platform.machine()
DEFAULTS = dict(vcpu_count=1, mem_size_mib=128, smt=False, track_dirty_pages=False,
                huge_pages="None", pcie_hotplug_ports=0, mem_backend=None)
LIMIT = 51200


def unique(pairs):
    obj = dict(pairs)
    check(len(obj) == len(pairs), "Duplicate JSON field")
    return obj


def parse(data):
    def invalid(value):
        raise ValueError("Invalid number " + value)

    value = json.loads(data.decode("utf-8"), object_pairs_hook=unique, parse_constant=invalid)
    check(type(value) is dict, "Expected a JSON object")
    return value


def machine(data, base=None):
    fields(data, ("vcpu_count", "mem_size_mib") if base is None else (), (*DEFAULTS, "cpu_template"))
    config = dict(DEFAULTS if base is None else base)
    cpus = data.get("vcpu_count", config["vcpu_count"])
    if type(cpus) is int and (cpus == 0 or (cpus > 1 and cpus % 2 and data.get("smt") is True)):
        raise ValueError("Machine config error: The number of vCPUs must be greater than 0 "
                         "and must be 1 or an even number if SMT is enabled.")
    for key, value in data.items():
        if key == "mem_size_mib":
            config[key] = integer(value, 64, 512)
        elif key == "track_dirty_pages":
            config[key] = boolean(value)
        elif key == "cpu_template":
            check(value in (None, "None"), "CPU templates are unavailable")
        else:
            expected = DEFAULTS[key]
            check(type(value) is type(expected) and value == expected,
                  f"This board requires {key} = {json.dumps(expected)}")
    return config


def boot_source(data, *, restoring=False):
    fields(data, ("kernel_image_path",), ("initrd_path", "boot_args"))
    for key in ("kernel_image_path", "initrd_path"):
        if key == "initrd_path" and data.get(key) is None:
            continue
        file = path(data[key])
        if not restoring:
            check(file.is_file() and file.stat().st_size > 0, "Missing or empty " + key)
    args = data.get("boot_args")
    check(args is None or (isinstance(args, str) and "\0" not in args and len(args.encode()) < 2048),
          "Invalid kernel command line")
    return dict(data, boot_args=args, initrd_path=data.get("initrd_path"))


def merge(target, patch):
    # MMDS uses JSON Merge Patch (RFC 7396).
    if not isinstance(patch, dict):
        return patch
    result = dict(target) if isinstance(target, dict) else {}
    for key, value in patch.items():
        if value is None:
            result.pop(key, None)
        else:
            result[key] = merge(result.get(key), value)
    return result


def open_output(value):
    file = path(value)
    fd = os.open(file, os.O_WRONLY | os.O_CREAT | os.O_APPEND | os.O_NONBLOCK | os.O_NOFOLLOW, 0o600)
    return os.fdopen(fd, "ab", buffering=0)


class Instance:
    def __init__(self, instance_id):
        self.id = instance_id
        self.lock = threading.Lock()
        self.state = "Not started"
        self.machine = DEFAULTS.copy()
        self.devices = Devices()
        self.boot = self.worker = self.mmds = None
        self.logger = self.metrics = self.serial = None
        self.log = self.sink = self.output = None
        self.requests = self.failures = 0
        self.stop = threading.Event()
        self.running = threading.Event()
        self.configured = False

    def set_running(self, running):
        self.state = "Running" if running else "Paused"
        if running:
            self.running.set()
        else:
            self.running.clear()

    def configure(self, name, data):
        check(not self.worker, "Configuration is only available before boot")
        if name == "logger":
            fields(data, (), ("log_path", "level", "show_level", "show_log_origin"))
            level = data.get("level", "Info")
            check(isinstance(level, str) and level.lower() in
                  ("error", "warning", "info", "debug", "trace", "off"), "Invalid log level")
            for key in ("show_level", "show_log_origin"):
                boolean(data.get(key, False))
            if "log_path" in data:
                stream = open_output(data["log_path"])
                if self.log:
                    self.log.close()
                self.log = stream
            self.logger = dict(data, level=level)
        elif name == "metrics":
            fields(data, ("metrics_path",), ("properties", "emit_id"))
            props = data.get("properties", {})
            check(isinstance(props, dict) and all(isinstance(v, str) for v in props.values()),
                  "Metrics properties must be strings")
            boolean(data.get("emit_id", False))
            check(self.metrics is None, "Metrics already initialized")
            self.sink = open_output(data["metrics_path"])
            self.metrics = data
        else:
            fields(data, ("serial_out_path",))
            check(self.serial is None, "Serial output already configured")
            self.output = open_output(data["serial_out_path"])
            os.set_blocking(self.output.fileno(), True)
            self.serial = data

    def log_call(self, method, route, status):
        if not self.logger:
            return
        level = "Error" if status >= 400 else "Info"
        threshold = self.logger["level"].lower()
        if threshold == "off" or (level == "Info" and threshold in ("error", "warning")):
            return
        prefix = level + " " if self.logger.get("show_level") else ""
        if self.logger.get("show_log_origin"):
            prefix += "firecracker.py "
        try:
            (self.log or sys.stderr.buffer).write(f"{prefix}{method} {route} {status}\n".encode())
        except OSError:
            pass

    def flush(self):
        check(self.sink, "Metrics are not configured")
        doc = {"utc_timestamp_ms": time.time_ns() // 1000000,
               "tachyonvm": {"api_requests": self.requests, "api_errors": self.failures}}
        if self.metrics.get("emit_id"):
            doc["id"] = self.id
        if "properties" in self.metrics:
            doc["properties"] = self.metrics["properties"]
        data = (json.dumps(doc, allow_nan=False) + "\n").encode()
        check(self.sink.write(data) == len(data), "Failed to flush metrics")

    def save(self, data):
        fields(data, ("snapshot_path", "mem_file_path"), ("snapshot_type", "sync_snapshot_files"))
        check(self.state == "Paused", "Pause the VM before creating a snapshot")
        check(not self.devices.count(), "Snapshots with virtio devices are not supported")
        check(data.get("snapshot_type", "Full") == "Full", "Only Full snapshots are supported")
        sync = boolean(data.get("sync_snapshot_files", True))
        state, memory = path(data["snapshot_path"]), path(data["mem_file_path"])
        check(state.resolve() != memory.resolve(), "Snapshot paths must be distinct")
        for file in (state, memory):
            if file.exists() or file.is_symlink():
                regular(file)
        if state.exists() and memory.exists():
            check(not state.samefile(memory), "Snapshot paths must be distinct")
        # Stage on each destination filesystem. Keep a link to the previous
        # memory image until the metadata rename succeeds. The two renames
        # cannot be made crash-atomic across filesystems.
        with tempfile.TemporaryDirectory(dir=state.parent) as state_dir, \
                tempfile.TemporaryDirectory(dir=memory.parent) as image_dir:
            image = self.worker.save(Path(image_dir))
            obj = {"format": FORMAT, "image": fingerprint(image),
                   "machine-config": dict(self.machine, mem_backend=None), "boot-source": self.boot}
            tmp = Path(state_dir) / "state"
            with tmp.open("xb") as out:
                os.fchmod(out.fileno(), 0o600)
                out.write(json.dumps(obj).encode())
                if sync:
                    out.flush()
                    os.fsync(out.fileno())
            previous = Path(image_dir) / (".old" if image.name != ".old" else ".backup")
            if memory.exists():
                os.link(memory, previous)
            image.replace(memory)
            try:
                # Also catch case aliases of previously absent destinations.
                check(not state.exists() or not state.samefile(memory),
                      "Snapshot paths must be distinct")
                tmp.replace(state)
            except BaseException:
                if previous.exists():
                    previous.replace(memory)
                else:
                    memory.unlink()
                raise
        if sync:
            for parent in {state.parent, memory.parent}:
                fd = os.open(parent, os.O_RDONLY | os.O_DIRECTORY)
                try:
                    os.fsync(fd)
                finally:
                    os.close(fd)

    def load(self, data):
        fields(data, ("snapshot_path",), ("mem_file_path", "mem_backend", "resume_vm",
               "enable_diff_snapshots", "track_dirty_pages", "network_overrides",
               "drive_overrides", "pmem_overrides", "clock_realtime", "huge_pages"))
        check("mem_file_path" in data or "mem_backend" in data,
              "An error occurred when deserializing the json body of a request: missing field: "
              "either `mem_backend` or `mem_file_path` is required.")
        check(("mem_file_path" in data) != ("mem_backend" in data),
              "Specify exactly one of mem_backend or mem_file_path")
        check(not (self.worker or self.configured or self.boot or self.serial or self.mmds is not None or self.devices.count()),
              "Load requires a fresh instance with only logging or metrics configured")
        check(not ("track_dirty_pages" in data and "enable_diff_snapshots" in data),
              "Specify only one dirty tracking option")
        for key in ("network_overrides", "drive_overrides", "pmem_overrides"):
            check(data.get(key, []) == [], "Device overrides are unavailable")
        check(not boolean(data.get("clock_realtime", False)), "Real-time clock restore is unavailable")
        check(data.get("huge_pages", "Snapshot") in ("Snapshot", "None"), "Unsupported huge pages")
        resume = boolean(data.get("resume_vm", False))
        dirty = boolean(data.get("track_dirty_pages", data.get("enable_diff_snapshots", False)))
        backend = data.get("mem_backend", {"backend_type": "File", "backend_path": data.get("mem_file_path")})
        fields(backend, ("backend_type", "backend_path"))
        check(backend["backend_type"] == "File", "Only File memory backends are supported")
        memory = regular(path(backend["backend_path"]))
        with regular(path(data["snapshot_path"])).open("rb") as state:
            raw = state.read(LIMIT + 1)
        check(len(raw) <= LIMIT, "Invalid snapshot state file")
        obj = parse(raw)
        fields(obj, ("format", "image", "machine-config"), ("boot-source",))
        check(obj["format"] == FORMAT, "Incompatible TachyonVM snapshot")
        check(obj["image"] == fingerprint(memory), "Snapshot state and memory do not match")
        config = machine(obj["machine-config"])
        # Record what booted the guest without reopening its original images.
        boot = obj.get("boot-source")
        if boot is not None:
            boot = boot_source(boot, restoring=True)
        config.update(track_dirty_pages=dirty, mem_backend=backend)
        self.worker = Worker(None, self.stop, memory, not resume, self.output, self.log, ram_mib=config["mem_size_mib"])
        self.machine = config
        self.boot = boot
        self.set_running(resume)

    def dispatch(self, method, route, data):
        check(not self.stop.is_set(), "Instance is shutting down")
        check(route.startswith("/") and not route.startswith("//"), "Invalid resource path")
        if route.split("/")[1] in ("drives", "pmem", "network-interfaces", "entropy", "vsock",
                                   "balloon", "hotplug") or route == "/mmds/config":
            return self.devices.dispatch(method, route, data, self.worker, self.machine["mem_size_mib"])
        if method == "GET":
            if route == "/":
                return dict(id=self.id, state=self.state, app_name="TachyonVM", vmm_version=VERSION)
            if route == "/version":
                return {"firecracker_version": VERSION}
            if route in ("/machine-config", "/vm/config"):
                config = self.machine.copy()
                if config["mem_backend"] is None:
                    config.pop("mem_backend")
                if route == "/machine-config":
                    return config
                # Logger and metrics sinks are process-local, outside the VM configuration.
                return {"machine-config": config, "boot-source": self.boot, **self.devices.config(),
                        "logger": None, "metrics": None}
            if route == "/mmds":
                if self.devices.mmds and self.devices.mmds["disable_host_get"]:
                    raise PermissionError("Host MMDS queries are disabled")
                return self.mmds or {}
        elif route == "/machine-config" and method in ("PUT", "PATCH"):
            check(not self.worker, "Machine configuration is only available before boot")
            candidate = machine(data, self.machine if method == "PATCH" else None)
            check(not self.devices.balloon or self.devices.balloon["amount_mib"] <= candidate["mem_size_mib"],
                  "Balloon exceeds configured RAM")
            self.machine = candidate
            self.configured = True
            return
        elif route == "/mmds" and method in ("PUT", "PATCH"):
            check(method == "PUT" or self.mmds is not None, "MMDS is not initialized")
            merged = merge(self.mmds, data) if method == "PATCH" else data
            self.devices.set_metadata(self.worker, merged)
            self.mmds = merged
            return
        elif method == "PATCH" and route == "/vm":
            fields(data, ("state",))
            check(self.worker, BEFORE_START)
            check(data["state"] in ("Paused", "Resumed"), "Expected Paused or Resumed")
            pause = data["state"] == "Paused"
            self.worker.command(b"P" if pause else b"U")
            self.set_running(not pause)
            return
        elif method == "PUT":
            if route in ("/logger", "/serial", "/metrics"):
                return self.configure(route[1:], data)
            if route == "/boot-source":
                check(not self.worker, "Boot source is only available before boot")
                self.boot = boot_source(data)
                return
            if route == "/actions":
                fields(data, ("action_type",))
                if data["action_type"] == "SendCtrlAltDel":
                    check(self.worker, BEFORE_START)
                    self.worker.device("power")
                    return
                if data["action_type"] == "FlushMetrics":
                    check(self.worker, BEFORE_START)
                    return self.flush()
                check(data["action_type"] == "InstanceStart", "Unsupported action")
                check(not self.worker, "Instance has already started")
                check(self.boot, "Configure a kernel before starting")
                args = self.boot["boot_args"]
                if args is None:
                    args = "console=ttyS0 reboot=k panic=1 pci=off"
                args, devices = self.devices.board(args, self.mmds)
                self.worker = Worker(dict(self.boot, boot_args=args), self.stop, output=self.output,
                                     log=self.log, ram_mib=self.machine["mem_size_mib"], devices=devices)
                self.set_running(True)
                return
            if route == "/snapshot/create":
                return self.save(data)
            if route == "/snapshot/load":
                return self.load(data)
        raise ValueError(f"Unsupported TachyonVM request: {method} {route}")

    def console(self):
        # Leave input queued while paused. Wake immediately on resume without
        # polling, and always frame serial data separately from control bytes.
        while not self.stop.is_set():
            self.running.wait()
            if self.stop.is_set():
                return
            chunk = os.read(0, 256)
            if not chunk:
                return
            for byte in chunk:
                while not self.stop.is_set():
                    self.running.wait()
                    with self.lock:
                        if self.stop.is_set():
                            return
                        if self.state != "Running":
                            continue
                        try:
                            if self.worker.command(bytes((ord("T"), byte))):
                                break
                        except (OSError, RuntimeError):
                            return
                    self.stop.wait(0.001)  # Retry only when the UART FIFO is full.

    def close(self):
        self.stop.set()
        self.running.set()
        with self.lock:
            if self.worker:
                self.worker.close()
            for stream in (self.log, self.sink, self.output):
                if stream:
                    stream.close()


class Request(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 30

    def log_message(self, *args):
        pass  # Logs go to the configured logger, never the guest console.

    def respond(self, status, obj=None):
        body = b"" if obj is None else json.dumps(obj, allow_nan=False).encode()
        self.send_response_only(status)
        if body:
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
        if self.close_connection:
            self.send_header("Connection", "close")
        self.end_headers()
        if body and self.command != "HEAD":
            self.wfile.write(body)

    def send_error(self, code, message=None, explain=None):
        self.close_connection = True
        self.respond(code, {"fault_message": message or "Malformed request"})

    def handle_call(self):
        instance = self.server.instance
        try:
            if "Transfer-Encoding" in self.headers or len(self.headers.get_all("Content-Length", [])) > 1:
                return self.send_error(400, "Invalid request framing")
            length = self.headers.get("Content-Length", "0")
            if not length.isascii() or not length.isdigit() or len(length) > 10:
                return self.send_error(400, "Invalid Content-Length")
            size = int(length)
            if size > LIMIT:
                return self.send_error(413, "Request body too large")
            raw = self.rfile.read(size)
            check(len(raw) == size, "Incomplete body")
            if self.command == "GET":
                check(not size, "GET requests cannot contain a body")
                data = {}
            elif not size and self.command == "PATCH" and self.path in (
                    "/balloon/hinting/start", "/balloon/hinting/stop"):
                data = {}
            else:
                data = parse(raw)
            with instance.lock:
                reply = instance.dispatch(self.command, self.path, data)
                code = 204 if reply is None else 200
        except (ValueError, OSError, RuntimeError, OverflowError) as error:
            code = 405 if self.path == "/mmds" and isinstance(error, PermissionError) else 400
            reply = {"fault_message": str(error)}
        with instance.lock:
            instance.requests += 1
            instance.failures += int(code >= 400)
            instance.log_call(self.command, self.path, code)
        self.respond(code, reply)

    do_GET = do_PUT = do_PATCH = do_DELETE = do_POST = handle_call


class Server(socketserver.ThreadingUnixStreamServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        if not isinstance(sys.exc_info()[1], (BrokenPipeError, ConnectionResetError)):
            super().handle_error(request, client_address)


def serve(address, instance):
    # Binding must fail if any file already owns the requested address.
    # Only remove the socket we actually bound, even if it was replaced.
    previous = os.umask(0o177)
    try:
        server = Server(address, Request)
        original = os.lstat(address)
    finally:
        os.umask(previous)
    stop = instance.stop
    for signum in (signal.SIGTERM, signal.SIGINT):
        signal.signal(signum, lambda *_: stop.set())
    try:
        with server:
            server.instance = instance
            server.timeout = 0.2
            threading.Thread(target=instance.console, daemon=True).start()
            while not stop.is_set():
                server.handle_request()
                if instance.worker and instance.worker.process.poll() is not None:
                    return instance.worker.process.returncode
    finally:
        try:
            if os.path.samestat(original, os.lstat(address)):
                os.unlink(address)
        except FileNotFoundError:
            pass
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--api-sock", default="/run/firecracker.socket")
    parser.add_argument("--id", default="anonymous-instance")
    parser.add_argument("--version", action="version", version="TachyonVM API " + VERSION)
    parser.add_argument("--log-path")
    parser.add_argument("--level", default="Info")
    parser.add_argument("--show-level", action="store_true")
    parser.add_argument("--show-log-origin", action="store_true")
    parser.add_argument("--metrics-path")
    parser.add_argument("--config-file", type=Path)
    args = parser.parse_args()
    instance = Instance(args.id)
    try:
        if args.log_path:
            instance.configure("logger", dict(log_path=args.log_path, level=args.level,
                               show_level=args.show_level, show_log_origin=args.show_log_origin))
        if args.metrics_path:
            instance.configure("metrics", dict(metrics_path=args.metrics_path))
        if args.config_file:
            config = parse(args.config_file.read_bytes())
            resources = {"drives": "drive_id", "network-interfaces": "iface_id", "pmem": "id"}
            routes = {"memory-hotplug": "hotplug/memory", "mmds-config": "mmds/config"}
            order = ("machine-config", "boot-source", "logger", "metrics", "serial", *resources,
                     "entropy", "vsock", "balloon", *routes)
            fields(config, ("boot-source",), order)
            for name in order:
                if name not in config:
                    continue
                value = config[name]
                if name in resources:
                    check(type(value) is list, "Device collection must be an array")
                    for device in value:
                        check(type(device) is dict and isinstance(device.get(resources[name]), str),
                              "Missing device ID")
                        instance.dispatch("PUT", "/" + name + "/" + device[resources[name]], device)
                else:
                    instance.dispatch("PUT", "/" + routes.get(name, name), value)
            instance.dispatch("PUT", "/actions", {"action_type": "InstanceStart"})
        return serve(args.api_sock, instance)
    except (OSError, ValueError, RuntimeError) as error:
        parser.error(str(error))
    finally:
        instance.close()


if __name__ == "__main__":
    sys.exit(main())
