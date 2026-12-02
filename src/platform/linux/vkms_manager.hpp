#pragma once

#include "core/result.hpp"
#include "platform/interfaces.hpp"

#include <string>

namespace vmoni::linux_backend::vkms {

/// Checks whether Linux VKMS ConfigFS (/sys/kernel/config/vkms) is mounted and writable.
[[nodiscard]] PreflightCheck run_vkms_preflight();

/// Creates a real OS-level extended virtual monitor via /sys/kernel/config/vkms/<device_name>.
/// Works across all Linux DEs and WMs (GNOME, KDE, Hyprland, Sway, XFCE, i3, Wayland & X11).
/// Uses direct ConfigFS writes when permitted, or falls back to `pkexec` if available.
Result<std::string> create_vkms_device(const std::string &device_name);

/// Disables and removes a VKMS virtual monitor created by create_vkms_device().
Result<void> destroy_vkms_device(const std::string &device_name);

} // namespace vmoni::linux_backend::vkms
