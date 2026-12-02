#include "platform/linux/vkms_manager.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace vmoni::linux_backend::vkms {

namespace {

constexpr const char *kVkmsConfigFsRoot = "/sys/kernel/config/vkms";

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

    std::error_code ec;
    const bool exists = std::filesystem::exists(kVkmsConfigFsRoot, ec);
    if (exists && ::access(kVkmsConfigFsRoot, W_OK | X_OK) == 0) {
        chk.passed = true;
        chk.message = "VKMS ConfigFS ready at /sys/kernel/config/vkms (zero-sudo 3rd monitor enabled)";
    } else if (exists) {
        chk.passed = has_pkexec();
        chk.message = "VKMS loaded at /sys/kernel/config/vkms (requires root/video-group permission)";
        chk.action_hint = "NixOS: enable `services.v-moni.enable = true;` from flake nixosModules.default, "
                          "or allow video-group write access to /sys/kernel/config/vkms.";
    } else {
        chk.passed = false;
        chk.message = "VKMS kernel module not loaded (required only for OS Extended 3rd Monitor mode).";
        chk.action_hint = "NixOS: add `services.v-moni.enable = true;` (via v-moni flake nixosModules.default) or "
                          "`boot.kernelModules = [ \"vkms\" ];`. Other Linux: `sudo modprobe vkms`.";
    }
    return chk;
}

Result<std::string> create_vkms_device(const std::string &device_name) {
    const std::string safe_name = sanitize_vkms_name(device_name);

    // Kernel ConfigFS creates default subdirs (planes/, crtcs/, encoders/, connectors/)
    // owned by root:root (0755), so direct writes only work when effective UID is root.
    if (::geteuid() == 0) {
        std::error_code ec;
        if (std::filesystem::exists(kVkmsConfigFsRoot, ec)) {
            return create_vkms_direct(safe_name);
        }
    }

    if (!has_pkexec() && !has_sudo()) {
        return Result<std::string>::err(
            "Creating VKMS ConfigFS sub-objects requires root privileges (pkexec/sudo not found).");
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
        return Result<std::string>::err("Privileged VKMS creation failed. Run `nix run` from a normal system terminal "
                                        "(not a no_new_privs/sandboxed terminal) so pkexec/sudo can elevate.");
    }
    return Result<std::string>::ok(std::string(kVkmsConfigFsRoot) + "/" + safe_name);
}

Result<void> destroy_vkms_device(const std::string &device_name) {
    const std::string safe_name = sanitize_vkms_name(device_name);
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
