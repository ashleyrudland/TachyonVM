#!/usr/bin/env python3
"""Check the published Linux comparisons offline, including the unprivileged run records."""
import json
import math
from pathlib import Path
import statistics
from types import SimpleNamespace

if __package__:
    from . import gap_probe, http_report, regression, report, restore_series, restore_trio, save_series
else:
    import gap_probe
    import http_report
    import regression
    import report
    import restore_series
    import restore_trio
    import save_series

require = report.require


def check_sdk_start(doc, *, javascript=False):
    require(doc["unit"] == "ms" and doc["warmups"] == 0, "Unexpected SDK units or warmups")
    require(doc["guest"] == dict(vcpus=1, memoryMiB=512, internet=False), "Unexpected SDK guest")
    series = doc["series"]
    expected = {"first", "cold", "auto", "template", "node-cold", "node-template"}
    if javascript:
        expected.add("node-first")
        require(doc["baseline"] == "22314b962ff1e48fdeef885dd88cbbcf26e4bc84",
                "Unexpected JavaScript comparison baseline")
    require(set(series) == expected, "Missing SDK series")
    shell = {"start", "first", "startToFirst", "repeat", "shell", "external", "delete"}
    full = shell | {"node", "write", "read", "copy", "pause", "resume", "afterResume",
                    "resumeToFirst", "nodeAfterResume", "memoryPause", "memoryResume", "afterMemoryResume"}
    for mode, group in series.items():
        keys = group["metrics"]
        command, total = ("node", "startToNode") if mode.startswith("node-") else ("first", "startToFirst")
        metrics = {"start", command, total, "delete"} if command == "node" else (
            shell if mode in ("auto", "first") else full)
        require(len(keys) == len(metrics) and set(keys) == metrics,
                f"Invalid SDK metrics in {mode}")
        fresh = mode in ("first", "node-first")
        labels = {"cold", "auto"} if fresh else {"previous", "current"}
        require(set(group) == labels | {"metrics"}, f"Incomplete SDK comparison in {mode}")
        rounds = 100 if fresh else (160 if javascript else 60)
        for label in labels:
            rows = group[label]
            require(len(rows) == rounds, f"Missing SDK samples in {mode}/{label}")
            for row in rows:
                require(len(row) == len(keys) and all(type(v) in (float, int) and math.isfinite(v) and v > 0 for v in row),
                        "Invalid SDK timing")
                sample = dict(zip(keys, row))
                require(sample[total] + 0.000002 >= sample["start"] + sample[command],
                        "SDK first reply omits part of startup")
                if "resumeToFirst" in sample:
                    require(sample["resumeToFirst"] + 0.000002 >= sample["resume"] + sample["afterResume"],
                            "SDK first reply after resume omits part of restore")
            if fresh or (label == "current" and not mode.endswith("template")):
                times = [row[keys.index("start")] for row in rows]
                p95 = statistics.quantiles(times, n=20, method="exclusive")[18]
                require(p95 < 100, f"SDK {mode}/{label} start p95 exceeded the target")
            if javascript and (mode == "node-first" or (mode == "node-cold" and label == "current")):
                replies = [row[keys.index(total)] for row in rows]
                p95 = statistics.quantiles(replies, n=20, method="exclusive")[18]
                require(p95 < 100, f"SDK {mode}/{label} first JavaScript reply exceeded the p95 target")


def check_guest_images(doc, schedule):
    """Check paired SDK trial coverage, including slower samples."""
    require(schedule in {"images-before", "images", "write", "write-unpacked", "write-confirm"},
            "Unknown SDK schedule")
    before = schedule == "images-before"
    writes = schedule.startswith("write")
    unpacked = schedule == "write-unpacked"
    baseline = ("df9178b8c0bf3121a011362963133a6c2d6ee48c" if writes else
                "65b023fe70f36780cfed2f1897950f004ab80e04")
    if writes:
        require(doc["fileBytes"] == 512, "Unexpected write size")
    require(doc["unit"] == "ms" and doc["warmups"] == 0 and
            doc["guest"] == dict(vcpus=1, memoryMiB=512, internet=False) and
            doc["baseline"] == baseline and doc["rounds"] == 160 and
            (unpacked or doc["freshRounds"] == 100), "Unexpected guest image benchmark")
    shell = {"start", "first", "startToFirst", "repeat", "shell", "external", "delete"}
    node = {"start", "node", "startToNode", "delete"}
    lifecycle = shell | {"write", "read", "copy", "pause", "resume", "afterResume",
                         "resumeToFirst", "memoryPause", "memoryResume", "afterMemoryResume"}
    expected = {"base-exec-auto": shell, "node-exec-auto": shell}
    for mode in ("cold", "template"):
        expected["node-node-" + mode] = node
        expected["node-full-" + mode] = lifecycle | {"node", "nodeAfterResume"}
        expected["base-linux-" + mode] = lifecycle | {"bash", "bashAfterResume"}
    for mode in ("cold", "auto"):
        expected[f"node-node-{mode}-fresh"] = node
        for image in ("base", "node"):
            expected[f"{image}-exec-{mode}-fresh"] = shell
    repeats = ([name for name in expected if name.endswith("-fresh") or name == "node-exec-auto"]
               if before else ["base-linux-cold"])
    if schedule == "write":
        repeats += ["base-exec-auto", "node-exec-auto-fresh", "base-linux-cold", "base-linux-cold"]
    elif schedule == "write-confirm":
        expected = {name: shell for name in ("base-exec-auto", "node-exec-auto-fresh")}
        repeats = list(expected) * 3
    elif unpacked:
        expected = {name: keys for name, keys in expected.items() if name.endswith("-cold")}
        repeats = []
    require(doc["series"].keys() == expected.keys(), "Incomplete guest image comparison")
    require(sorted(doc.get("repeated", [])) == sorted(repeats), "Unexpected repeats")
    for name, metrics in expected.items():
        group = doc["series"][name]
        keys = group["metrics"]
        require(set(group) == {"metrics", "previous", "current"} and
                len(keys) == len(metrics) and set(keys) == metrics, f"Invalid metrics in {name}")
        pairs = (100 if name.endswith("-fresh") else 160) * (1 + repeats.count(name))
        for label in ("previous", "current"):
            require(len(group[label]) == pairs, f"Unexpected sample count in {name}")
            for row in group[label]:
                require(len(row) == len(keys) and all(type(v) in (int, float) and math.isfinite(v) and v > 0
                                                       for v in row), f"Invalid sample in {name}")
                sample = dict(zip(keys, row))
                for total, first, second in (("startToFirst", "start", "first"), ("startToNode", "start", "node"),
                                             ("resumeToFirst", "resume", "afterResume")):
                    if total in metrics:
                        require(sample[total] + 0.000002 >= sample[first] + sample[second],
                                f"{name} omits part of {total}")
        if not before and not unpacked and not name.endswith("-template"):
            total = "startToNode" if "startToNode" in metrics else "startToFirst"
            replies = [row[keys.index(total)] for row in group["current"]]
            p95 = statistics.quantiles(replies, n=20, method="exclusive")[18]
            require(p95 < 100, f"{name} first reply exceeded the 100 ms p95 target")


def check_image_api(api):
    fields = {"API ready", "Start to guest ready", "Pause acknowledgement", "Full snapshot",
              "Resume acknowledgement", "Load acknowledgement", "First guest reply",
              "Scattered access", "16 MiB write", "256 MiB write", "CPU time"}
    require(set(api) == {"previous", "current"}, "Unexpected HTTP comparison")
    for arm in api.values():
        require(len(arm) == 200, "Missing HTTP samples")
        for row in arm:
            require(set(row) == fields and all(type(v) in (int, float) and math.isfinite(v) and v > 0
                                               for v in row.values()), "Invalid HTTP timing")
            require(row["Load acknowledgement"] <= row["First guest reply"] <= row["Scattered access"]
                    <= row["16 MiB write"] <= row["256 MiB write"], "Invalid HTTP timing order")


def check_credentials(name, doc, uid):
    records = doc["process_credentials"]
    require(records and all(records.values()), f"{name}: missing monitor credentials")
    for monitor, entries in records.items():
        for entry in entries:
            cred = entry["credentials"]
            require(entry["instances"] > 0 and cred["euid"] == uid and int(cred["cap_eff"], 16) == 0,
                    f"{name}: unexpected credentials for {monitor}")


def check_probe(doc, env, builds):
    # The short-gap diagnostic deliberately substitutes only the busy initramfs.
    assets = dict(env["assets_sha256"])
    assets["busy.cpio"] = doc["hashes"]["busy.cpio"]
    require(doc["threshold_us"] == 100 and doc["rate"] == 0 and
            assets["busy.cpio"] != env["assets_sha256"]["busy.cpio"] and
            doc["environment"] == dict(env, assets_sha256=assets), "Wrong diagnostic workload")
    binaries = env["binaries_sha256"]
    expected = {**builds, report.BV: binaries["bloodvm"], report.PREPARED: binaries["bloodvm"],
                report.FC: binaries["firecracker"]}
    require(doc["binaries_sha256"] == expected and len(doc["rounds"]) == doc["requested_rounds"] > 0,
            "Mismatched gap probe binaries or missing rounds")
    cfg = SimpleNamespace(runs=doc["runs"], checks=doc["checks"])
    for name in expected:
        mode = report.RV if name in builds else name
        samples = [r[name] for r in doc["rounds"]]
        for sample in samples:
            gap_probe.verify(sample, mode, cfg)
        require(gap_probe.stats(samples) == doc["statistics"][name], f"Stale gap statistics for {name}")


def verify(directory):
    for schedule in ("images-before", "images", "write", "write-unpacked", "write-confirm"):
        check_guest_images(json.loads((directory / f"sdk-{schedule}.json").read_text()), schedule)
    for schedule in ("images", "write"):
        check_image_api(json.loads((directory / f"api-{schedule}.json").read_text()))
    check_sdk_start(json.loads((directory / "sdk-start.json").read_text()))
    check_sdk_start(json.loads((directory / "sdk-javascript.json").read_text()), javascript=True)

    def table(name, generated):
        require((directory / (name + ".md")).read_text() == generated, f"{name}.md differs from raw results")

    files = ("results", "first", "prior", "series", "trio", "saves", "replicate",
             "pairs", "preparation", "on-demand", "gaps")
    data = {name: json.loads((directory / (name + ".json")).read_text()) for name in files}
    main, prior = data["results"], data["prior"]
    env = main["environment"]
    http = json.loads((directory / "http.json").read_text())
    table("http", http_report.render(http))
    release = json.loads((directory / "http-release.json").read_text())
    table("http-release", http_report.render(release))
    require(release["config"] == dict(http["config"], rates=[-1], prepared=False),
            "Unexpected release comparison workload")
    for key in ("bloodvm", "firecracker", "Image", "restored.cpio", "busy.cpio"):
        require(release["sha256"][key] == http["sha256"][key], f"Unexpected release input {key}")
    for name in ("bloodvm", "firecracker"):
        require(http["sha256"][name] == env["binaries_sha256"][name], f"Unexpected HTTP baseline {name}")
    for name, digest in env["assets_sha256"].items():
        require(http["sha256"][name] == digest, f"Unexpected HTTP guest asset {name}")
    measured = [http["sha256"][name] + "  " + name + "-x86_64"
                for name in ("tachyonvm-api", "tachyonvm-api-worker")]
    require((directory / "http-builds.sha256").read_text().splitlines() == measured,
            "Unverified HTTP executable")
    require(http["config"] == dict(idle_rounds=4, live_rounds=20, rates=[0, 5, -1], runs=15,
                                   repeats=1, prepared=True, filesystem="tmpfs", vcpus=1, mib=512),
            "Unexpected published HTTP workload or trial count")
    repeat = json.loads((directory / "http-repeat.json").read_text())
    table("http-repeat", http_report.render(repeat))
    require(repeat["config"] == dict(http["config"], live_rounds=0, prepared=False),
            "Unexpected repeat workload")
    require(repeat["sha256"] == {**http["sha256"], "tachyonvm-api": repeat["sha256"]["tachyonvm-api"]},
            "Different worker, baseline or guest assets in the repeat")
    server = repeat["sha256"]["tachyonvm-api"] + "  tachyonvm-api-x86_64"
    require(server in (directory / "api-server-builds.sha256").read_text().splitlines(),
            "Unverified repeat server")
    group = report.publication_group(main)
    if group:
        require(env["userfaultfd_access"] is False, "Unexpected userfaultfd access")
    else:
        uid = env["credentials"]["euid"]
        require(uid > 0 and int(env["credentials"]["cap_eff"], 16) == 0, "Privileged controller")
        require(all(env["userfaultfd"][k] == 0 for k in
                    ("access_acl", "readable", "writable", "unprivileged_sysctl")), "Unexpected userfaultfd access")
    builds = dict(prior=prior["environment"]["binaries_sha256"]["tachyonvm"],
                  candidate=env["binaries_sha256"]["tachyonvm"])
    require(builds["candidate"] in (directory / "x86_64-chain.log").read_text(), "Untested executable")
    for name, doc in data.items():
        require(report.publication_group(doc) == group, f"{name}: different publication group")
        if not group:
            check_credentials(name, doc, uid)
        if name not in ("prior", "preparation", "gaps"):
            require(doc["environment"] == env, f"{name}: different environment, guest or binaries")
    for name in ("pairs", "preparation"):
        require(data[name]["binaries_sha256"] == builds, f"{name}: different builds")
    prep = data["preparation"]
    fields = ("mib", "vcpus") if group else ("kernel", "arch", "mib", "vcpus")
    require(all(prep[k] == env[k] for k in fields) and
            prep["assets_sha256"] == {k: env["assets_sha256"][k] for k in ("Image", "busy.cpio")},
            "Different preparation environment or guest")
    check_probe(data["gaps"], env, builds)

    table("summary", report.render([main], score=True))
    table("first", report.render([data["first"]], score=True))
    # A recorded slowdown must reproduce exactly. It is not a validation error.
    table("regression", regression.render(prior, main)[0])
    for name, module in (("series", restore_series), ("trio", restore_trio),
                         ("saves", save_series), ("replicate", save_series)):
        doc = data[name]
        require(doc["prior_sha256"] == builds["prior"], f"{name}: different reference executable")
        computed = module.analyze(doc)
        require(computed == doc, f"{name}: stale derived statistics")
        table(name, module.markdown(computed))
    status = "archived privilege flags" if group else "process credentials"
    print(f"Verified SDK and HTTP samples, reports, paired intervals, guest and monitor hashes, and {status}.")


if __name__ == "__main__":
    verify(Path(__file__).resolve().parents[1] / "results" / "linux")
