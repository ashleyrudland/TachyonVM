#pragma once
#include "worker.hpp"

namespace api {
inline string bit(const J& v) { return v.flag() ? "1" : "0"; }
inline bool contains(const J& list, const string& value) {
    for (const auto& item : list.list) if (item.str() == value) return true;
    return false;
}
inline void limits(vector<string>& out, const J& cfg, const string& field) {
    auto limiter = cfg.get(field, {});
    if (!limiter.absent()) limiter.fields("", "bandwidth ops");
    for (const char* key : {"bandwidth", "ops"}) {
        auto rule = limiter.get(key, {});
        if (rule.absent()) { out.insert(out.end(), 3, "0"); continue; }
        rule.fields("size refill_time", "one_time_burst");
        auto size = rule.at("size").num(), ms = rule.at("refill_time").num();
        check(bool(size) == bool(ms), "Incomplete rate limit");
        out.push_back(to_string(size)); out.push_back(to_string(ms));
        out.push_back(to_string(rule.get("one_time_burst", 0).num()));
    }
}
inline string device_id(const string& name) {
    check(!name.empty() && name.size() <= 64 &&
          name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == string::npos,
          "Invalid device ID");
    return name;
}
inline string mac_key(string mac) {
    check(mac.size() == 17, "Invalid guest MAC");
    for (int i = 0; i < 17; ++i) {
        char& c = mac[i];
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        check(i%3 == 2 ? c == ':' : (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'), "Invalid MAC");
    }
    check(string("02468ace").find(mac[1]) != string::npos, "Multicast guest MAC");
    return mac;
}
inline void metadata_ip(const string& ip) {
    check(ip.rfind("169.254.", 0) == 0, "MMDS address must be link-local");
    auto split = ip.find('.', 8);
    check(split != string::npos, "Invalid MMDS address");
    for (auto v : {ip.substr(8, split-8), ip.substr(split+1)}) {
        check(!v.empty() && v.size() <= 3 && v.find_first_not_of("0123456789") == string::npos &&
              (v.size() == 1 || v[0] != '0') && std::atoi(v.c_str()) <= 255, "Invalid MMDS address");
    }
    auto net = std::atoi(ip.c_str()+8);
    check(net > 0 && net < 255, "Reserved MMDS address");
}

struct Devices {
    J drives = J::array(), pmem = J::array(), net = J::array();
    J balloon, hotplug, entropy, vsock, mmds;

    size_t count() const {
        return drives.list.size() + pmem.list.size() + net.list.size() +
               !balloon.absent() + !hotplug.absent() + !entropy.absent() + !vsock.absent();
    }
    J config() const {
        return J::object({{"drives", drives}, {"pmem", pmem}, {"network-interfaces", net},
                         {"balloon", balloon}, {"memory-hotplug", hotplug}, {"entropy", entropy},
                         {"vsock", vsock}, {"mmds-config", mmds}});
    }
    static size_t find(const J& items, const string& key, const string& id) {
        for (size_t i = 0; i < items.list.size(); ++i)
            if (items.list[i].at(key).str() == id) return i;
        return items.list.size();
    }
    static void backing(const J& data, bool persistent) {
        string path = filename(data.at("path_on_host"));
        auto size = file_info(path).st_size;
        bool ro = data.at(persistent ? "read_only" : "is_read_only").flag();
        check(!access(path.c_str(), ro ? R_OK : R_OK | W_OK), "Backing file is inaccessible");
        check(size > 0 && size % (persistent ? (2 << 20) : 512) == 0, "Invalid backing file alignment");
        check(!persistent || size <= (2LL << 30), "Persistent memory exceeds 2 GiB");
    }
    void storage(bool persistent, const string& id, const J& data) {
        string root = persistent ? "root_device" : "is_root_device";
        string ro = persistent ? "read_only" : "is_read_only";
        string key = persistent ? "id" : "drive_id";
        J& items = persistent ? pmem : drives;
        J cfg = J::object({{root, false}, {ro, false}, {"rate_limiter", {}}});
        if (persistent) {
            data.fields("id path_on_host", "root_device read_only rate_limiter");
            check(data.get("rate_limiter", {}).absent(), "Persistent memory rate limits unavailable");
        } else {
            data.fields("drive_id path_on_host is_root_device",
                        "is_read_only cache_type io_engine partuuid num_queues blk_size rate_limiter socket discard topology");
            cfg.update(J::object({{"cache_type","Unsafe"}, {"io_engine","Sync"}, {"partuuid",{}},
                                  {"num_queues",{}}, {"blk_size",512}, {"socket",{}}, {"discard",false}}));
        }
        cfg.update(data);
        check(cfg.at(key).str() == id, "Device ID mismatch");
        if (!persistent) {
            string cache = cfg.at("cache_type").str();
            check(cache == "Unsafe" || cache == "Writeback", "Invalid cache type");
            check(cfg.at("io_engine").str() == "Sync" && cfg.at("socket").absent() &&
                  !cfg.at("discard").flag(), "Expected a synchronous file-backed disk");
            cfg.at("blk_size").num(512,512);
            if (!cfg.at("num_queues").absent()) cfg.at("num_queues").num(1,1);
            if (!cfg.at("partuuid").absent()) {
                auto& uuid = cfg.at("partuuid").str();
                check(!uuid.empty() && uuid.find_first_not_of("0123456789AaBbCcDdEeFf-") == string::npos,
                      "Invalid partition UUID");
            }
            J topology = J::object({{"physical_block_exp",0}, {"alignment_offset",0},
                                    {"min_io_size",0}, {"opt_io_size",128}});
            if (data.has("topology")) {
                auto& t = data.at("topology");
                t.fields("", "physical_block_exp alignment_offset min_io_size opt_io_size");
                for (const auto& [field, value] : t.members)
                    check(value.num() == topology.at(field).num(), "Unsupported disk topology");
            }
            cfg["topology"] = topology;
            vector<string> test; limits(test, cfg, "rate_limiter");
        }
        backing(cfg, persistent);
        bool first = cfg.at(root).flag();
        auto pos = find(items, key, id);
        if (pos < items.list.size()) items.list.erase(items.list.begin() + pos);
        if (first) {
            for (auto& disk : drives.list) check(!disk.at("is_root_device").flag(), "Duplicate root disk");
            for (auto& p : pmem.list) check(!p.at("root_device").flag(), "Duplicate root disk");
            pos = 0;
        }
        items.list.insert(items.list.begin() + pos, cfg);
    }
    void network(const string& id, const J& data) {
#ifndef __linux__
        throw std::runtime_error("TAP devices require Linux");
#endif
        data.fields("iface_id host_dev_name", "guest_mac mtu rx_rate_limiter tx_rate_limiter");
        check(data.at("iface_id").str() == id, "Interface ID mismatch");
        auto& tap = data.at("host_dev_name").str();
        check(!tap.empty() && tap.size() < 16 &&
              tap.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == string::npos,
              "Invalid TAP name");
        string mac;
        if (!data.get("guest_mac", {}).absent()) mac = mac_key(data.at("guest_mac").str());
        if (!data.get("mtu", {}).absent()) data.at("mtu").num(68,65535);
        vector<string> test;
        limits(test, data, "rx_rate_limiter"); limits(test, data, "tx_rate_limiter");
        for (auto& n : net.list) {
            if (n.at("iface_id").str() == id) continue;
            check(tap != n.at("host_dev_name").str(), "TAP already in use");
            if (!mac.empty() && !n.get("guest_mac", {}).absent())
                check(mac != mac_key(n.at("guest_mac").str()), "Duplicate MAC");
        }
        auto i = find(net, "iface_id", id);
        if (i == net.list.size()) net.list.push_back(data);
        else net.list[i] = data;
        if (!mmds.absent()) {
            auto& ids = mmds["network_interfaces"].list;
            ids.erase(std::remove_if(ids.begin(), ids.end(), [&](const J& v){return v.str()==id;}), ids.end());
            if (ids.empty()) mmds = {};
        }
    }
    void configure(const string& path, const J& data, uint64_t ram) {
        if (path.rfind("/drives/",0) == 0 || path.rfind("/pmem/",0) == 0 ||
            path.rfind("/network-interfaces/",0) == 0) {
            auto id = device_id(path.substr(path.find('/',1)+1));
            if (path[1] == 'n') network(id,data);
            else storage(path[1] == 'p',id,data);
        } else if (path == "/mmds/config") {
            data.fields("network_interfaces", "ipv4_address version imds_compat disable_host_get");
            auto& ids = data.at("network_interfaces");
            check(ids.kind == J::Array && !ids.list.empty(), "Specify guest interfaces");
            J active = J::array();
            for (auto& n : net.list)
                if (contains(ids,n.at("iface_id").str())) active.list.push_back(n.at("iface_id"));
            check(active.list.size() == ids.list.size(), "Expected unique configured interfaces");
            mmds = J::object({{"version","V1"}, {"ipv4_address","169.254.169.254"},
                              {"imds_compat",false}, {"disable_host_get",false}});
            mmds.update(data); mmds["network_interfaces"] = active;
            auto& v = mmds.at("version").str();
            check(v == "V1" || v == "V2", "Invalid MMDS version");
            metadata_ip(mmds.at("ipv4_address").str());
            mmds.at("imds_compat").flag(); mmds.at("disable_host_get").flag();
        } else if (path == "/entropy") {
            data.fields("", "rate_limiter");
            vector<string> test; limits(test,data,"rate_limiter");
            entropy = J::object({{"rate_limiter", data.get("rate_limiter",{})}});
        } else if (path == "/vsock") {
            data.fields("guest_cid uds_path", "vsock_id");
            data.at("guest_cid").num(3,0xfffffffe);
            data.get("vsock_id","").str();
            string file = absolute(filename(data.at("uds_path")));
            struct stat st{};
            check(file.size() < 104 && lstat(file.c_str(), &st) && errno == ENOENT, "Unavailable vsock path");
            vsock = data; vsock.members.erase("vsock_id");
        } else if (path == "/balloon") {
            data.fields("amount_mib deflate_on_oom", "stats_polling_interval_s free_page_hinting free_page_reporting");
            balloon = J::object({{"stats_polling_interval_s",0},{"free_page_hinting",false},{"free_page_reporting",false}});
            balloon.update(data);
            balloon.at("amount_mib").num(0,ram);
            balloon.at("stats_polling_interval_s").num(0,65535);
            for (auto k : {"deflate_on_oom","free_page_hinting","free_page_reporting"}) balloon.at(k).flag();
        } else if (path == "/hotplug/memory") {
            data.fields("total_size_mib", "block_size_mib slot_size_mib");
            auto size = data.at("total_size_mib").num(128,2048);
            auto block = data.get("block_size_mib",2).num(2,2048);
            auto slot = data.get("slot_size_mib",128).num(128,2048);
            check(!(block & (block-1)) && !(slot % 128) && !(slot % block) && !(size % slot),
                  "Invalid slot or block alignment");
            hotplug = J::object({{"total_size_mib",size}, {"block_size_mib",block}, {"slot_size_mib",slot}});
        } else throw std::runtime_error("Unknown device");
        check(count() <= 16, "Too many devices");
    }

    // Keep the same slot order on boot and restore, independent of JSON key ordering.
    string board(string& args, const J& metadata) const {
        string out;
        auto add = [&](const vector<string>& v) {
            if (!out.empty()) out += '\n';
            out += encode(v);
        };
        // Kernel options must precede any arguments forwarded to init.
        auto root_args = [&](string device, bool read_only) {
            auto end = (" " + args + " ").find(" -- ");
            string flags = "root=" + device + (read_only ? " ro" : " rw");
            if (end == string::npos) args += " " + flags;
            else args.insert(end, flags + " ");
        };
        for (const auto& d : drives.list) {
            vector<string> row{"disk", d.at("drive_id").str(), absolute(filename(d.at("path_on_host"))),
                               bit(d.at("is_read_only")), d.at("cache_type").str()=="Writeback" ? "1" : "0"};
            limits(row,d,"rate_limiter"); add(row);
            if (d.at("is_root_device").flag()) {
                root_args(d.at("partuuid").absent() ? "/dev/vda" : "PARTUUID=" + d.at("partuuid").str(),
                          d.at("is_read_only").flag());
            }
        }
        for (const auto& d : pmem.list) {
            add({"pmem",d.at("id").str(),absolute(filename(d.at("path_on_host"))),bit(d.at("read_only"))});
            if (d.at("root_device").flag()) root_args("/dev/pmem0",d.at("read_only").flag());
        }
        if (!entropy.absent()) {
            vector<string> row{"rng",""}; limits(row,entropy,"rate_limiter"); add(row);
        }
        if (!balloon.absent()) add({"balloon","",balloon.at("amount_mib").value,
            balloon.at("stats_polling_interval_s").value,bit(balloon.at("deflate_on_oom")),
            bit(balloon.at("free_page_hinting")),bit(balloon.at("free_page_reporting"))});
        if (!hotplug.absent()) add({"memory","",hotplug.at("total_size_mib").value,
            hotplug.at("block_size_mib").value,hotplug.at("slot_size_mib").value});
        if (!vsock.absent()) add({"vsock","",vsock.at("guest_cid").value,absolute(filename(vsock.at("uds_path")))});
        for (const auto& n : net.list) {
            string id = n.at("iface_id").str();
            vector<string> row{"net",id,n.at("host_dev_name").str(), n.get("guest_mac",{}).value,
                               n.get("mtu",{}).absent() ? "0" : n.at("mtu").value};
            limits(row,n,"rx_rate_limiter"); limits(row,n,"tx_rate_limiter");
            if (mmds.absent() || !contains(mmds.at("network_interfaces"),id))
                row.insert(row.end(), {"","0","0","{}"});
            else row.insert(row.end(), {mmds.at("ipv4_address").str(),mmds.at("version").str()=="V2" ? "1":"0",
                            bit(mmds.at("imds_compat")),metadata.dump()});
            add(row);
        }
        check(args.size() < 2048, "Kernel command line too long");
        return out;
    }

    J runtime(const string& method, const string& path, const J& data, Worker& w, uint64_t ram) {
        bool patch = method == "PATCH";
        check(patch || method == "GET", "Unsupported device operation");
        if (patch && (path.rfind("/drives/",0)==0 || path.rfind("/network-interfaces/",0)==0)) {
            bool disk = path[1]=='d';
            string key = disk ? "drive_id" : "iface_id";
            auto& list = disk ? drives : net;
            data.fields(key, disk ? "path_on_host rate_limiter" : "rx_rate_limiter tx_rate_limiter");
            auto id = device_id(path.substr(path.find('/',1)+1));
            auto i = find(list,key,id);
            check(i < list.list.size() && data.at(key).str() == id && data.members.size()>1, "Invalid update");
            auto cfg = list.list[i];
            vector<string> cmd{disk ? "disk" : "net",id};
            if (disk) {
                if (data.has("path_on_host")) {
                    cfg["path_on_host"] = data.at("path_on_host");
                    backing(cfg,false);
                    cmd.push_back(absolute(filename(cfg.at("path_on_host"))));
                } else cmd.push_back("");
            }
            auto apply = [&](const string& name) {
                if (data.has(name)) {
                    auto& change = data.at(name);
                    change.fields("", "ops bandwidth");
                    if (cfg[name].absent()) cfg[name] = J::object();
                    cfg[name].update(change);
                }
                limits(cmd,cfg,name);
            };
            if (disk) apply("rate_limiter");
            else { apply("rx_rate_limiter"); apply("tx_rate_limiter"); }
            w.device(cmd);
            list.list[i] = std::move(cfg);
            return {};
        }
        if (path == "/hotplug/memory" && !hotplug.absent()) {
            if (patch) {
                data.fields("requested_size_mib");
                auto n = data.at("requested_size_mib").num(0,hotplug.at("total_size_mib").num());
                check(n%hotplug.at("block_size_mib").num()==0, "Invalid memory alignment");
                w.device({"memory",to_string(n)});
                return {};
            }
            auto values = w.device({"hotplug"});
            check(values.size()==2, "Missing memory information");
            auto doc = hotplug;
            doc["plugged_size_mib"] = values[0]; doc["requested_size_mib"] = values[1];
            return doc;
        }
        check(!balloon.absent(), "Balloon is not configured");
        if (!patch && (path == "/balloon/statistics" || path == "/balloon/hinting/status")) {
            auto s = w.device({"stats"});
            check(s.size() == 21, "Invalid statistics");
            if (path == "/balloon/hinting/status") {
                check(balloon.at("free_page_hinting").flag(), "Hinting is disabled");
                J result = J::object({{"host_cmd",s[2]}});
                if (s[3] != 0xffffffff) result["guest_cmd"] = s[3];
                return result;
            }
            check(balloon.at("stats_polling_interval_s").num()!=0, "Statistics are disabled");
            J stats = J::object({{"target_pages",s[0]}, {"actual_pages",s[1]},
                                 {"target_mib",s[0]/256}, {"actual_mib",s[1]/256}});
            const char* keys[] = {"swap_in","swap_out","major_faults","minor_faults","free_memory","total_memory",
                "available_memory","disk_caches","hugetlb_allocations","hugetlb_failures","oom_kill","alloc_stall",
                "async_scan","direct_scan","async_reclaim","direct_reclaim"};
            for (int i = 0; i < 16; ++i) if (s[4] & (1u<<i)) stats[keys[i]] = s[i+5];
            return stats;
        }
        check(patch, "Unsupported read");
        if (path == "/balloon" || path == "/balloon/statistics") {
            bool resize = path == "/balloon";
            string key = resize ? "amount_mib" : "stats_polling_interval_s";
            data.fields(key);
            auto value = data.at(key).num(0,resize ? ram : 65535);
            w.device({resize ? "balloon" : "interval",to_string(value)});
            balloon[key] = value;
        } else if (path == "/balloon/hinting/start") {
            data.fields("", "acknowledge_on_stop");
            w.device({"start",bit(data.get("acknowledge_on_stop",true))});
        } else if (path == "/balloon/hinting/stop") {
            data.fields(""); w.device({"stop"});
        } else throw std::runtime_error("Unsupported update");
        return {};
    }
};
} // namespace api
