#!/usr/bin/env python3
"""Check the published Linux comparisons offline, including the unprivileged run records."""
import json
from pathlib import Path
from types import SimpleNamespace

if __package__:
    from . import gap_probe, regression, report, restore_series, restore_trio, save_series
else:
    import gap_probe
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
    print(f"Verified seven reports, paired intervals, guest and monitor hashes, and {status}.")


if __name__ == "__main__":
    verify(Path(__file__).resolve().parents[1] / "results" / "linux")
