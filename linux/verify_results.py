#!/usr/bin/env python3
"""Check the published Linux comparisons offline, including the unprivileged run records."""
import json
from pathlib import Path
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
    def table(name, generated):
        require((directory / (name + ".md")).read_text() == generated, f"{name}.md differs from raw results")

    files = ("results", "first", "prior", "series", "trio", "saves", "replicate",
             "pairs", "preparation", "on-demand", "gaps")
    data = {name: json.loads((directory / (name + ".json")).read_text()) for name in files}
    main, prior = data["results"], data["prior"]
    env = main["environment"]
    http = json.loads((directory / "http.json").read_text())
    table("http", http_report.render(http))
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
    print(f"Verified nine reports, paired intervals, guest and monitor hashes, and {status}.")


if __name__ == "__main__":
    verify(Path(__file__).resolve().parents[1] / "results" / "linux")
