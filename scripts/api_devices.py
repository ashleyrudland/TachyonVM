"""Validate Firecracker device requests and encode the native board configuration."""
import ipaddress
import json
import os
from pathlib import Path
import re
import stat
import sys

STATS = ("swap_in swap_out major_faults minor_faults free_memory total_memory available_memory "
         "disk_caches hugetlb_allocations hugetlb_failures oom_kill alloc_stall async_scan "
         "direct_scan async_reclaim direct_reclaim").split()
MAX_DEVICES = 16
BEFORE_START = "The requested operation is not supported before starting the microVM."


def check(condition, message):
    if not condition:
        raise ValueError(message)


def fields(data, required=(), optional=()):
    check(type(data) is dict, "Expected a JSON object")
    for key in required:
        check(key in data, "Missing field " + key)
    for key in data:
        check(key in required or key in optional, "Unsupported field " + key)


def boolean(value):
    check(type(value) is bool, "Expected a boolean")
    return value


def integer(value, low=0, high=0xffffffff):
    check(type(value) is int and low <= value <= high, f"Expected an integer from {low} to {high}")
    return value


def path(value):
    check(isinstance(value, str) and value and "\0" not in value, "Invalid file path")
    value.encode("utf-8")
    return Path(value)


def regular(file):
    check(stat.S_ISREG(file.lstat().st_mode), "Expected a regular file")
    return file


def encode(*values):
    parts = [str(int(x)) if isinstance(x, bool) else str(x) for x in values]
    for item in parts:
        check(not any(c in item for c in ("\x1f", "\0", "\n")), "Invalid device field")
    return "\x1f".join(parts)


def backing(value, readonly, pmem=False):
    file = regular(path(value))
    encode(file)
    check(os.access(file, os.R_OK if readonly else os.R_OK | os.W_OK), "Cannot access backing file")
    size = file.stat().st_size
    alignment = 2 << 20 if pmem else 512
    check(size and size % alignment == 0, f"Backing file must be a positive multiple of {alignment} bytes")
    check(not pmem or size <= 2 << 30, "Persistent memory is limited to 2 GiB")


def limits(config):
    result = []
    for direction in ("rx_rate_limiter", "tx_rate_limiter"):
        limiter = config.get(direction)
        if limiter is None:
            limiter = {}
        fields(limiter, (), ("ops", "bandwidth"))
        for key in ("bandwidth", "ops"):
            item = limiter.get(key)
            if item is None:
                result.extend((0, 0, 0))
                continue
            fields(item, ("size", "refill_time"), ("one_time_burst",))
            result.extend(integer(item.get(k, 0), 0, (1 << 63)-1)
                          for k in ("size", "refill_time", "one_time_burst"))
            check(bool(item["size"]) == bool(item["refill_time"]), "Incomplete rate limit")
    return result


def io_limits(config):
    return limits({"rx_rate_limiter": config.get("rate_limiter")})[:6]


def metadata_json(data):
    return json.dumps(data, sort_keys=True, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


class Devices:
    def __init__(self):
        self.drives, self.pmem, self.net = {}, {}, {}
        self.balloon = self.hotplug = self.entropy = self.vsock = self.mmds = None

    def count(self):
        return (len(self.drives) + len(self.pmem) + len(self.net) +
                sum(x is not None for x in (self.balloon, self.hotplug, self.entropy, self.vsock)))

    def config(self):
        return {"drives": list(self.drives.values()), "network-interfaces": list(self.net.values()),
                "pmem": list(self.pmem.values()), "balloon": self.balloon, "memory-hotplug": self.hotplug,
                "vsock": self.vsock, "entropy": self.entropy, "mmds-config": self.mmds,
                "cpu-config": None, "device-passthrough": []}

    def metadata(self, iface, data):
        if not self.mmds or iface not in self.mmds["network_interfaces"]:
            return ("", 0, 0, "{}")
        return (self.mmds["ipv4_address"], self.mmds["version"] == "V2", self.mmds["imds_compat"],
                metadata_json(data or {}))

    def set_metadata(self, worker, data):
        # Match the native indexer's depth and UTF-8 limits before publishing.
        pending = [(data, 0)]
        while pending:
            item, depth = pending.pop()
            check(depth <= 128, "MMDS nesting limit exceeded")
            if isinstance(item, (dict, list)):
                children = item.values() if isinstance(item, dict) else item
                pending.extend((child, depth + 1) for child in children)
        encoded = metadata_json(data)
        check(len(encoded.encode()) <= 51200, "MMDS data too large")
        if worker and self.mmds:
            worker.device("mmds", encoded)

    def board(self, args, data):
        records = []
        for disk in self.drives.values():
            records.append(encode("disk", disk["drive_id"], path(disk["path_on_host"]).absolute(),
                                  disk["is_read_only"], disk["cache_type"] == "Writeback", *io_limits(disk)))
            if disk["is_root_device"]:
                root = "PARTUUID=" + disk["partuuid"] if disk.get("partuuid") else "/dev/vda"
                args += " root=" + root + (" ro" if disk["is_read_only"] else " rw")
        for pmem in self.pmem.values():
            records.append(encode("pmem", pmem["id"], path(pmem["path_on_host"]).absolute(), pmem["read_only"]))
            if pmem["root_device"]:
                args += " root=/dev/pmem0" + (" ro" if pmem["read_only"] else " rw")
        if self.entropy is not None:
            records.append(encode("rng", "", *io_limits(self.entropy)))
        if self.balloon:
            b = self.balloon
            records.append(encode("balloon", "", b["amount_mib"], b["stats_polling_interval_s"],
                                  b["deflate_on_oom"], b["free_page_hinting"], b["free_page_reporting"]))
        if self.hotplug:
            h = self.hotplug
            records.append(encode("memory", "", h["total_size_mib"], h["block_size_mib"], h["slot_size_mib"]))
        if self.vsock:
            records.append(encode("vsock", "", self.vsock["guest_cid"], path(self.vsock["uds_path"]).absolute()))
        for key, nic in self.net.items():
            records.append(encode("net", key, nic["host_dev_name"], nic.get("guest_mac") or "",
                                  nic.get("mtu") or 0, *limits(nic), *self.metadata(key, data)))
        check(len(args.encode()) < 2048, "Kernel command line too long")
        return args, "\n".join(records)

    def add(self, is_new):
        check(not is_new or self.count() < MAX_DEVICES, "Too many devices")

    def storage(self, kind, key, data):
        pmem = kind == "pmem"
        root, ro, uid = ("root_device", "read_only", "id") if pmem else ("is_root_device", "is_read_only", "drive_id")
        table = self.pmem if pmem else self.drives
        self.add(key not in table)
        if pmem:
            fields(data, (uid, "path_on_host"), (root, ro, "rate_limiter"))
        else:
            fields(data, (uid, "path_on_host", root), (ro, "cache_type", "io_engine", "partuuid",
                   "num_queues", "blk_size", "rate_limiter", "socket", "discard", "topology"))
            topology = dict(physical_block_exp=0, alignment_offset=0, min_io_size=0, opt_io_size=128)
            if "topology" in data:
                fields(data["topology"], (), topology)
                for field, value in data["topology"].items():
                    integer(value, topology[field], topology[field])
            check(data.get("cache_type", "Unsafe") in ("Unsafe", "Writeback"), "Invalid cache type")
            check(data.get("io_engine", "Sync") == "Sync" and data.get("socket") is None, "Only Sync drives are supported")
            check(not boolean(data.get("discard", False)), "Discard is unavailable")
            integer(data.get("blk_size", 512), 512, 512)
            if data.get("num_queues") is not None:
                integer(data["num_queues"], 1, 1)
            if data.get("partuuid") is not None:
                check(isinstance(data["partuuid"], str) and re.fullmatch(r"[0-9A-Fa-f-]+", data["partuuid"]),
                      "Invalid partition UUID")
        check(data[uid] == key, "Device ID mismatch")
        if pmem:
            check(data.get("rate_limiter") is None, "PMEM rate limiting is unavailable")
        else:
            io_limits(data)
        config = {root: boolean(data.get(root, False)), ro: boolean(data.get(ro, False)), "rate_limiter": None}
        if not pmem:
            config.update(cache_type="Unsafe", io_engine="Sync", discard=False, blk_size=512,
                          num_queues=None, partuuid=None, socket=None)
        config.update(data)
        if not pmem:
            config["topology"] = topology
        backing(data["path_on_host"], config[ro], pmem)
        if config[root]:
            for devices, field in ((self.drives, "is_root_device"), (self.pmem, "root_device")):
                check(not any(dev[field] for i, dev in devices.items() if devices is not table or i != key),
                      "A root device already exists")
        table[key] = config
        if config[root]:
            ordered = {key: config, **table}
            table.clear()
            table.update(ordered)

    def network(self, key, data):
        self.add(key not in self.net)
        fields(data, ("iface_id", "host_dev_name"), ("guest_mac", "mtu", "rx_rate_limiter", "tx_rate_limiter"))
        check(data["iface_id"] == key, "Interface ID mismatch")
        name = data["host_dev_name"]
        check(isinstance(name, str) and re.fullmatch(r"[a-zA-Z0-9_.-]{1,15}", name), "Invalid TAP name")
        mac = data.get("guest_mac")
        if mac is not None:
            check(isinstance(mac, str) and re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", mac)
                  and not int(mac[:2], 16) & 1, "Invalid guest MAC")
        if data.get("mtu") is not None:
            integer(data["mtu"], 68, 65535)
        limits(data)
        check(sys.platform == "linux", "TAP devices require Linux")
        for ident, other in self.net.items():
            if ident != key:
                check(name != other["host_dev_name"], "TAP already in use")
                check(not mac or mac.lower() != (other.get("guest_mac") or "").lower(), "Duplicate MAC")
        if self.mmds and key in self.mmds["network_interfaces"]:
            remaining = [i for i in self.mmds["network_interfaces"] if i != key]
            self.mmds = dict(self.mmds, network_interfaces=remaining) if remaining else None
        self.net[key] = data

    def put(self, name, key, data, ram):
        if name in ("drives", "pmem"):
            return self.storage(name, key, data)
        if name == "network-interfaces":
            return self.network(key, data)
        if name == "mmds/config":
            fields(data, ("network_interfaces",), ("version", "ipv4_address", "imds_compat", "disable_host_get"))
            ids = data["network_interfaces"]
            check(isinstance(ids, list) and ids and all(type(i) is str and i in self.net for i in ids)
                  and len(set(ids)) == len(ids), "Expected configured network interfaces")
            cfg = dict(version="V1", ipv4_address="169.254.169.254", imds_compat=False, disable_host_get=False)
            cfg.update(data)
            cfg["network_interfaces"] = [i for i in self.net if i in ids]
            check(cfg["version"] in ("V1", "V2"), "Invalid MMDS version")
            address = cfg["ipv4_address"]
            check(type(address) is str and ipaddress.IPv4Address(address).is_link_local and
                  1 <= int(address.split(".")[2]) <= 254, "Invalid MMDS address")
            boolean(cfg["imds_compat"])
            boolean(cfg["disable_host_get"])
            self.mmds = cfg
        elif name == "entropy":
            fields(data, (), ("rate_limiter",))
            io_limits(data)
            self.add(self.entropy is None)
            self.entropy = {"rate_limiter": data.get("rate_limiter")}
        elif name == "vsock":
            fields(data, ("guest_cid", "uds_path"), ("vsock_id",))
            check(isinstance(data.get("vsock_id", ""), str), "Invalid vsock ID")
            integer(data["guest_cid"], 3, 0xfffffffe)
            file = path(data["uds_path"]).absolute()
            encode(file)
            check(len(os.fsencode(file)) < 104 and not os.path.lexists(file), "Unavailable vsock path")
            self.add(self.vsock is None)
            self.vsock = dict(guest_cid=data["guest_cid"], uds_path=data["uds_path"])
        elif name == "balloon":
            fields(data, ("amount_mib", "deflate_on_oom"),
                   ("stats_polling_interval_s", "free_page_hinting", "free_page_reporting"))
            cfg = dict(stats_polling_interval_s=0, free_page_hinting=False, free_page_reporting=False)
            cfg.update(data)
            integer(cfg["amount_mib"], 0, ram)
            integer(cfg["stats_polling_interval_s"], 0, 65535)
            for k in ("deflate_on_oom", "free_page_hinting", "free_page_reporting"):
                boolean(cfg[k])
            self.add(self.balloon is None)
            self.balloon = cfg
        elif name == "hotplug/memory":
            fields(data, ("total_size_mib",), ("slot_size_mib", "block_size_mib"))
            block = integer(data.get("block_size_mib", 2), 2)
            slot = integer(data.get("slot_size_mib", 128), 128)
            total = integer(data["total_size_mib"], 128, 2048)
            check(not (block & (block-1) or slot % 128 or slot % block or total % slot),
                  "Invalid memory slot or block alignment")
            self.add(self.hotplug is None)
            self.hotplug = dict(total_size_mib=total, slot_size_mib=slot, block_size_mib=block)
        else:
            raise ValueError("Unsupported device operation")

    def dispatch(self, method, route, data, worker, ram):
        name = route.lstrip("/")
        key = None
        if name.split("/")[0] in ("drives", "network-interfaces", "pmem"):
            name, _, key = name.partition("/")
            check(re.fullmatch(r"[A-Za-z0-9_]{1,64}", key), "Invalid resource ID")
        if method == "PUT":
            check(worker is None, "Configure devices before starting the guest")
            return self.put(name, key, data, ram)
        if method == "GET" and name == "balloon":
            check(self.balloon, "Balloon is not configured")
            return self.balloon.copy()
        check(worker, BEFORE_START)
        if method == "PATCH" and name == "drives":
            fields(data, ("drive_id",), ("path_on_host", "rate_limiter"))
            check(data["drive_id"] == key and key in self.drives and len(data) > 1, "Invalid drive update")
            new = self.drives[key].copy()
            image = ""
            if "path_on_host" in data:
                backing(data["path_on_host"], new["is_read_only"])
                new["path_on_host"] = data["path_on_host"]
                image = path(data["path_on_host"]).absolute()
            if "rate_limiter" in data:
                fields(data["rate_limiter"], (), ("bandwidth", "ops"))
                new["rate_limiter"] = {**(new["rate_limiter"] or {}), **data["rate_limiter"]}
            worker.device("disk", key, image, *io_limits(new))
            self.drives[key] = new
            return
        if method == "PATCH" and name == "network-interfaces":
            fields(data, ("iface_id",), ("rx_rate_limiter", "tx_rate_limiter"))
            check(data["iface_id"] == key and key in self.net, "Invalid interface")
            config = self.net[key].copy()
            for direction in ("rx_rate_limiter", "tx_rate_limiter"):
                if direction in data:
                    fields(data[direction], (), ("bandwidth", "ops"))
                    config[direction] = {**(config.get(direction) or {}), **data[direction]}
            worker.device("net", key, *limits(config))
            self.net[key] = config
            return
        if name == "hotplug/memory":
            check(self.hotplug, "Memory hotplug is not configured")
            if method == "PATCH":
                fields(data, ("requested_size_mib",))
                value = integer(data["requested_size_mib"], 0, self.hotplug["total_size_mib"])
                check(value % self.hotplug["block_size_mib"] == 0, "Unaligned memory size")
                worker.device("memory", value)
                return
            if method == "GET":
                plugged, requested = worker.device("hotplug")
                return dict(self.hotplug, plugged_size_mib=plugged, requested_size_mib=requested)
        check(self.balloon and name.startswith("balloon"), "Unknown device")
        if method == "GET" and name in ("balloon/statistics", "balloon/hinting/status"):
            target, actual, host, guest, valid, *values = worker.device("stats")
            if name == "balloon/hinting/status":
                check(self.balloon["free_page_hinting"], "Hinting is disabled")
                return {"host_cmd": host, **({"guest_cmd": guest} if guest != 0xffffffff else {})}
            check(self.balloon["stats_polling_interval_s"], "Statistics are disabled")
            stats = dict(target_pages=target, actual_pages=actual, target_mib=target//256, actual_mib=actual//256)
            stats.update((k, values[i]) for i, k in enumerate(STATS) if valid & (1 << i))
            return stats
        check(method == "PATCH", "Unsupported device operation")
        if name in ("balloon", "balloon/statistics"):
            resize = name == "balloon"
            field = "amount_mib" if resize else "stats_polling_interval_s"
            fields(data, (field,))
            worker.device("balloon" if resize else "interval", integer(data[field], 0, ram if resize else 65535))
            self.balloon = dict(self.balloon, **data)
        elif name == "balloon/hinting/start":
            fields(data, (), ("acknowledge_on_stop",))
            worker.device("start", boolean(data.get("acknowledge_on_stop", True)))
        elif name == "balloon/hinting/stop":
            fields(data)
            worker.device("stop")
        else:
            raise ValueError("Unsupported device operation")
