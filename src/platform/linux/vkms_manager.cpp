#include "platform/linux/vkms_manager.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace vmoni::linux_backend::vkms {

namespace {

constexpr const char *kVkmsConfigFsRoot = "/sys/kernel/config/vkms";
constexpr const char *kVkmsDaemonSocket = "/run/vmoni-vkmsd.sock";

Result<std::string> send_daemon_command(const std::string &cmd) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return Result<std::string>::err("socket() failed");
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, kVkmsDaemonSocket, sizeof(addr.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        const int e = errno;
        ::close(fd);
        return Result<std::string>::err(std::string("connect failed: ") + std::strerror(e));
    }
    const std::string line = cmd + "\n";
    if (::write(fd, line.data(), line.size()) < 0) {
        ::close(fd);
        return Result<std::string>::err("write to vmoni-vkmsd failed");
    }
    char buf[512] = {};
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) {
        return Result<std::string>::err("empty response from vmoni-vkmsd");
    }
    std::string resp(buf, static_cast<size_t>(n));
    while (!resp.empty() && (resp.back() == '\n' || resp.back() == '\r')) {
        resp.pop_back();
    }
    if (resp.rfind("OK", 0) == 0) {
        if (resp.size() > 3 && resp[2] == ' ') {
            return Result<std::string>::ok(resp.substr(3));
        }
        return Result<std::string>::ok("");
    }
    if (resp.rfind("ERR ", 0) == 0) {
        return Result<std::string>::err(resp.substr(4));
    }
    return Result<std::string>::err(resp);
}

bool write_text_file(const std::filesystem::path &path, const std::string &content, std::string &err) {
    std::ofstream f(path);
    if (!f.is_open()) {
        err = "Failed to open " + path.string() + ": " + std::strerror(errno);
        return false;
    }
    f << content;
    f.flush();
    if (!f.good()) {
        err = "Failed to write " + path.string() + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

std::string sanitize_vkms_name(const std::string &raw) {
    std::string out = "vmoni_";
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out;
}

bool has_pkexec() { return ::access("/run/wrappers/bin/pkexec", X_OK) == 0 || ::access("/usr/bin/pkexec", X_OK) == 0; }

bool has_sudo() { return ::access("/run/wrappers/bin/sudo", X_OK) == 0 || ::access("/usr/bin/sudo", X_OK) == 0; }

int run_shell_privileged(const std::string &script) {
    auto exec_helper = [&](const char *bin) -> int {
        pid_t pid = ::fork();
        if (pid < 0) {
            return -1;
        }
        if (pid == 0) {
            ::execl(bin, bin, "/bin/sh", "-c", script.c_str(), static_cast<char *>(nullptr));
            _exit(127);
        }
        int status = 0;
        if (::waitpid(pid, &status, 0) < 0) {
            return -1;
        }
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    };

    if (has_pkexec()) {
        const char *pkexec_bin =
            (::access("/run/wrappers/bin/pkexec", X_OK) == 0) ? "/run/wrappers/bin/pkexec" : "/usr/bin/pkexec";
        const int rc = exec_helper(pkexec_bin);
        if (rc == 0) {
            return 0;
        }
    }
    if (has_sudo()) {
        const char *sudo_bin =
            (::access("/run/wrappers/bin/sudo", X_OK) == 0) ? "/run/wrappers/bin/sudo" : "/usr/bin/sudo";
        return exec_helper(sudo_bin);
    }
    return -1;
}

Result<std::string> create_vkms_direct(const std::string &safe_name) {
    namespace fs = std::filesystem;
    const fs::path dev = fs::path(kVkmsConfigFsRoot) / safe_name;
    std::error_code ec;

    if (!fs::create_directory(dev, ec) && ec) {
        return Result<std::string>::err("mkdir " + dev.string() + " failed: " + ec.message());
    }

    auto rollback = [&]() {
        std::string ignored;
        write_text_file(dev / "enabled", "0\n", ignored);
        std::error_code rec;
        fs::remove(dev / "connectors/connector0/possible_encoders/encoder0", rec);
        fs::remove(dev / "encoders/encoder0/possible_crtcs/crtc0", rec);
        fs::remove(dev / "planes/plane0/possible_crtcs/crtc0", rec);
        fs::remove(dev / "connectors/connector0", rec);
        fs::remove(dev / "encoders/encoder0", rec);
        fs::remove(dev / "crtcs/crtc0", rec);
        fs::remove(dev / "planes/plane0", rec);
        fs::remove(dev, rec);
    };

    const fs::path plane0 = dev / "planes" / "plane0";
    const fs::path crtc0 = dev / "crtcs" / "crtc0";
    const fs::path enc0 = dev / "encoders" / "encoder0";
    const fs::path conn0 = dev / "connectors" / "connector0";

    if (!fs::create_directory(plane0, ec) && ec) {
        rollback();
        return Result<std::string>::err("Failed to create VKMS plane0: " + ec.message());
    }
    if (!fs::create_directory(crtc0, ec) && ec) {
        rollback();
        return Result<std::string>::err("Failed to create VKMS crtc0: " + ec.message());
    }
    if (!fs::create_directory(enc0, ec) && ec) {
        rollback();
        return Result<std::string>::err("Failed to create VKMS encoder0: " + ec.message());
    }
    if (!fs::create_directory(conn0, ec) && ec) {
        rollback();
        return Result<std::string>::err("Failed to create VKMS connector0: " + ec.message());
    }

    std::string io_err;
    // plane type 1 = DRM_PLANE_TYPE_PRIMARY
    if (!write_text_file(plane0 / "type", "1\n", io_err)) {
        rollback();
        return Result<std::string>::err(io_err);
    }
    // connector status 1 = connector_status_connected
    if (!write_text_file(conn0 / "status", "1\n", io_err)) {
        rollback();
        return Result<std::string>::err(io_err);
    }

    fs::create_symlink(crtc0, plane0 / "possible_crtcs" / "crtc0", ec);
    if (ec) {
        rollback();
        return Result<std::string>::err("Failed to link plane0->crtc0: " + ec.message());
    }
    fs::create_symlink(crtc0, enc0 / "possible_crtcs" / "crtc0", ec);
    if (ec) {
        rollback();
        return Result<std::string>::err("Failed to link encoder0->crtc0: " + ec.message());
    }
    fs::create_symlink(enc0, conn0 / "possible_encoders" / "encoder0", ec);
    if (ec) {
        rollback();
        return Result<std::string>::err("Failed to link connector0->encoder0: " + ec.message());
    }

    if (!write_text_file(dev / "enabled", "1\n", io_err)) {
        rollback();
        return Result<std::string>::err("Failed to enable VKMS display: " + io_err);
    }

    return Result<std::string>::ok(dev.string());
}

Result<void> destroy_vkms_direct(const std::string &safe_name) {
    namespace fs = std::filesystem;
    const fs::path dev = fs::path(kVkmsConfigFsRoot) / safe_name;
    std::error_code ec;
    if (!fs::exists(dev, ec)) {
        return Result<void>::ok();
    }

    std::string ignored;
    write_text_file(dev / "enabled", "0\n", ignored);
    fs::remove(dev / "connectors/connector0/possible_encoders/encoder0", ec);
    fs::remove(dev / "encoders/encoder0/possible_crtcs/crtc0", ec);
    fs::remove(dev / "planes/plane0/possible_crtcs/crtc0", ec);
    fs::remove(dev / "connectors/connector0", ec);
    fs::remove(dev / "encoders/encoder0", ec);
    fs::remove(dev / "crtcs/crtc0", ec);
    fs::remove(dev / "planes/plane0", ec);
    fs::remove(dev, ec);
    if (ec) {
        return Result<void>::err("Failed to remove VKMS device " + dev.string() + ": " + ec.message());
    }
    return Result<void>::ok();
}

} // namespace

PreflightCheck run_vkms_preflight() {
    PreflightCheck chk;
    chk.name = "OS Extended Monitor (VKMS ConfigFS)";
    chk.required = false;

    if (auto ping = send_daemon_command("PING"); ping.is_ok()) {
        chk.passed = true;
        chk.message = "vmoni-vkmsd active at /run/vmoni-vkmsd.sock (zero-sudo & NoNewPrivs-safe 3rd monitor ready)";
        return chk;
    }

    std::error_code ec;
    const bool exists = std::filesystem::exists(kVkmsConfigFsRoot, ec);
    if (exists && ::geteuid() == 0) {
        chk.passed = true;
        chk.message = "VKMS ConfigFS ready at /sys/kernel/config/vkms (running as root)";
    } else if (exists) {
        chk.passed = false;
        chk.message = "VKMS loaded, but vmoni-vkmsd daemon is not running (needed under NoNewPrivs/non-root).";
        chk.action_hint =
            "Start daemon once: `sudo vmoni-vkmsd` (or enable `services.v-moni.enable = true;` on NixOS).";
    } else {
        chk.passed = false;
        chk.message = "VKMS kernel module not loaded (required only for OS Extended 3rd Monitor mode).";
        chk.action_hint = "NixOS: enable `services.v-moni.enable = true;` (via v-moni flake nixosModules.default) "
                          "or run `sudo modprobe vkms && sudo vmoni-vkmsd`.";
    }
    return chk;
}

Result<std::string> create_vkms_device(const std::string &device_name) {
    const std::string safe_name = sanitize_vkms_name(device_name);

    // 1. Preferred: local root daemon over Unix socket (works even with NoNewPrivs=1, zero password!)
    if (::access(kVkmsDaemonSocket, R_OK | W_OK) == 0) {
        return send_daemon_command("CREATE " + safe_name);
    }

    // 2. Direct ConfigFS writes if already running as root
    if (::geteuid() == 0) {
        std::error_code ec;
        if (std::filesystem::exists(kVkmsConfigFsRoot, ec)) {
            return create_vkms_direct(safe_name);
        }
    }

    // 3. Fallback to pkexec/sudo
    if (!has_pkexec() && !has_sudo()) {
        return Result<std::string>::err(
            "Start `sudo vmoni-vkmsd` (or enable `services.v-moni.enable = true;` on NixOS) "
            "to create OS Extended 3rd Monitors.");
    }

    std::ostringstream sh;
    sh << "set -e; "
       << "modprobe vkms 2>/dev/null || true; "
       << "mountpoint -q /sys/kernel/config || mount -t configfs none /sys/kernel/config; "
       << "D=/sys/kernel/config/vkms/" << safe_name << "; "
       << "mkdir -p \"$D/planes/plane0\" \"$D/crtcs/crtc0\" \"$D/encoders/encoder0\" \"$D/connectors/connector0\"; "
       << "echo 1 > \"$D/planes/plane0/type\"; "
       << "echo 1 > \"$D/connectors/connector0/status\"; "
       << "ln -sf \"$D/crtcs/crtc0\" \"$D/planes/plane0/possible_crtcs/crtc0\"; "
       << "ln -sf \"$D/crtcs/crtc0\" \"$D/encoders/encoder0/possible_crtcs/crtc0\"; "
       << "ln -sf \"$D/encoders/encoder0\" \"$D/connectors/connector0/possible_encoders/encoder0\"; "
       << "echo 1 > \"$D/enabled\"";

    if (run_shell_privileged(sh.str()) != 0) {
        return Result<std::string>::err(
            "Privileged VKMS creation failed (NoNewPrivs blocks pkexec/sudo). "
            "Run `sudo vmoni-vkmsd` in a system terminal or enable `services.v-moni.enable = true;` on NixOS.");
    }
    return Result<std::string>::ok(std::string(kVkmsConfigFsRoot) + "/" + safe_name);
}

Result<void> destroy_vkms_device(const std::string &device_name) {
    const std::string safe_name = sanitize_vkms_name(device_name);

    if (::access(kVkmsDaemonSocket, R_OK | W_OK) == 0) {
        auto r = send_daemon_command("DESTROY " + safe_name);
        return r.is_ok() ? Result<void>::ok() : Result<void>::err(r.error());
    }

    std::error_code ec;
    const std::filesystem::path dev = std::filesystem::path(kVkmsConfigFsRoot) / safe_name;
    if (!std::filesystem::exists(dev, ec)) {
        return Result<void>::ok();
    }

    if (::geteuid() == 0) {
        return destroy_vkms_direct(safe_name);
    }

    if (!has_pkexec() && !has_sudo()) {
        return Result<void>::err("Cannot remove VKMS device without permission: " + dev.string());
    }

    std::ostringstream sh;
    sh << "D=/sys/kernel/config/vkms/" << safe_name << "; "
       << "if [ -d \"$D\" ]; then "
       << "echo 0 > \"$D/enabled\" 2>/dev/null || true; "
       << "rm -f \"$D/connectors/connector0/possible_encoders/encoder0\" "
       << "\"$D/encoders/encoder0/possible_crtcs/crtc0\" "
       << "\"$D/planes/plane0/possible_crtcs/crtc0\" 2>/dev/null || true; "
       << "rmdir \"$D/connectors/connector0\" \"$D/encoders/encoder0\" "
       << "\"$D/crtcs/crtc0\" \"$D/planes/plane0\" \"$D\" 2>/dev/null || true; "
       << "fi";

    if (run_shell_privileged(sh.str()) != 0) {
        return Result<void>::err("Privileged VKMS teardown failed for " + dev.string());
    }
    return Result<void>::ok();
}

} // namespace vmoni::linux_backend::vkms
