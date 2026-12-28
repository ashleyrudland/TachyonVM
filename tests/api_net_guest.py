#!/usr/bin/env python3
"""Run tests/api_net.sh, then python3 -B tests/api_net_guest.py TAP_NAME.

Use an isolated, existing, UP Linux TAP with 192.0.2.1/24, accessible to this
user. The guest uses 192.0.2.2. The test does not configure host networking.
"""
import argparse
import fcntl
import http.client
import json
from pathlib import Path
import platform
import select
import socket
import struct
import tempfile

from api_guest import ASSETS, ROOT, server, wire
from api_devices_guest import Probe

HOST = "192.0.2.1"
GUEST = "192.0.2.2"


def run(vm, tap, udp, initrd, version):
    def put(route, **data):
        vm.call(wire.request(route, **data))

    port = udp.getsockname()[1]
    v2 = version == "V2"
    put("/machine-config", vcpu_count=1, mem_size_mib=512)
    put("/network-interfaces/eth0", iface_id="eth0", host_dev_name=tap,
        guest_mac="02:01:02:03:04:05")
    put("/mmds/config", version=version, network_interfaces=["eth0"], disable_host_get=v2)
    put("/mmds", message="before")
    vm.api.sendall(b"GET /mmds HTTP/1.1\r\nHost: localhost\r\n\r\n")
    with http.client.HTTPResponse(vm.api) as reply:
        reply.begin()
        body = reply.read()
        if v2:
            if reply.status != 405 or b"before" in body:
                raise RuntimeError(f"MMDS host GET was not disabled, {reply.status} {body!r}")
        elif reply.status != 200 or json.loads(body) != {"message": "before"}:
            raise RuntimeError(f"MMDS host GET failed, {reply.status} {body!r}")
    put("/boot-source", kernel_image_path=str(ASSETS / "Image"), initrd_path=str(initrd),
        boot_args=f"{wire.ARGS} ipv6.disable=1 t.port={port} t.v2={int(v2)}")
    put("/actions", action_type="InstanceStart")
    probe = Probe(vm)

    def expect(want, source=None):
        packet, addr = udp.recvfrom(512)
        if packet != want or addr[0] != GUEST or (source and source != addr):
            raise RuntimeError(f"Unexpected UDP datagram from {addr}, {packet!r}")
        return addr

    try:
        guest = expect(b"a")
        udp.sendto(b"b", guest)
        probe.marker("ok host TAP exchange")
        probe.marker("ok guest metadata")
        expect(b"c", guest)
        probe.patch("/mmds", message="after")

        def rate(size, ms):
            probe.patch("/network-interfaces/eth0", iface_id="eth0",
                        tx_rate_limiter={"ops": {"size": size, "refill_time": ms}})

        rate(1, 60000)
        udp.sendto(b"d", guest)
        expect(b"1", guest)
        if select.select([udp], [], [], 0.25)[0]:
            raise RuntimeError("Second guest packet bypassed the TX rate limit")
        rate(0, 0)
        expect(b"2", guest)
        udp.sendto(b"e", guest)
        probe.marker("ok live metadata update")
    except socket.timeout as error:
        tail = probe.log + bytes(vm.serial(0.1))
        raise TimeoutError(f"No UDP response, guest console {tail[-1024:]!r}") from error
    print(f"PASS {version} guest MMDS, host GET {'disabled' if v2 else 'enabled'}, "
          "TAP UDP and runtime TX limit change", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tap", help="name of an existing isolated TAP with 192.0.2.1/24")
    tap = parser.parse_args().tap
    socket.if_nametoindex(tap)
    initrd = ROOT / "build" / "api-net" / platform.machine() / "init.cpio"
    if not initrd.is_file() or not (ASSETS / "Image").is_file():
        parser.error("Run linux/assets.sh and tests/api_net.sh first")
    with tempfile.TemporaryDirectory(dir="/tmp", prefix="tvm-net-") as tmp:
        for version in ("V1", "V2"):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
                request = struct.pack("256s", tap.encode())
                if socket.inet_ntoa(fcntl.ioctl(udp, 0x8915, request)[20:24]) != HOST:  # SIOCGIFADDR
                    parser.error(f"{tap} needs {HOST}/24")
                udp.bind((HOST, 0))
                udp.settimeout(30)
                with server(Path(tmp) / f"{version}.sock") as vm:
                    run(vm, tap, udp, initrd, version)


if __name__ == "__main__":
    main()
