#pragma once
#include "checkpoint.hpp"

namespace api {
constexpr const char* Version = "1.19.0-tachyonvm";
constexpr const char* BeforeStart = "The requested operation is not supported before starting the microVM.";
constexpr size_t MaxBody = 51200;
struct Denied : std::runtime_error { using std::runtime_error::runtime_error; };

struct Instance {
    string id = "anonymous-instance";
    J machine = defaults(), boot, metadata, logger, metrics, serial;
    Fd log, sink, output;
    Devices devices;
    std::unique_ptr<Worker> worker;
    std::unique_ptr<Worker> standby;
    bool configured = false, paused = false;
    uint64_t requests = 0, failures = 0;

    void prepare() {
#if defined(__linux__) && defined(__x86_64__)
        struct stat kvm{};
        if (std::getenv("TACHYON_NO_STANDBY") || lstat("/dev/kvm",&kvm) || !S_ISCHR(kvm.st_mode)) return;
        auto next = std::make_unique<Worker>();
        next->start(machine,boot,"","",output.fd,log.fd,"",false,"",true);
        standby = std::move(next);
#endif
    }
    std::unique_ptr<Worker> acquire() {
        if (standby) return std::move(standby);
        return std::make_unique<Worker>();
    }

    void record(const string& method, const string& path, int code) {
        ++requests;
        if (code >= 400) ++failures;
        if (logger.absent()) return;
        auto level = logger.at("level").str();
        if (level == "off" || (code < 400 && (level=="error" || level=="warning"))) return;
        string msg;
        if (logger.get("show_level",false).flag()) msg += code >= 400 ? "Error " : "Info ";
        if (logger.get("show_log_origin",false).flag()) msg += "tachyonvm-api ";
        msg += method + " " + path + " " + to_string(code) + "\n";
        try { put(log.fd < 0 ? 2 : log.fd,msg); } catch (const std::exception&) {}
    }
    void configure(const string& path, J data) {
        check(!worker, "Configure logging and serial before starting the VM");
        if (path == "/logger" || path == "/serial") standby.reset();
        int flags = O_WRONLY | O_CREAT | O_APPEND | O_NONBLOCK;
        if (path == "/logger") {
            data.fields("", "log_path level show_level show_log_origin");
            string level = data.get("level","Info").str();
            for (auto& c : level) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
            check(level=="error" || level=="warning" || level=="info" || level=="debug" ||
                  level=="trace" || level=="off", "Invalid log level");
            data["level"] = level;
            data.get("show_level",false).flag(); data.get("show_log_origin",false).flag();
            if (data.has("log_path")) log.open_file(filename(data.at("log_path")),flags);
            logger = std::move(data);
        } else if (path == "/metrics") {
            data.fields("metrics_path","properties emit_id");
            check(metrics.absent(), "Metrics already configured");
            auto props = data.get("properties",J::object());
            check(props.kind == J::Object, "Expected metrics properties");
            for (const auto& kv : props.members) kv.second.str();
            data.get("emit_id",false).flag();
            sink.open_file(filename(data.at("metrics_path")),flags);
            metrics = std::move(data);
        } else {
            data.fields("serial_out_path");
            check(serial.absent(), "Serial already configured");
            output.open_file(filename(data.at("serial_out_path")),flags);
            syscheck(!fcntl(output.fd,F_SETFL,O_APPEND), "serial output");
            serial = std::move(data);
        }
    }
    void flush() {
        check(!metrics.absent(),"Metrics are not configured");
        auto counts = J::object({{"api_requests",requests},{"api_errors",failures}});
        auto doc = J::object({{"utc_timestamp_ms",uint64_t(millis(CLOCK_REALTIME))},{"tachyonvm",counts}});
        if (metrics.get("emit_id",false).flag()) doc["id"] = id;
        if (metrics.has("properties")) doc["properties"] = metrics.at("properties");
        put(sink.fd, doc.dump()+"\n");
    }
    void start() {
        check(!worker && !boot.absent(), "Expected a boot source and a stopped VM");
        string args = boot.at("boot_args").absent() ? "console=ttyS0 reboot=k panic=1 pci=off" : boot.at("boot_args").str();
        auto records = devices.board(args,metadata.absent() ? J::object() : metadata);
        auto next = acquire();
        next->start(machine,boot,args,records,output.fd,log.fd,"",false);
        worker = std::move(next);
    }
    void load(const J& data) {
        data.fields("snapshot_path", "mem_file_path mem_backend resume_vm enable_diff_snapshots track_dirty_pages "
#ifdef __linux__
                    "working_set_path "
#endif
                    "network_overrides drive_overrides pmem_overrides vsock_override clock_realtime huge_pages");
        check(data.has("mem_backend") || data.has("mem_file_path"),
              "An error occurred when deserializing the json body of a request: missing field: either "
              "\x60mem_backend\x60 or \x60mem_file_path\x60 is required.");
        check(data.has("mem_backend") != data.has("mem_file_path"),"Specify exactly one of mem_backend or mem_file_path");
        check(!worker && !configured && boot.absent() && serial.absent() && metadata.absent() && !devices.count(),
              "Load requires a fresh instance");
        bool hold = !data.get("resume_vm",false).flag();
        auto next = acquire();
        J cfg, kernel;
        Devices restored;
        Checkpoint::load(data,*next,cfg,kernel,restored,output.fd,log.fd,hold);
        machine = std::move(cfg); boot = std::move(kernel); devices = std::move(restored);
        paused = hold; worker = std::move(next);
    }
    J request(const string& method, const string& path, const J& data) {
        bool get = method=="GET", change = method=="PUT", patch = method=="PATCH";
        if (get && path=="/") return J::object({{"id",id},{"app_name","TachyonVM"},{"vmm_version",Version},
                                {"state",!worker ? "Not started" : paused ? "Paused" : "Running"}});
        // Report the client protocol independently of the VMM identity at /.
        if (get && path=="/version") return J::object({{"firecracker_version","1.19.0"}});
        if (get && path=="/vm/config") {
            auto doc = devices.config();
            doc.update(J::object({{"machine-config",machine},{"boot-source",boot},{"cpu-config",{}},
                                 {"device-passthrough",J::array()},{"logger",{}},{"metrics",{}}}));
            return doc;
        }
        if (path == "/machine-config") {
            if (get) return machine;
            check(!worker && (change || patch), "Invalid machine configuration request");
            auto cfg = machine_config(data, patch ? &machine : nullptr);
            check(devices.balloon.absent() || devices.balloon.at("amount_mib").num() <= cfg.at("mem_size_mib").num(),
                  "Balloon exceeds configured RAM");
            machine = std::move(cfg); configured = true;
        } else if (change && path=="/boot-source") {
            check(!worker,"Already started");
            boot = boot_source(data);
        } else if (change && (path=="/serial" || path=="/logger" || path=="/metrics")) {
            configure(path,data);
        } else if (path=="/mmds") {
            if (get) {
                if (!devices.mmds.absent() && devices.mmds.at("disable_host_get").flag())
                    throw Denied("Host MMDS queries are disabled");
                return metadata.absent() ? J::object() : metadata;
            }
            check(change || (patch && !metadata.absent()), "MMDS is not initialized");
            J merged = change ? data : metadata;
            if (patch) merged.merge(data);
            string text = merged.dump();
            check(text.size() <= MaxBody,"MMDS data too large");
            if (patch) Parser{text}.object();
            if (worker && !devices.mmds.absent()) worker->device({"mmds",text});
            metadata = std::move(merged);
        } else if (change && path=="/actions") {
            data.fields("action_type");
            auto& action = data.at("action_type").str();
            if (action=="InstanceStart") start();
            else {
                check(worker != nullptr, BeforeStart);
                if (action=="FlushMetrics") flush();
                else if (action=="SendCtrlAltDel") worker->device({"power"});
                else throw std::runtime_error("Unsupported action");
            }
        } else if (patch && path=="/vm") {
            data.fields("state");
            check(worker != nullptr, BeforeStart);
            auto& state = data.at("state").str();
            check(state=="Paused" || state=="Resumed","Invalid VM state");
            if (paused != (state=="Paused")) worker->command(paused ? "U" : "P");
            paused = state=="Paused";
#ifdef __linux__
        } else if (change && path=="/snapshot/prepare") {
            check(worker && !paused && machine.at("track_dirty_pages").flag(),
                  "Prepare requires a running VM with dirty tracking");
            Checkpoint::auxiliary(data,*worker,true);
        } else if (change && path=="/snapshot/working-set") {
            check(worker && machine.has("mem_backend"), "Working set requires a restored VM");
            Checkpoint::auxiliary(data,*worker,false);
#endif
        } else if (change && path=="/snapshot/create") {
            check(worker && paused, "Pause the VM before creating a snapshot");
            Checkpoint::save(data,*worker,machine,boot,devices);
        } else if (change && path=="/snapshot/load") load(data);
        else if (get && path=="/balloon") {
            check(!devices.balloon.absent(),"Balloon is not configured");
            return devices.balloon;
        } else if (change && !worker) {
            Devices next = devices;
            next.configure(path,data,machine.at("mem_size_mib").num());
            devices = std::move(next);
        } else {
            check(worker != nullptr, BeforeStart);
            return devices.runtime(method,path,data,*worker,machine.at("mem_size_mib").num());
        }
        return {};
    }
    void boot_sdk(const J& doc) {
        // An SDK initramfs may be self-contained or use one read-only
        // image. Reject other devices and metadata before opening files.
        doc.fields("machine-config boot-source", "pmem");
        doc.at("machine-config").fields("vcpu_count mem_size_mib");
        doc.at("boot-source").fields("kernel_image_path initrd_path boot_args");
        const auto media = doc.get("pmem", J::array());
        check(media.kind == J::Array && media.list.size() <= 1, "Expected at most one SDK image");
        const J* image = media.list.empty() ? nullptr : &media.list[0];
        string pmem_id;
        if (image) {
            image->fields("id path_on_host read_only root_device");
            pmem_id = device_id(image->at("id").str());
            check(image->at("read_only").flag() && !image->at("root_device").flag(),
                  "Expected a read-only non-root SDK image");
        }
        check(!doc.at("boot-source").at("initrd_path").absent(), "Missing SDK guest image");
        request("PUT","/machine-config",doc.at("machine-config"));
        request("PUT","/boot-source",doc.at("boot-source"));
        if (image) request("PUT","/pmem/"+pmem_id,*image);
        const auto& expected = doc.at("machine-config");
        check(machine.at("vcpu_count").num() == expected.at("vcpu_count").num() &&
              machine.at("mem_size_mib").num() == expected.at("mem_size_mib").num() &&
              devices.count() == media.list.size() && devices.pmem.list.size() == media.list.size() &&
              devices.mmds.absent() && metadata.absent(),
              "Unexpected SDK machine configuration");
        if (image) {
            const auto& actual = devices.pmem.list[0];
            check(actual.at("id").str() == pmem_id &&
                  actual.at("path_on_host").str() == image->at("path_on_host").str() &&
                  actual.at("read_only").flag() && !actual.at("root_device").flag(),
                  "Unexpected SDK image");
        }
        start();
    }
    void from_file(const string& file) {
        Fd fd;
        fd.open_file(file,O_RDONLY | O_NONBLOCK);
        check(fd.size() <= Checkpoint::MaxConfig, "Oversize configuration file");
        auto doc = Parser{bytes(fd.fd,fd.size())}.object();
        doc.fields("boot-source", "machine-config logger serial metrics drives pmem network-interfaces "
                   "entropy balloon memory-hotplug vsock mmds-config");
        for (string name : {"machine-config","boot-source","logger","serial","metrics"})
            if (doc.has(name)) request("PUT","/"+name,doc.at(name));
        Checkpoint::configure(devices,doc,machine.at("mem_size_mib").num());
        start();
    }
};
} // namespace api
