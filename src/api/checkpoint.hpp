#pragma once
#include "devices.hpp"

namespace api {
inline J defaults() {
    return J::object({{"vcpu_count",1}, {"mem_size_mib",128}, {"smt",false}, {"track_dirty_pages",false},
                      {"huge_pages","None"}, {"pcie_hotplug_ports",0}});
}
inline J machine_config(const J& data, const J* current = nullptr) {
    data.fields(current ? "" : "vcpu_count mem_size_mib",
                "vcpu_count mem_size_mib smt track_dirty_pages huge_pages pcie_hotplug_ports cpu_template mem_backend");
    J cfg = current ? *current : defaults();
    cfg.update(data);
    auto cpus = cfg.at("vcpu_count").num(0,8);
    check(cpus && !(cpus > 1 && cpus%2 && cfg.at("smt").flag()),
          "Machine config error: The number of vCPUs must be greater than 0 and must be 1 or an even number if SMT is enabled.");
    cfg.at("mem_size_mib").num(64,512);
    cfg.at("track_dirty_pages").flag();
    check(!cfg.at("smt").flag() && cfg.at("huge_pages").str() == "None" &&
          !cfg.at("pcie_hotplug_ports").num() && cfg.get("mem_backend",{}).absent(),
          "Unsupported machine configuration");
    auto cpu = cfg.get("cpu_template",{});
    check(cpu.absent() || cpu.str() == "None", "CPU templates unavailable");
    cfg.members.erase("cpu_template"); cfg.members.erase("mem_backend");
    return cfg;
}
inline J boot_source(const J& data, bool restore = false) {
    data.fields("kernel_image_path", "initrd_path boot_args");
    J cfg = J::object({{"initrd_path",{}},{"boot_args",{}}});
    cfg.update(data);
    for (string key : {"kernel_image_path","initrd_path"}) {
        if (key == "initrd_path" && cfg.at(key).absent()) continue;
        string path = filename(cfg.at(key));
        if (!restore) {
            Fd file(open(path.c_str(),O_RDONLY | O_CLOEXEC | O_NONBLOCK));
            check(file.fd >= 0 && file.size() > 0, "Missing or empty boot file");
        }
    }
    if (!cfg.at("boot_args").absent()) {
        auto& args = cfg.at("boot_args").str();
        check(args.size() < 2048 && args.find('\0') == string::npos, "Invalid kernel arguments");
    }
    return cfg;
}
inline void sync_parent(const string& file) {
    Fd dir(open(parent(file).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    syscheck(dir.fd >= 0, "open parent");
    dir.sync();
}

struct Staging {
    TempDir dir;
    string path;
    Staging(const string& dest, const string& name) : dir(parent(dest)), path(dir.path + "/" + name) {}
    ~Staging() { unlink(path.c_str()); }
};

// A private state file holds a JSON board description, a byte-for-byte copy
// of the RAM image prefix for pairing, then opaque device state. The worker
// gets only the last section, in an unlinked seekable file.
struct Checkpoint {
#ifdef __APPLE__
    static constexpr const char* format = "TachyonVM-2/hvf-arm64";
#elif defined(__aarch64__)
    static constexpr const char* format = "TachyonVM-2/kvm-arm64";
#else
    static constexpr const char* format = "TachyonVM-2/kvm-x86_64";
#endif
    static constexpr uint64_t MaxDeviceBytes = (2ULL<<30) + (8ULL<<20);
    static constexpr uint64_t MaxConfig = 2ULL<<20;

#ifdef __linux__
    static void auxiliary(const J& req, Worker& worker, bool prepare) {
        if (prepare) {
            req.fields("mem_file_path","sync_snapshot_files");
            req.get("sync_snapshot_files",true).flag();
        } else req.fields("path");
        auto path = absolute(filename(req.at(prepare ? "mem_file_path" : "path")));
        leaf(path);
        // Never replace an existing file with a partial checkpoint or a hint.
        // A hard link publishes without clobbering a concurrently created path.
        check(!file_info(path,true).st_mode, "Use a fresh output path");
        Staging out(path,"output");
        worker.device({prepare ? "prepare" : "working-set",out.path});
        syscheck(!link(out.path.c_str(),path.c_str()), "publish snapshot output");
        sync_parent(path);
    }
#endif

    static void save(const J& req, Worker& worker, J machine, const J& boot, const Devices& devices) {
        req.fields("snapshot_path mem_file_path", "snapshot_type sync_snapshot_files");
        const auto type = req.get("snapshot_type","Full").str();
#ifdef __linux__
        bool diff = type == "Diff" && machine.at("track_dirty_pages").flag();
        check(type == "Full" || diff, "Diff requires Linux and dirty tracking");
#else
        check(type == "Full", "Only Full snapshots are supported");
#endif
        bool sync = req.get("sync_snapshot_files",true).flag();
        auto state = absolute(filename(req.at("snapshot_path")));
        auto ram = absolute(filename(req.at("mem_file_path")));
        auto old = file_info(ram,true), prev = file_info(state,true);
        struct stat a{}, b{};
        Fd state_dir(open(parent(state).c_str(),O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        Fd ram_dir(open(parent(ram).c_str(),O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        syscheck(!fstat(state_dir.fd,&a) && !fstat(ram_dir.fd,&b), "snapshot directory");
        check(!(leaf(state) == leaf(ram) && a.st_dev == b.st_dev && a.st_ino == b.st_ino) &&
              !(old.st_mode && prev.st_mode && old.st_dev == prev.st_dev && old.st_ino == prev.st_ino),
              "Snapshot paths must be distinct");
        for (auto list : {&devices.drives,&devices.pmem}) for (const auto& disk : list->list) {
            auto backing = file_info(filename(disk.at("path_on_host")));
            for (const auto& dest : {old,prev})
                check(!dest.st_mode || dest.st_dev != backing.st_dev || dest.st_ino != backing.st_ino,
                      "Cannot replace an attached disk");
        }
        Staging memory(ram,worker.name), metadata(state,"state");
        Fd out;
        out.open_file(metadata.path,O_RDWR | O_CREAT | O_EXCL);
        Fd image;
#ifdef __linux__
        if (diff) {
            check(old.st_mode && old.st_nlink == 1, "Expected a prepared memory file");
            image.open_file(ram,O_RDONLY | O_NOFOLLOW);
            worker.device({"diff",ram});
        } else
#endif
        {
            worker.save(memory.dir.path);
            image.open_file(memory.path,O_RDONLY);
        }
        auto total = image.size(), device_size = worker.state.size();
        check(total && device_size <= MaxDeviceBytes && (device_size > 0) == (devices.count() > 0),
              "Incomplete checkpoint");
        machine.members.erase("mem_backend");
        auto cfg = J::object({{"format",format},{"machine-config",machine},{"boot-source",boot},
                              {"devices",devices.config()},{"image_bytes",total},{"device_bytes",device_size}});
        string json = cfg.dump();
        check(json.size() <= MaxConfig, "Snapshot configuration too large");
        uint32_t len = json.size();
        write_all(out.fd,&len,sizeof(len)); put(out.fd,json);
        copy_bytes(image.fd,out.fd,std::min<uint64_t>(total,65536));
        worker.state.rewind();
        copy_bytes(worker.state.fd,out.fd,device_size);
        if (sync) out.sync();

#ifdef __linux__
        if (diff) {
            syscheck(!rename(metadata.path.c_str(),state.c_str()), "publish Diff state");
            if (sync) sync_parent(state);
            return;
        }
#endif
        // Keep a hard link until both renames succeed. A crash between
        // renames is still possible, so use fresh paths for durable backups.
        string backup = memory.dir.path + (worker.name == "previous" ? "/prior" : "/previous");
        if (old.st_mode) syscheck(!link(ram.c_str(),backup.c_str()),"preserve old RAM image");
        if (rename(memory.path.c_str(),ram.c_str())) {
            int error = errno; unlink(backup.c_str()); errno = error;
            syscheck(false,"publish RAM image");
        }
        // On a case-insensitive filesystem two previously missing names
        // may have resolved to the very same file after publishing RAM.
        struct stat published{};
        bool collision = !prev.st_mode && !lstat(state.c_str(),&published);
        if (collision || rename(metadata.path.c_str(),state.c_str())) {
            int error = collision ? EEXIST : errno;
            if (old.st_mode) syscheck(!rename(backup.c_str(),ram.c_str()),"restore prior RAM image");
            else syscheck(!unlink(ram.c_str()),"roll back RAM image");
            errno = error; syscheck(false,"publish snapshot metadata");
        }
        if (old.st_mode) unlink(backup.c_str());
        if (sync) { sync_parent(state); if (parent(ram)!=parent(state)) sync_parent(ram); }
    }

    static void apply_overrides(J& board, const J& req, const string& field, const string& collection,
                                const string& id, const string& target) {
        if (!req.has(field)) return;
        const auto& changes = req.at(field);
        check(changes.kind == J::Array, "Expected an array of overrides");
        J seen = J::array();
        for (const auto& change : changes.list) {
            change.fields(id+" "+target);
            auto key = change.at(id).str();
            auto& items = board[collection];
            auto i = Devices::find(items,id,key);
            check(i < items.list.size() && !contains(seen,key), "Invalid device overrides");
            seen.list.push_back(key);
            items.list[i][target] = change.at(target);
        }
    }
    static void configure(Devices& d, const J& board, uint64_t ram) {
        for (string name : {"drives","pmem","network-interfaces"}) {
            if (!board.has(name)) continue;
            auto& items = board.at(name);
            check(items.kind == J::Array && items.list.size() <= 16, "Invalid device collection");
            auto id = name=="drives" ? "drive_id" : name=="pmem" ? "id" : "iface_id";
            for (const auto& item : items.list)
                d.configure("/"+name+"/"+device_id(item.at(id).str()),item,ram);
        }
        for (string key : {"entropy","balloon","memory-hotplug","vsock","mmds-config"}) {
            if (board.has(key) && !board.at(key).absent()) {
                auto path = key=="memory-hotplug" ? "/hotplug/memory" : key=="mmds-config" ? "/mmds/config" : "/"+key;
                d.configure(path,board.at(key),ram);
            }
        }
    }

    static void load(const J& req, Worker& worker, J& machine, J& boot, Devices& devices,
                     int output, int log, bool paused) {
        check(!(req.has("enable_diff_snapshots") && req.has("track_dirty_pages")), "Conflicting dirty tracking options");
        check(!req.get("clock_realtime",false).flag(), "Real-time clock restore is unavailable");
        string huge = req.get("huge_pages","Snapshot").str();
        check(huge == "Snapshot" || huge == "None", "Unsupported huge pages");
        J backend = req.get("mem_backend",J::object({{"backend_type","File"},{"backend_path",req.get("mem_file_path",{})}}));
        backend.fields("backend_type backend_path");
        check(backend.at("backend_type").str()=="File", "Only File memory backends are supported");
        for (auto field : {"drive_overrides","pmem_overrides","network_overrides"}) {
            if (!req.has(field)) continue;
            auto& overrides = req.at(field);
            check(overrides.kind == J::Array, "Invalid device overrides");
            for (auto& entry : overrides.list)
                check(entry.kind==J::Object && entry.members.size()==2, "Invalid device overrides");
        }
        string ram = filename(backend.at("backend_path"));
        Fd in, image;
        in.open_file(filename(req.at("snapshot_path")),O_RDONLY | O_NONBLOCK);
        image.open_file(ram,O_RDONLY | O_NONBLOCK);
        uint32_t len = 0;
        check(in.size() >= sizeof(len), "Invalid snapshot state");
        read_all(in.fd,&len,sizeof(len));
        check(len > 0 && len <= MaxConfig, "Invalid snapshot state");
        auto config = Parser{bytes(in.fd,len)}.object();
        config.fields("format machine-config boot-source devices image_bytes device_bytes");
        check(config.at("format").str() == format, "Incompatible snapshot build or platform");
        uint64_t total = config.at("image_bytes").num(1), extra = config.at("device_bytes").num(0,MaxDeviceBytes);
        auto prefix = std::min<uint64_t>(total,65536);
        check(image.size()==total && in.size()==sizeof(len)+len+prefix+extra &&
              bytes(image.fd,prefix)==bytes(in.fd,prefix), "Snapshot files do not match");
        machine = machine_config(config.at("machine-config"));
        machine["track_dirty_pages"] = req.get("track_dirty_pages",req.get("enable_diff_snapshots",false)).flag();
        machine["mem_backend"] = backend;
        boot = boot_source(config.at("boot-source"),true);
        auto board = config.at("devices");
        board.fields("drives pmem network-interfaces entropy balloon memory-hotplug vsock mmds-config");
        apply_overrides(board,req,"drive_overrides","drives","drive_id","path_on_host");
        apply_overrides(board,req,"pmem_overrides","pmem","id","path_on_host");
        apply_overrides(board,req,"network_overrides","network-interfaces","iface_id","host_dev_name");
        if (req.has("vsock_override")) {
            check(!board.at("vsock").absent(), "No vsock to override");
            req.at("vsock_override").fields("uds_path");
            board["vsock"].update(req.at("vsock_override"));
        }
        configure(devices,board,machine.at("mem_size_mib").num());
        check((extra > 0) == (devices.count() > 0), "Missing or unexpected device section");
        copy_bytes(in.fd,worker.state.fd,extra);
        string args;
        auto records = devices.board(args,J::object());
#ifdef __linux__
        string advice;
        if (req.has("working_set_path")) advice = absolute(filename(req.at("working_set_path")));
        worker.start(machine,boot,args,records,output,log,ram,paused,advice);
#else
        worker.start(machine,boot,args,records,output,log,ram,paused);
#endif
    }
};
} // namespace api
