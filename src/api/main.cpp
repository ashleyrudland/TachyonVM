// One single-threaded local control plane per VM. Only the worker executes
// guest code. Network clients and serial input share a bounded poll loop.
#include "instance.hpp"
#include "sandbox.hpp"
#include <sys/socket.h>
#include <sys/un.h>

namespace api {
void stop(int) { stopped = 1; }
void nonblocking(int fd) {
    syscheck(!fcntl(fd,F_SETFD,FD_CLOEXEC) && !fcntl(fd,F_SETFL,O_NONBLOCK), "socket flags");
}
string lower(string text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return text;
}
struct Listener {
    Fd fd;
    string path;
    struct stat owner{};
    void bind_to(const string& file) {
        sockaddr_un addr{};
        check(!file.empty() && file.size() < sizeof(addr.sun_path), "Invalid API socket path");
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path,file.c_str(),file.size()+1);
        fd.reset(socket(AF_UNIX,SOCK_STREAM,0));
        syscheck(fd.fd >= 0, "create Unix socket");
        nonblocking(fd.fd);
        syscheck(!bind(fd.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)), "bind API socket");
        syscheck(!lstat(file.c_str(),&owner), "stat API socket");
        path = file;
        syscheck(!listen(fd.fd,32), "listen");
    }
    ~Listener() {
        struct stat now{};
        if (!path.empty() && !lstat(path.c_str(),&now) && now.st_ino == owner.st_ino &&
            now.st_dev == owner.st_dev && S_ISSOCK(now.st_mode)) unlink(path.c_str());
    }
};

struct Client {
    int fd = -1;
    string input, output;
    bool closing = false;
    int64_t until = 0;
    void reset() {
        if (fd >= 0) close(fd);
        fd = -1; closing = false;
        input.clear(); output.clear();
    }
    ~Client() { reset(); }
    void respond(int code, const J& body) {
        string text = body.absent() ? "" : body.dump();
        const char* status = code==200 ? "200 OK" : code==204 ? "204 No Content" :
                             code==405 ? "405 Method Not Allowed" : code==413 ? "413 Payload Too Large" :
                             "400 Bad Request";
        output = "HTTP/1.1 " + string(status) + "\r\n";
        if (!text.empty()) output += "Content-Type: application/json\r\nContent-Length: " + to_string(text.size()) + "\r\n";
        if (closing) output += "Connection: close\r\n";
        output += "\r\n" + text;
    }
    void process(Instance& vm) {
        auto end = input.find("\r\n\r\n");
        if (end == string::npos && input.size() <= 16384) return;
        string method, path;
        int status = 400;
        J result;
        try {
            check(end != string::npos && end <= 16384, "Headers too large");
            size_t start = 0;
            auto line = [&]() {
                size_t next = input.find("\r\n", start);
                check(next <= end, "Invalid request");
                auto value = input.substr(start,next-start);
                start = next+2;
                for (unsigned char c : value) check((c>=32 && c<=126) || c=='\t', "Invalid header byte");
                return value;
            };
            string first = line();
            auto i = first.find(' '), j = first.rfind(' ');
            check(i > 0 && i < j && first.substr(j+1) == "HTTP/1.1", "Expected HTTP/1.1");
            method = first.substr(0,i); path = first.substr(i+1,j-i-1);
            check(path.size() && path[0]=='/' && path.find_first_of(" \t")==string::npos &&
                  path.find("//")==string::npos && method.find('\t')==string::npos, "Invalid request path");
            size_t length = 0;
            bool have_length = false;
            while (start <= end) {
                string header = line();
                auto colon = header.find(':');
                check(colon && colon != string::npos && header.find_first_of(" \t") >= colon, "Malformed header");
                string name = lower(header.substr(0,colon));
                auto begin = header.find_first_not_of(" \t",colon+1);
                auto val = begin==string::npos ? "" : header.substr(begin,header.find_last_not_of(" \t")-begin+1);
                check(name != "transfer-encoding", "Unsupported transfer encoding");
                if (name=="content-length") {
                    check(!have_length && !val.empty() && val.size() <= 10 &&
                          val.find_first_not_of("0123456789")==string::npos, "Invalid Content-Length");
                    have_length = true;
                    length = std::strtoull(val.c_str(),nullptr,10);
                    if (length > MaxBody) { status = 413; throw std::runtime_error("Request body too large"); }
                } else if (name=="connection" && lower(val)=="close") closing = true;
            }
            if (input.size() < end+4+length) return;
            string raw = input.substr(end+4,length);
            input.erase(0,end+4+length);
            try {
                J doc = J::object();
                if (method == "GET") check(!length, "Unexpected GET body");
                else if (length || method != "PATCH" ||
                         (path!="/balloon/hinting/start" && path!="/balloon/hinting/stop"))
                    doc = Parser{raw}.object();
                result = vm.request(method,path,doc);
                status = result.absent() ? 204 : 200;
            } catch (const Denied& error) {
                status = 405; result = J::object({{"fault_message",error.what()}});
            } catch (const std::exception& error) {
                result = J::object({{"fault_message",error.what()}});
            }
        } catch (const std::exception& error) {
            closing = true;
            result = J::object({{"fault_message",error.what()}});
        }
        vm.record(method,path,status);
        respond(status,result);
    }
    void ready(Instance& vm, short events) {
        if (fd<0) return;
        if (events & (POLLERR|POLLNVAL)) return reset();
        if (events & POLLIN) {
            char buf[8192];
            ssize_t n = read(fd,buf,sizeof(buf));
            if (n > 0) {
                input.append(buf,n);
                if (output.empty()) process(vm);
            } else if (!n || (errno!=EAGAIN && errno!=EINTR)) return reset();
        }
        if (!output.empty() && (events & (POLLOUT|POLLIN))) {
            auto n = write(fd,output.data(),output.size());
            if (n < 0) {
                if (errno!=EAGAIN && errno!=EINTR) reset();
                return;
            }
            output.erase(0,n);
            if (output.empty()) {
                if (closing) return reset();
                if (!input.empty()) process(vm);
            }
        }
        if ((events & POLLHUP) && !(events & POLLIN)) return reset();
        if (events) until = millis()+30000;
        else if (millis() > until) reset();
    }
};

void serve(Instance& vm, Listener& server) {
    constexpr int Max = 64;
    Client clients[Max];
    bool console = true;
    string pending;
    while (!stopped) {
        bool running = vm.worker && !vm.paused;
        bool retry = running && !pending.empty();
        pollfd fds[Max+3]{};
        fds[0] = {server.fd.fd,POLLIN,0};
        fds[1] = {console && running && !retry ? 0 : -1,POLLIN,0};
        Worker* observed = vm.worker ? vm.worker.get() : vm.standby.get();
        fds[2] = {observed ? observed->reply_fd.fd : -1,0,0};
        for (int i = 0; i < Max; ++i) {
            auto& c = clients[i];
            fds[i+3] = {c.fd,short(c.output.empty() ? POLLIN : POLLOUT),0};
        }
        auto n = poll(fds,Max+3,retry ? 1 : 1000);
        if (n < 0 && errno==EINTR) continue;
        syscheck(n >= 0,"poll");
        if (stopped || (vm.worker && fds[2].revents)) break;
        // A speculative worker can fail to open KVM. Reap it even if no
        // client ever connects, and let a later boot retry ordinary setup.
        if (fds[2].revents) vm.standby.reset();
        for (int i = 0; i < Max; ++i) clients[i].ready(vm,fds[i+3].revents);
        if (fds[0].revents & POLLIN) {
            int fd = accept(server.fd.fd,nullptr,nullptr);
            if (fd >= 0) {
                nonblocking(fd);
                for (auto& c : clients) if (c.fd < 0) {
                    c.fd = fd; c.until = millis()+30000; fd = -1;
                    break;
                }
                if (fd >= 0) close(fd);
            }
        }
        if (fds[1].revents) {
            char buf[Worker::SerialRead];
            auto count = read(0,buf,sizeof(buf));
            if (count > 0) pending.append(buf,count);
            else if (!count || errno!=EINTR) console = false;
        }
        while (!pending.empty() && vm.worker && !vm.paused) {
            if (pending.size() > 1) {
                auto accepted = vm.worker->serial_batch(pending);
                if (!accepted) break;
                pending.erase(0,accepted);
#ifdef __APPLE__
                // HVF interrupts the vCPU on each batch. Let Linux drain
                // the 16-byte UART before another kick, or a short suffix
                // can stall until the next millisecond poll timeout.
                if (!pending.empty()) usleep(100);
#endif
                continue;
            }
            if (!vm.worker->command(string("T")+pending.front())) break;
            pending.erase(0,1);
        }
        if (vm.worker && vm.worker->pid <= 0) break;
    }
}

int run(int argc, char** argv) {
    umask(0077);
    struct sigaction action{};
    sigemptyset(&action.sa_mask);
    action.sa_handler = stop;
    sigaction(SIGINT,&action,nullptr); sigaction(SIGTERM,&action,nullptr);
    std::signal(SIGPIPE,SIG_IGN);
    Instance vm;
    string binary = absolute(argv[0]);
    auto base = leaf(binary);
    const string name = "tachyonvm-api";
    string suffix = base.rfind(name+"-",0)==0 ? base.substr(name.size()) : "";
    executable = parent(binary) + "/tachyonvm-api-worker" + suffix;
    string sock = "/run/firecracker.socket", config, sandbox, metrics;
    bool sdk = false;
    J logger = J::object();
    for (int i=1; i<argc; ++i) {
        string key = argv[i];
        if (key == "--version") { std::printf("TachyonVM API %s\n",Version); return 0; }
        if (key == "--help") {
            std::puts("tachyonvm-api [--api-sock PATH] [--id NAME] [--config-file PATH | --sdk-boot] [--sandbox-dir PATH] [--log-path PATH] "
                      "[--level LEVEL] [--show-level] [--show-log-origin] [--metrics-path PATH]");
            return 0;
        }
        if (key == "--sdk-boot") { sdk = true; continue; }
        if (key == "--show-level") { logger["show_level"] = true; continue; }
        if (key == "--show-log-origin") { logger["show_log_origin"] = true; continue; }
        check(i+1 < argc,"Missing CLI option value");
        string value = argv[++i];
        if (key == "--api-sock") sock = value;
        else if (key == "--id") vm.id = value;
        else if (key == "--log-path") logger["log_path"] = value;
        else if (key == "--level") logger["level"] = value;
        else if (key == "--config-file") config = value;
        else if (key == "--metrics-path") metrics = value;
        else if (key == "--sandbox-dir") {
            check(!value.empty(),"Missing sandbox directory");
            sandbox = absolute(value);
        }
        else throw std::runtime_error("Unknown API option " + key);
    }
    if (!sandbox.empty()) confine(sandbox);
    if (!metrics.empty()) vm.configure("/metrics",J::object({{"metrics_path",metrics}}));
    if (!logger.members.empty()) vm.configure("/logger",logger);
    Listener listener;
    listener.bind_to(sock);
    if (sdk) {
        const auto json = std::getenv("TACHYON_SDK_BOOT");
        check(config.empty() && json && *json && std::strlen(json) <= MaxBody, "Expected SDK configuration");
        string payload(json);
        unsetenv("TACHYON_SDK_BOOT");
        vm.prepare();
        vm.boot_sdk(Parser{payload}.object());
    } else if (!config.empty()) vm.from_file(config);
    else vm.prepare();
    serve(vm,listener);
    return 0;
}
} // namespace api

int main(int argc, char** argv) try {
    return api::run(argc,argv);
} catch (const std::exception& error) {
    if (api::stopped) return 0;
    std::fprintf(stderr,"tachyonvm-api: %s\n",error.what());
    return 1;
}
