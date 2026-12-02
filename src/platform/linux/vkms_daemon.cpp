#include <cerrno>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <grp.h>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

constexpr const char *kSocketPath = "/run/vmoni-vkmsd.sock";
constexpr const char *kVkmsRoot = "/sys/kernel/config/vkms";

volatile std::sig_atomic_t g_stop = 0;

void handle_signal(int) { g_stop = 1; }

bool is_safe_name(const std::string &s) {
    if (s.empty() || s.size() > 64) {
        return false;
    }
    for (unsigned char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool write_text(const std::filesystem::path &p, const std::string &content, std::string &err) {
    std::ofstream f(p);
    if (!f.is_open()) {
        err = "open " + p.string() + " failed: " + std::strerror(errno);
        return false;
    }
    f << content;
    f.flush();
    if (!f.good()) {
        err = "write " + p.string() + " failed: " + std::strerror(errno);
        return false;
    }
    return true;
}

std::string handle_destroy(const std::string &name) {
    namespace fs = std::filesystem;
    if (!is_safe_name(name)) {
        return "ERR invalid device name\n";
    }
    const fs::path dev = fs::path(kVkmsRoot) / name;
    std::error_code ec;
    if (!fs::exists(dev, ec)) {
        return "OK\n";
    }
    std::string ignored;
    write_text(dev / "enabled", "0\n", ignored);
    fs::remove(dev / "connectors/connector0/possible_encoders/encoder0", ec);
    fs::remove(dev / "encoders/encoder0/possible_crtcs/crtc0", ec);
    fs::remove(dev / "planes/plane0/possible_crtcs/crtc0", ec);
    fs::remove(dev / "connectors/connector0", ec);
    fs::remove(dev / "encoders/encoder0", ec);
    fs::remove(dev / "crtcs/crtc0", ec);
    fs::remove(dev / "planes/plane0", ec);
    fs::remove(dev, ec);
    if (ec) {
        return "ERR " + ec.message() + "\n";
    }
    return "OK\n";
}

std::string handle_create(const std::string &name) {
    namespace fs = std::filesystem;
    if (!is_safe_name(name)) {
        return "ERR invalid device name\n";
    }
    std::error_code ec;
    if (!fs::exists(kVkmsRoot, ec)) {
        return "ERR /sys/kernel/config/vkms not found (load vkms kernel module first)\n";
    }

    const fs::path dev = fs::path(kVkmsRoot) / name;
    if (fs::exists(dev, ec)) {
        (void)handle_destroy(name);
    }

    if (!fs::create_directory(dev, ec) && ec) {
        return "ERR mkdir " + dev.string() + " failed: " + ec.message() + "\n";
    }

    const fs::path plane0 = dev / "planes" / "plane0";
    const fs::path crtc0 = dev / "crtcs" / "crtc0";
    const fs::path enc0 = dev / "encoders" / "encoder0";
    const fs::path conn0 = dev / "connectors" / "connector0";

    if ((!fs::create_directory(plane0, ec) && ec) || (!fs::create_directory(crtc0, ec) && ec) ||
        (!fs::create_directory(enc0, ec) && ec) || (!fs::create_directory(conn0, ec) && ec)) {
        (void)handle_destroy(name);
        return "ERR failed to create VKMS sub-objects: " + ec.message() + "\n";
    }

    std::string io_err;
    if (!write_text(plane0 / "type", "1\n", io_err) || !write_text(conn0 / "status", "1\n", io_err)) {
        (void)handle_destroy(name);
        return "ERR " + io_err + "\n";
    }

    fs::create_symlink(crtc0, plane0 / "possible_crtcs" / "crtc0", ec);
    if (!ec) {
        fs::create_symlink(crtc0, enc0 / "possible_crtcs" / "crtc0", ec);
    }
    if (!ec) {
        fs::create_symlink(enc0, conn0 / "possible_encoders" / "encoder0", ec);
    }
    if (ec) {
        (void)handle_destroy(name);
        return "ERR symlink failed: " + ec.message() + "\n";
    }

    if (!write_text(dev / "enabled", "1\n", io_err)) {
        (void)handle_destroy(name);
        return "ERR " + io_err + "\n";
    }

    return "OK " + dev.string() + "\n";
}

} // namespace

int main(int argc, char **argv) {
    std::string group_name = "users";
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--group") {
            group_name = argv[i + 1];
        }
    }

    if (::geteuid() != 0) {
        std::cerr << "vmoni-vkmsd must run as root (e.g. `sudo vmoni-vkmsd` or systemd service)\n";
        return 1;
    }

    struct sigaction sa{};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // No SA_RESTART so Ctrl+C interrupts immediately
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);

    ::unlink(kSocketPath);
    const int srv = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        std::cerr << "socket() failed: " << std::strerror(errno) << "\n";
        return 1;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, kSocketPath, sizeof(addr.sun_path) - 1);
    if (::bind(srv, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        std::cerr << "bind(" << kSocketPath << ") failed: " << std::strerror(errno) << "\n";
        ::close(srv);
        return 1;
    }

    if (struct group *grp = ::getgrnam(group_name.c_str()); grp != nullptr) {
        [[maybe_unused]] int r = ::chown(kSocketPath, 0, grp->gr_gid);
        ::chmod(kSocketPath, 0660);
    } else {
        ::chmod(kSocketPath, 0666);
    }

    if (::listen(srv, 16) != 0) {
        std::cerr << "listen() failed: " << std::strerror(errno) << "\n";
        ::close(srv);
        ::unlink(kSocketPath);
        return 1;
    }

    std::cout << "vmoni-vkmsd listening on " << kSocketPath << " (group=" << group_name << ")\n" << std::flush;

    while (!g_stop) {
        struct pollfd pfd{};
        pfd.fd = srv;
        pfd.events = POLLIN;
        const int prc = ::poll(&pfd, 1, 250);
        if (prc <= 0) {
            continue;
        }
        const int client = ::accept(srv, nullptr, nullptr);
        if (client < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        char buf[256] = {};
        const ssize_t n = ::read(client, buf, sizeof(buf) - 1);
        std::string reply = "ERR empty command\n";
        if (n > 0) {
            std::string cmd(buf, static_cast<size_t>(n));
            while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r')) {
                cmd.pop_back();
            }
            if (cmd == "PING") {
                reply = "OK PONG\n";
            } else if (cmd.rfind("CREATE ", 0) == 0) {
                reply = handle_create(cmd.substr(7));
            } else if (cmd.rfind("DESTROY ", 0) == 0) {
                reply = handle_destroy(cmd.substr(8));
            } else {
                reply = "ERR unknown command\n";
            }
        }
        [[maybe_unused]] ssize_t w = ::write(client, reply.data(), reply.size());
        ::close(client);
    }

    ::close(srv);
    ::unlink(kSocketPath);
    return 0;
}
