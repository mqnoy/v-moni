#ifdef _WIN32

#include "platform/windows/windows_backend.hpp"

#include <devguid.h>
#include <setupapi.h>
#include <winioctl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <sstream>
#include <utility>

namespace vmoni::win32 {

namespace {

// Known open-source IddCx Virtual Display Driver endpoints (SudoVDA / Virtual-Display-Driver / MttVDD).
constexpr std::array<const wchar_t *, 3> kVddPipePaths = {
    L"\\\\.\\pipe\\vmoni_vdd",
    L"\\\\.\\pipe\\SudoVDA",
    L"\\\\.\\pipe\\MttVDD",
};

constexpr const wchar_t *kMttVddPipePath = L"\\\\.\\pipe\\MTTVirtualDisplayPipe";

constexpr std::array<const wchar_t *, 3> kVddDevicePaths = {
    L"\\\\.\\SudoVDA",
    L"\\\\.\\MttVDD",
    L"\\\\.\\IddSampleDriver",
};

// Parsec Virtual Display Driver (ParsecVDD) device interface GUID and IOCTLs.
// {00b41627-04c4-429e-a26e-0265cf50c8fa}
constexpr GUID kGuidParsecVddInterface = {
    0x00b41627, 0x04c4, 0x429e, {0xa2, 0x6e, 0x02, 0x65, 0xcf, 0x50, 0xc8, 0xfa}};
constexpr DWORD kIoctlParsecVddAdd = 0x0022e004u;
constexpr DWORD kIoctlParsecVddRemove = 0x0022e008u;
constexpr DWORD kIoctlParsecVddUpdate = 0x0022a00cu;

// Conventional custom IOCTL codes for IddCx VDD drivers.
constexpr DWORD kIoctlVddAddMonitor = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS);
constexpr DWORD kIoctlVddRemoveMonitor = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS);
constexpr DWORD kIoctlVddUpdateMode = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS);
constexpr DWORD kIoctlVddHeartbeat = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS);

struct VddMonitorIoctlPayload {
    uint32_t slot;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
    uint32_t scale_percent;
};

std::wstring utf8_to_wide(const std::string &str) {
    if (str.empty()) {
        return {};
    }
    const int size_needed = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), nullptr, 0);
    if (size_needed <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(size_needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), result.data(), size_needed);
    return result;
}

std::string wide_to_utf8(const std::wstring &wstr) {
    if (wstr.empty()) {
        return {};
    }
    const int size_needed =
        WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (size_needed <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(size_needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), result.data(), size_needed, nullptr,
                        nullptr);
    return result;
}

std::wstring quote_win32_arg(const std::wstring &arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring quoted = L"\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(*it);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

std::string format_win32_error(DWORD error_code) {
    LPWSTR buffer = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        error_code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string message = "Win32 error " + std::to_string(error_code);
    if (len > 0 && buffer != nullptr) {
        std::wstring wmsg(buffer, len);
        while (!wmsg.empty() && (wmsg.back() == L'\r' || wmsg.back() == L'\n')) {
            wmsg.pop_back();
        }
        message += ": " + wide_to_utf8(wmsg);
    }
    if (buffer != nullptr) {
        LocalFree(buffer);
    }
    return message;
}

struct CachedCursorBitmap {
    HCURSOR hcursor = nullptr;
    uint32_t width = 32;
    uint32_t height = 32;
    int32_t hotspot_x = 0;
    int32_t hotspot_y = 0;
    std::vector<uint8_t> pixels;
};

void extract_cursor_bitmap(HCURSOR hcursor, CachedCursorBitmap &cache) {
    if (hcursor == nullptr) {
        return;
    }
    if (cache.hcursor == hcursor && !cache.pixels.empty()) {
        return;
    }

    constexpr int kSize = 32;
    int hx = 0;
    int hy = 0;
    ICONINFO ii{};
    if (GetIconInfo(hcursor, &ii)) {
        hx = static_cast<int>(ii.xHotspot);
        hy = static_cast<int>(ii.yHotspot);
        if (ii.hbmMask != nullptr) {
            DeleteObject(ii.hbmMask);
        }
        if (ii.hbmColor != nullptr) {
            DeleteObject(ii.hbmColor);
        }
    }

    HDC screen_dc = GetDC(nullptr);
    HDC dc_blk = CreateCompatibleDC(screen_dc);
    HDC dc_wht = CreateCompatibleDC(screen_dc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kSize;
    bmi.bmiHeader.biHeight = -kSize;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits_blk = nullptr;
    void *bits_wht = nullptr;
    HBITMAP bmp_blk = CreateDIBSection(dc_blk, &bmi, DIB_RGB_COLORS, &bits_blk, nullptr, 0);
    HBITMAP bmp_wht = CreateDIBSection(dc_wht, &bmi, DIB_RGB_COLORS, &bits_wht, nullptr, 0);

    std::vector<uint8_t> out(static_cast<size_t>(kSize) * kSize * 4u, 0);
    if (bmp_blk != nullptr && bmp_wht != nullptr && bits_blk != nullptr && bits_wht != nullptr) {
        HGDIOBJ old_blk = SelectObject(dc_blk, bmp_blk);
        HGDIOBJ old_wht = SelectObject(dc_wht, bmp_wht);

        auto *p_blk = static_cast<uint32_t *>(bits_blk);
        auto *p_wht = static_cast<uint32_t *>(bits_wht);
        std::fill_n(p_blk, static_cast<size_t>(kSize) * kSize, 0x00000000u);
        std::fill_n(p_wht, static_cast<size_t>(kSize) * kSize, 0x00FFFFFFu);

        (void)DrawIconEx(dc_blk, 0, 0, hcursor, kSize, kSize, 0, nullptr, DI_NORMAL);
        (void)DrawIconEx(dc_wht, 0, 0, hcursor, kSize, kSize, 0, nullptr, DI_NORMAL);

        const auto *b_bytes = static_cast<const uint8_t *>(bits_blk);
        const auto *w_bytes = static_cast<const uint8_t *>(bits_wht);
        for (int i = 0; i < kSize * kSize; ++i) {
            const int off = i * 4;
            const uint8_t bb = b_bytes[off + 0];
            const uint8_t bg = b_bytes[off + 1];
            const uint8_t br = b_bytes[off + 2];
            const uint8_t ba = b_bytes[off + 3];

            const uint8_t wb = w_bytes[off + 0];
            const uint8_t wg = w_bytes[off + 1];
            const uint8_t wr = w_bytes[off + 2];

            if (ba != 0) {
                out[static_cast<size_t>(off) + 0] = bb;
                out[static_cast<size_t>(off) + 1] = bg;
                out[static_cast<size_t>(off) + 2] = br;
                out[static_cast<size_t>(off) + 3] = ba;
            } else {
                // Reconstruct alpha from black vs white background difference for legacy monochrome/XOR cursors.
                const int diff_b = 255 - (static_cast<int>(wb) - static_cast<int>(bb));
                const int diff_g = 255 - (static_cast<int>(wg) - static_cast<int>(bg));
                const int diff_r = 255 - (static_cast<int>(wr) - static_cast<int>(br));
                const int alpha = std::clamp((diff_b + diff_g + diff_r) / 3, 0, 255);
                out[static_cast<size_t>(off) + 0] = bb;
                out[static_cast<size_t>(off) + 1] = bg;
                out[static_cast<size_t>(off) + 2] = br;
                out[static_cast<size_t>(off) + 3] = static_cast<uint8_t>(alpha);
            }
        }

        SelectObject(dc_blk, old_blk);
        SelectObject(dc_wht, old_wht);
    }

    if (bmp_blk != nullptr) {
        DeleteObject(bmp_blk);
    }
    if (bmp_wht != nullptr) {
        DeleteObject(bmp_wht);
    }
    if (dc_blk != nullptr) {
        DeleteDC(dc_blk);
    }
    if (dc_wht != nullptr) {
        DeleteDC(dc_wht);
    }
    if (screen_dc != nullptr) {
        ReleaseDC(nullptr, screen_dc);
    }

    cache.hcursor = hcursor;
    cache.width = kSize;
    cache.height = kSize;
    cache.hotspot_x = hx;
    cache.hotspot_y = hy;
    cache.pixels = std::move(out);
}

void populate_cursor_overlay(const WindowsSharedState &state, const DisplayId &id, const RECT &bounds,
                             CursorOverlay &out_cursor, CachedCursorBitmap &cache) {
    bool visible = false;
    int32_t cx = 0;
    int32_t cy = 0;
    HCURSOR active_hcursor = nullptr;

    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) != 0 && PtInRect(&bounds, ci.ptScreenPos)) {
        visible = true;
        cx = static_cast<int32_t>(ci.ptScreenPos.x - bounds.left);
        cy = static_cast<int32_t>(ci.ptScreenPos.y - bounds.top);
        active_hcursor = ci.hCursor;
    } else if (const auto virt = state.get_virtual_cursor(id); virt.has_value()) {
        visible = true;
        cx = virt->x;
        cy = virt->y;
        active_hcursor = (ci.hCursor != nullptr) ? ci.hCursor : LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    }

    if (!visible) {
        out_cursor.visible = false;
        out_cursor.bitmap_updated = false;
        return;
    }

    const HCURSOR prev_hcursor = cache.hcursor;
    if (active_hcursor == nullptr) {
        active_hcursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    }
    extract_cursor_bitmap(active_hcursor, cache);

    out_cursor.visible = true;
    out_cursor.x = cx;
    out_cursor.y = cy;
    out_cursor.hotspot_x = cache.hotspot_x;
    out_cursor.hotspot_y = cache.hotspot_y;
    out_cursor.width = cache.width;
    out_cursor.height = cache.height;
    out_cursor.is_bgra = true;
    out_cursor.bitmap_updated = (cache.hcursor != prev_hcursor) || out_cursor.pixels.empty();
    if (out_cursor.bitmap_updated) {
        out_cursor.pixels = cache.pixels;
    }
}

int64_t steady_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct EnumMonitorSearch {
    std::wstring target_device;
    HMONITOR found_monitor = nullptr;
    RECT found_bounds{0, 0, 0, 0};
    bool found = false;
};

BOOL CALLBACK enum_monitor_by_name_proc(HMONITOR hmon, HDC /*hdc*/, LPRECT /*rect*/, LPARAM lparam) {
    auto *search = reinterpret_cast<EnumMonitorSearch *>(lparam);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hmon, &mi)) {
        if (search->target_device.empty() || search->target_device == mi.szDevice) {
            search->found_monitor = hmon;
            search->found_bounds = mi.rcMonitor;
            search->found = true;
            return FALSE;
        }
    }
    return TRUE;
}

std::vector<std::wstring> enumerate_active_display_devices() {
    std::vector<std::wstring> devices;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0) {
            devices.emplace_back(dd.DeviceName);
        }
        std::memset(&dd, 0, sizeof(dd));
        dd.cb = sizeof(dd);
    }
    return devices;
}

std::optional<std::wstring> find_primary_display_device() {
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if ((dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0) {
            return std::wstring(dd.DeviceName);
        }
        std::memset(&dd, 0, sizeof(dd));
        dd.cb = sizeof(dd);
    }
    return std::nullopt;
}

bool contains_case_insensitive(const std::wstring &haystack, const std::wstring &needle) {
    if (needle.empty()) {
        return true;
    }
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                          [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
    return it != haystack.end();
}

bool is_known_vdd_adapter_name(const std::wstring &desc) {
    return contains_case_insensitive(desc, L"Virtual Display") || contains_case_insensitive(desc, L"SudoVDA") ||
           contains_case_insensitive(desc, L"IddSample") || contains_case_insensitive(desc, L"MttVDD") ||
           contains_case_insensitive(desc, L"Indirect Display") || contains_case_insensitive(desc, L"Parsec Virtual") ||
           contains_case_insensitive(desc, L"VirtualDrivers");
}

std::wstring query_device_registry_property(HDEVINFO dev_info, SP_DEVINFO_DATA *dev_data, DWORD prop) {
    DWORD reg_type = 0;
    DWORD required_bytes = 0;
    SetupDiGetDeviceRegistryPropertyW(dev_info, dev_data, prop, &reg_type, nullptr, 0, &required_bytes);
    if (required_bytes == 0 || (reg_type != REG_SZ && reg_type != REG_MULTI_SZ)) {
        return {};
    }
    std::wstring buf(required_bytes / sizeof(wchar_t) + 1, L'\0');
    if (!SetupDiGetDeviceRegistryPropertyW(dev_info, dev_data, prop, &reg_type, reinterpret_cast<PBYTE>(buf.data()),
                                           required_bytes, nullptr)) {
        return {};
    }
    const size_t nul = buf.find(L'\0');
    if (nul != std::wstring::npos) {
        buf.resize(nul);
    }
    return buf;
}

} // namespace

// ============================================================================
// WindowsSharedState
// ============================================================================

bool WindowsSharedState::refresh_monitor_bounds_locked(WindowsMonitorRecord &rec) {
    EnumMonitorSearch search;
    search.target_device = rec.device_name;
    EnumDisplayMonitors(nullptr, nullptr, enum_monitor_by_name_proc, reinterpret_cast<LPARAM>(&search));
    if (search.found) {
        rec.hmonitor = search.found_monitor;
        rec.bounds = search.found_bounds;
        return true;
    }
    return false;
}

std::optional<RECT> WindowsSharedState::get_display_bounds(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it == displays.end()) {
        return std::nullopt;
    }
    refresh_monitor_bounds_locked(it->second);
    return it->second.bounds;
}

std::optional<std::wstring> WindowsSharedState::get_display_device_name(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it == displays.end()) {
        return std::nullopt;
    }
    return it->second.device_name;
}

std::optional<Resolution> WindowsSharedState::get_display_resolution(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it == displays.end()) {
        return std::nullopt;
    }
    return it->second.info.config.resolution;
}

void WindowsSharedState::set_display_target_window(const DisplayId &id, HWND hwnd, DWORD pid) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it != displays.end()) {
        it->second.target_hwnd = hwnd;
        it->second.target_pid = pid;
    }
}

HWND WindowsSharedState::get_display_target_window(const DisplayId &id) const {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it == displays.end()) {
        return nullptr;
    }
    return it->second.target_hwnd;
}

void WindowsSharedState::set_virtual_cursor(const DisplayId &id, int32_t x, int32_t y) {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it != displays.end()) {
        it->second.cursor_x = x;
        it->second.cursor_y = y;
        it->second.has_cursor = true;
    }
}

std::optional<POINT> WindowsSharedState::get_virtual_cursor(const DisplayId &id) const {
    std::lock_guard<std::mutex> lock(mutex);
    auto it = displays.find(id);
    if (it == displays.end() || !it->second.has_cursor) {
        return std::nullopt;
    }
    return POINT{it->second.cursor_x, it->second.cursor_y};
}

// ============================================================================
// WindowsVirtualDisplay
// ============================================================================

WindowsVirtualDisplay::WindowsVirtualDisplay(std::shared_ptr<WindowsSharedState> state) : state_(std::move(state)) {
    start_watchdog();
}

WindowsVirtualDisplay::~WindowsVirtualDisplay() {
    stop_watchdog();
    (void)destroy_all_displays();
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->parsec_vdd_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(state_->parsec_vdd_handle);
        state_->parsec_vdd_handle = INVALID_HANDLE_VALUE;
    }
}

std::string WindowsVirtualDisplay::backend_name() const { return "Windows IddCx VDD + DXGI"; }

bool WindowsVirtualDisplay::detect_vdd_driver(std::string &detail_out) const {
    // 1. Check named-pipe endpoints (MTTVirtualDisplayPipe / SudoVDA / MttVDD / vmoni_vdd).
    if (WaitNamedPipeW(kMttVddPipePath, 50) != 0) {
        detail_out = "Connected to MttVDD control pipe: " + wide_to_utf8(kMttVddPipePath);
        return true;
    }
    for (const wchar_t *pipe_path : kVddPipePaths) {
        if (WaitNamedPipeW(pipe_path, 50) != 0) {
            detail_out = "Connected to VDD control pipe: " + wide_to_utf8(pipe_path);
            return true;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_SEM_TIMEOUT || err == ERROR_PIPE_BUSY) {
            detail_out = "VDD control pipe detected (busy): " + wide_to_utf8(pipe_path);
            return true;
        }
    }

    // 2. Check IOCTL device symbolic links.
    for (const wchar_t *dev_path : kVddDevicePaths) {
        HANDLE h = CreateFileW(dev_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            detail_out = "Detected IddCx VDD device: " + wide_to_utf8(dev_path);
            return true;
        }
    }

    // 3. Fallback: inspect active display outputs for known IddCx virtual display drivers.
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        const std::wstring desc(dd.DeviceString);
        if (is_known_vdd_adapter_name(desc)) {
            detail_out = "Detected IddCx adapter: " + wide_to_utf8(desc);
            return true;
        }
        std::memset(&dd, 0, sizeof(dd));
        dd.cb = sizeof(dd);
    }

    // 4. Fallback: inspect installed PnP display adapters (detects VDD drivers even with 0 active monitors).
    HDEVINFO dev_info = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (dev_info != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA dev_data{};
        dev_data.cbSize = sizeof(dev_data);
        for (DWORD idx = 0; SetupDiEnumDeviceInfo(dev_info, idx, &dev_data); ++idx) {
            const std::wstring desc = query_device_registry_property(dev_info, &dev_data, SPDRP_DEVICEDESC);
            const std::wstring friendly = query_device_registry_property(dev_info, &dev_data, SPDRP_FRIENDLYNAME);
            if (is_known_vdd_adapter_name(desc) || is_known_vdd_adapter_name(friendly)) {
                const std::wstring &label = !friendly.empty() ? friendly : desc;
                detail_out = "Detected installed IddCx driver: " + wide_to_utf8(label);
                SetupDiDestroyDeviceInfoList(dev_info);
                return true;
            }
            dev_data.cbSize = sizeof(dev_data);
        }
        SetupDiDestroyDeviceInfoList(dev_info);
    }

    detail_out = "No IddCx Virtual Display Driver (SudoVDA / Virtual-Display-Driver / MttVDD) detected.";
    return false;
}

std::vector<PreflightCheck> WindowsVirtualDisplay::run_preflight() {
    std::vector<PreflightCheck> checks;

    // Check 1: IddCx Virtual Display Driver presence.
    {
        std::string vdd_detail;
        const bool vdd_ok = detect_vdd_driver(vdd_detail);
        checks.push_back(PreflightCheck{
            .name = "Windows IddCx Virtual Display Driver",
            .passed = vdd_ok,
            .required = false,
            .message = vdd_ok ? vdd_detail
                              : (vdd_detail + " Isolated App Display uses windowed capture fallback."),
            .action_hint =
                vdd_ok ? ""
                       : "Click 'Install VDD Driver (Admin)' or run 'winget install VirtualDrivers.Virtual-Display-Driver' "
                         "for OS Extended Monitor / Temporary Primary support.",
        });
    }

    // Check 2: D3D11 / DXGI hardware acceleration availability.
    {
        Microsoft::WRL::ComPtr<ID3D11Device> device;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
        const HRESULT hr =
            D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                              D3D11_SDK_VERSION, device.GetAddressOf(), &feature_level, context.GetAddressOf());
        const bool gpu_ok = SUCCEEDED(hr);
        checks.push_back(PreflightCheck{
            .name = "Direct3D 11 / DXGI Desktop Duplication",
            .passed = gpu_ok,
            .required = true,
            .message = gpu_ok ? "Hardware D3D11 device initialized successfully."
                              : "Failed to create hardware D3D11 device (HRESULT=" + std::to_string(hr) + ").",
            .action_hint =
                gpu_ok ? "" : "Ensure up-to-date GPU drivers supporting Direct3D 11 / DXGI 1.2 are installed.",
        });
    }

    return checks;
}

Result<HANDLE> WindowsVirtualDisplay::open_parsec_vdd_handle() {
    if (state_->parsec_vdd_handle != INVALID_HANDLE_VALUE) {
        return Result<HANDLE>::ok(state_->parsec_vdd_handle);
    }

    HDEVINFO dev_info = SetupDiGetClassDevsW(&kGuidParsecVddInterface, nullptr, nullptr,
                                             DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info == INVALID_HANDLE_VALUE) {
        return Result<HANDLE>::err("ParsecVDD device interface not found");
    }

    SP_DEVICE_INTERFACE_DATA iface_data{};
    iface_data.cbSize = sizeof(iface_data);
    if (!SetupDiEnumDeviceInterfaces(dev_info, nullptr, &kGuidParsecVddInterface, 0, &iface_data)) {
        SetupDiDestroyDeviceInfoList(dev_info);
        return Result<HANDLE>::err("ParsecVDD interface not enumerated");
    }

    DWORD req_size = 0;
    SetupDiGetDeviceInterfaceDetailW(dev_info, &iface_data, nullptr, 0, &req_size, nullptr);
    if (req_size == 0) {
        SetupDiDestroyDeviceInfoList(dev_info);
        return Result<HANDLE>::err("ParsecVDD interface detail size 0");
    }

    std::vector<uint8_t> detail_buf(req_size, 0);
    auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(detail_buf.data());
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    if (!SetupDiGetDeviceInterfaceDetailW(dev_info, &iface_data, detail, req_size, nullptr, nullptr)) {
        SetupDiDestroyDeviceInfoList(dev_info);
        return Result<HANDLE>::err("Failed to query ParsecVDD device path");
    }

    HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    SetupDiDestroyDeviceInfoList(dev_info);

    if (h == INVALID_HANDLE_VALUE) {
        return Result<HANDLE>::err("Failed to open ParsecVDD handle: " + format_win32_error(GetLastError()));
    }

    state_->parsec_vdd_handle = h;
    return Result<HANDLE>::ok(h);
}

Result<uint32_t> WindowsVirtualDisplay::parsec_vdd_add_display() {
    auto handle_res = open_parsec_vdd_handle();
    if (handle_res.is_err()) {
        return Result<uint32_t>::err(handle_res.error());
    }
    std::array<uint8_t, 32> in_buf{};
    std::array<uint32_t, 4> out_buf{};
    DWORD bytes_returned = 0;
    if (!DeviceIoControl(handle_res.value(), kIoctlParsecVddAdd, in_buf.data(), static_cast<DWORD>(in_buf.size()),
                         out_buf.data(), static_cast<DWORD>(sizeof(out_buf)), &bytes_returned, nullptr)) {
        return Result<uint32_t>::err("ParsecVDD add IOCTL failed: " + format_win32_error(GetLastError()));
    }
    (void)DeviceIoControl(handle_res.value(), kIoctlParsecVddUpdate, in_buf.data(), static_cast<DWORD>(in_buf.size()),
                          nullptr, 0, &bytes_returned, nullptr);
    return Result<uint32_t>::ok(out_buf[0]);
}

Result<void> WindowsVirtualDisplay::parsec_vdd_remove_display(uint32_t index) {
    if (state_->parsec_vdd_handle == INVALID_HANDLE_VALUE) {
        return Result<void>::err("ParsecVDD handle not open");
    }
    std::array<uint32_t, 8> in_buf{};
    in_buf[0] = index;
    DWORD bytes_returned = 0;
    if (!DeviceIoControl(state_->parsec_vdd_handle, kIoctlParsecVddRemove, in_buf.data(),
                         static_cast<DWORD>(sizeof(in_buf)), nullptr, 0, &bytes_returned, nullptr)) {
        return Result<void>::err("ParsecVDD remove IOCTL failed: " + format_win32_error(GetLastError()));
    }
    return Result<void>::ok();
}

Result<void> WindowsVirtualDisplay::send_mttvdd_command(const std::wstring &command) {
    HANDLE pipe = CreateFileW(kMttVddPipePath, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        return Result<void>::err("MttVDD control pipe not reachable");
    }
    const DWORD byte_len = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    DWORD bytes_written = 0;
    const BOOL write_ok = WriteFile(pipe, command.data(), byte_len, &bytes_written, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(pipe);
    if (!write_ok) {
        return Result<void>::err("Failed to write to MttVDD pipe: " + format_win32_error(err));
    }
    return Result<void>::ok();
}

Result<void> WindowsVirtualDisplay::send_vdd_command(const std::string &command_json, std::string *response_out) {
    for (const wchar_t *pipe_path : kVddPipePaths) {
        HANDLE pipe = CreateFileW(pipe_path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            continue;
        }

        DWORD mode = PIPE_READMODE_MESSAGE;
        (void)SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);

        std::string payload = command_json;
        if (payload.empty() || payload.back() != '\n') {
            payload.push_back('\n');
        }

        DWORD bytes_written = 0;
        const BOOL write_ok =
            WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &bytes_written, nullptr);
        if (!write_ok) {
            const DWORD err = GetLastError();
            CloseHandle(pipe);
            return Result<void>::err("Failed to write to VDD pipe: " + format_win32_error(err));
        }

        if (response_out != nullptr) {
            std::array<char, 4096> buf{};
            DWORD bytes_read = 0;
            if (ReadFile(pipe, buf.data(), static_cast<DWORD>(buf.size() - 1), &bytes_read, nullptr)) {
                response_out->assign(buf.data(), bytes_read);
            }
        }

        CloseHandle(pipe);
        return Result<void>::ok();
    }

    return Result<void>::err("No reachable VDD named-pipe control endpoint");
}

Result<void> WindowsVirtualDisplay::send_vdd_ioctl(DWORD ioctl_code, const void *in_buf, DWORD in_size) {
    for (const wchar_t *dev_path : kVddDevicePaths) {
        HANDLE h = CreateFileW(dev_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            continue;
        }

        DWORD bytes_returned = 0;
        const BOOL ok =
            DeviceIoControl(h, ioctl_code, const_cast<void *>(in_buf), in_size, nullptr, 0, &bytes_returned, nullptr);
        const DWORD err = GetLastError();
        CloseHandle(h);

        if (!ok) {
            return Result<void>::err("VDD IOCTL failed: " + format_win32_error(err));
        }
        return Result<void>::ok();
    }

    return Result<void>::err("No reachable IddCx VDD device handle");
}

Result<void> WindowsVirtualDisplay::apply_display_mode(const std::wstring &device_name, const Resolution &res) {
    if (device_name.empty()) {
        return Result<void>::err("Display device name is empty");
    }

    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(device_name.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
        if (dm.dmPelsWidth == res.width && dm.dmPelsHeight == res.height &&
            dm.dmDisplayFrequency == res.refresh_hz) {
            return Result<void>::ok();
        }
    } else {
        dm.dmDriverExtra = 0;
    }

    dm.dmPelsWidth = res.width;
    dm.dmPelsHeight = res.height;
    dm.dmDisplayFrequency = res.refresh_hz;
    dm.dmBitsPerPel = 32;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;

    const LONG status = ChangeDisplaySettingsExW(device_name.c_str(), &dm, nullptr, CDS_UPDATEREGISTRY, nullptr);
    if (status != DISP_CHANGE_SUCCESSFUL) {
        return Result<void>::err("ChangeDisplaySettingsExW failed for " + wide_to_utf8(device_name) +
                                 " (code=" + std::to_string(status) + ")");
    }
    return Result<void>::ok();
}

Result<DisplayInfo> WindowsVirtualDisplay::create_display(const DisplayConfig &config) {
    std::lock_guard<std::mutex> lock(state_->mutex);

    if (state_->displays.contains(config.id)) {
        return Result<DisplayInfo>::err("Display already exists: " + config.id);
    }

    const auto existing_devices = enumerate_active_display_devices();
    const uint32_t slot = state_->next_vdd_slot++;

    // Attempt to create the virtual display via named pipe first, then IOCTL.
    nlohmann::json cmd = {
        {"action", "add_monitor"},
        {"id", config.id},
        {"name", config.name},
        {"slot", slot},
        {"width", config.resolution.width},
        {"height", config.resolution.height},
        {"refresh_hz", config.resolution.refresh_hz},
        {"scale", config.resolution.scale},
    };

    // IsolatedApp mode runs purely as a windowed isolated display (like wlroots on Linux),
    // without touching physical/VDD OS monitors.
    std::wstring matched_device;
    bool vdd_attached = false;
    uint32_t effective_slot = slot;

    if (config.mode == DisplayMode::ExtendedOS) {
        // Check if the driver already exposes an unbound virtual display output before issuing commands.
        {
            DISPLAY_DEVICEW dd{};
            dd.cb = sizeof(dd);
            for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
                const std::wstring desc(dd.DeviceString);
                if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0 && is_known_vdd_adapter_name(desc)) {
                    const std::wstring candidate(dd.DeviceName);
                    const bool already_bound =
                        std::any_of(state_->displays.begin(), state_->displays.end(),
                                    [&](const auto &kv) { return kv.second.device_name == candidate; });
                    if (!already_bound) {
                        matched_device = candidate;
                        break;
                    }
                }
                std::memset(&dd, 0, sizeof(dd));
                dd.cb = sizeof(dd);
            }
        }

        vdd_attached = !matched_device.empty();
        std::string response;
        const size_t target_count = state_->displays.size() + 1;
        if (!vdd_attached) {
            auto parsec_res = parsec_vdd_add_display();
            if (parsec_res.is_ok()) {
                effective_slot = parsec_res.value();
                vdd_attached = true;
            } else if (send_mttvdd_command(L"SETDISPLAYCOUNT " + std::to_wstring(target_count)).is_ok()) {
                vdd_attached = true;
            } else if (send_vdd_command(cmd.dump(), &response).is_ok()) {
                vdd_attached = true;
            } else {
                VddMonitorIoctlPayload payload{
                    .slot = slot,
                    .width = config.resolution.width,
                    .height = config.resolution.height,
                    .refresh_hz = config.resolution.refresh_hz,
                    .scale_percent = static_cast<uint32_t>(std::lround(config.resolution.scale * 100.0f)),
                };
                if (send_vdd_ioctl(kIoctlVddAddMonitor, &payload, sizeof(payload)).is_ok()) {
                    vdd_attached = true;
                }
            }
        }

        if (!vdd_attached) {
            std::string detail;
            if (!detect_vdd_driver(detail)) {
                return Result<DisplayInfo>::err("Cannot create OS Extended display '" + config.id + "': " + detail);
            }
        }

        // Poll briefly for Windows to attach the newly created display device.
        for (int attempt = 0; attempt < 25 && matched_device.empty(); ++attempt) {
            const auto current_devices = enumerate_active_display_devices();
            for (const auto &dev : current_devices) {
                if (std::find(existing_devices.begin(), existing_devices.end(), dev) == existing_devices.end()) {
                    matched_device = dev;
                    break;
                }
            }
            if (matched_device.empty() && attempt < 24) {
                Sleep(50);
            }
        }

        // If the driver already exposed a pre-existing virtual display device, bind to an unbound one.
        if (matched_device.empty()) {
            DISPLAY_DEVICEW dd{};
            dd.cb = sizeof(dd);
            for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
                const std::wstring desc(dd.DeviceString);
                if ((dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0 && is_known_vdd_adapter_name(desc)) {
                    const std::wstring candidate(dd.DeviceName);
                    const bool already_bound =
                        std::any_of(state_->displays.begin(), state_->displays.end(),
                                    [&](const auto &kv) { return kv.second.device_name == candidate; });
                    if (!already_bound) {
                        matched_device = candidate;
                        break;
                    }
                }
                std::memset(&dd, 0, sizeof(dd));
                dd.cb = sizeof(dd);
            }
        }
    }

    if (matched_device.empty() && config.mode == DisplayMode::ExtendedOS) {
        return Result<DisplayInfo>::err(
            "Virtual Display Driver did not attach a Windows monitor output "
            "(ensure vdd_settings.xml is configured and the Virtual Display Driver is enabled).");
    }

    const bool isolated_fallback = matched_device.empty();

    WindowsMonitorRecord rec;
    rec.info.config = config;
    rec.info.state = DisplayState::Running;
    rec.vdd_slot = effective_slot;
    rec.using_vdd_driver = vdd_attached && !isolated_fallback;
    rec.device_name = matched_device;
    rec.info.native_handle =
        isolated_fallback ? ("isolated-app-" + std::to_string(slot)) : wide_to_utf8(matched_device);
    rec.info.status_message = isolated_fallback ? "Isolated App Display (windowed capture)"
                                                : ("Active on " + wide_to_utf8(matched_device));

    if (!isolated_fallback) {
        (void)apply_display_mode(matched_device, config.resolution);
        state_->refresh_monitor_bounds_locked(rec);
    } else {
        rec.bounds =
            RECT{0, 0, static_cast<LONG>(config.resolution.width), static_cast<LONG>(config.resolution.height)};
    }

    state_->displays.emplace(config.id, rec);

    if (config.temporary_primary && !isolated_fallback) {
        // Release lock before calling set_temporary_primary or handle inline.
        auto info_copy = rec.info;
        state_->mutex.unlock();
        auto prim_res = set_temporary_primary(config.id, true);
        state_->mutex.lock();
        if (prim_res.is_err()) {
            auto it = state_->displays.find(config.id);
            if (it != state_->displays.end()) {
                it->second.info.status_message += " (primary switch warning: " + prim_res.error() + ")";
                info_copy = it->second.info;
            }
        }
        return Result<DisplayInfo>::ok(info_copy);
    }

    return Result<DisplayInfo>::ok(rec.info);
}

Result<DisplayInfo> WindowsVirtualDisplay::update_resolution(const DisplayId &id, const Resolution &res) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<DisplayInfo>::err("Display not found: " + id);
    }

    auto &rec = it->second;
    nlohmann::json cmd = {
        {"action", "update_mode"}, {"id", id},
        {"slot", rec.vdd_slot},    {"width", res.width},
        {"height", res.height},    {"refresh_hz", res.refresh_hz},
        {"scale", res.scale},
    };
    if (send_vdd_command(cmd.dump()).is_err()) {
        VddMonitorIoctlPayload payload{
            .slot = rec.vdd_slot,
            .width = res.width,
            .height = res.height,
            .refresh_hz = res.refresh_hz,
            .scale_percent = static_cast<uint32_t>(std::lround(res.scale * 100.0f)),
        };
        (void)send_vdd_ioctl(kIoctlVddUpdateMode, &payload, sizeof(payload));
    }

    if (!rec.device_name.empty()) {
        auto mode_res = apply_display_mode(rec.device_name, res);
        if (mode_res.is_err()) {
            return Result<DisplayInfo>::err(mode_res.error());
        }
        state_->refresh_monitor_bounds_locked(rec);
    } else {
        rec.bounds.right = rec.bounds.left + static_cast<LONG>(res.width);
        rec.bounds.bottom = rec.bounds.top + static_cast<LONG>(res.height);
        if (rec.target_hwnd != nullptr && IsWindow(rec.target_hwnd)) {
            SetWindowPos(rec.target_hwnd, nullptr, 0, 0, static_cast<int>(res.width), static_cast<int>(res.height),
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    rec.info.config.resolution = res;
    rec.info.status_message = "Resolution updated to " + std::to_string(res.width) + "x" + std::to_string(res.height) +
                              "@" + std::to_string(res.refresh_hz) + "Hz";
    return Result<DisplayInfo>::ok(rec.info);
}

Result<void> WindowsVirtualDisplay::destroy_display(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Display not found: " + id);
    }

    if (state_->temporary_primary_id.has_value() && *state_->temporary_primary_id == id) {
        (void)restore_primary_display_locked();
    }

    const uint32_t slot = it->second.vdd_slot;
    if (it->second.using_vdd_driver) {
        if (parsec_vdd_remove_display(slot).is_err()) {
            nlohmann::json cmd = {
                {"action", "remove_monitor"},
                {"id", id},
                {"slot", slot},
            };
            if (send_vdd_command(cmd.dump()).is_err()) {
                VddMonitorIoctlPayload payload{.slot = slot, .width = 0, .height = 0, .refresh_hz = 0, .scale_percent = 100};
                (void)send_vdd_ioctl(kIoctlVddRemoveMonitor, &payload, sizeof(payload));
            }
        }
    }

    state_->displays.erase(it);
    if (state_->parsec_vdd_handle == INVALID_HANDLE_VALUE) {
        (void)send_mttvdd_command(L"SETDISPLAYCOUNT " + std::to_wstring(state_->displays.size()));
    }
    return Result<void>::ok();
}

Result<void> WindowsVirtualDisplay::destroy_all_displays() {
    std::lock_guard<std::mutex> lock(state_->mutex);

    if (state_->temporary_primary_id.has_value()) {
        (void)restore_primary_display_locked();
    }

    for (const auto &[id, rec] : state_->displays) {
        if (!rec.using_vdd_driver) {
            continue;
        }
        if (parsec_vdd_remove_display(rec.vdd_slot).is_ok()) {
            continue;
        }
        nlohmann::json cmd = {
            {"action", "remove_monitor"},
            {"id", id},
            {"slot", rec.vdd_slot},
        };
        if (send_vdd_command(cmd.dump()).is_err()) {
            VddMonitorIoctlPayload payload{
                .slot = rec.vdd_slot, .width = 0, .height = 0, .refresh_hz = 0, .scale_percent = 100};
            (void)send_vdd_ioctl(kIoctlVddRemoveMonitor, &payload, sizeof(payload));
        }
    }

    state_->displays.clear();
    if (state_->parsec_vdd_handle == INVALID_HANDLE_VALUE) {
        (void)send_mttvdd_command(L"SETDISPLAYCOUNT 0");
    }
    return Result<void>::ok();
}

std::vector<DisplayInfo> WindowsVirtualDisplay::list_displays() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    std::vector<DisplayInfo> result;
    result.reserve(state_->displays.size());
    for (const auto &[_, rec] : state_->displays) {
        result.push_back(rec.info);
    }
    return result;
}

Result<void> WindowsVirtualDisplay::restore_primary_display_locked() {
    if (!state_->saved_primary_device.has_value()) {
        state_->temporary_primary_id.reset();
        return Result<void>::ok();
    }

    const std::wstring target_primary = *state_->saved_primary_device;
    DEVMODEW target_dm{};
    target_dm.dmSize = sizeof(target_dm);
    if (!EnumDisplaySettingsW(target_primary.c_str(), ENUM_CURRENT_SETTINGS, &target_dm)) {
        state_->saved_primary_device.reset();
        state_->temporary_primary_id.reset();
        return Result<void>::err("Failed to query saved primary display settings");
    }

    const LONG offset_x = target_dm.dmPosition.x;
    const LONG offset_y = target_dm.dmPosition.y;

    for (const auto &dev : enumerate_active_display_devices()) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
            continue;
        }
        dm.dmPosition.x -= offset_x;
        dm.dmPosition.y -= offset_y;
        dm.dmFields = DM_POSITION;
        DWORD flags = CDS_UPDATEREGISTRY | CDS_NORESET;
        if (dev == target_primary) {
            flags |= CDS_SET_PRIMARY;
        }
        ChangeDisplaySettingsExW(dev.c_str(), &dm, nullptr, flags, nullptr);
    }

    const LONG commit = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    state_->saved_primary_device.reset();
    state_->temporary_primary_id.reset();

    if (commit != DISP_CHANGE_SUCCESSFUL) {
        return Result<void>::err("Failed to restore original primary display (code=" + std::to_string(commit) + ")");
    }
    return Result<void>::ok();
}

Result<void> WindowsVirtualDisplay::set_temporary_primary(const DisplayId &id, bool enable) {
    std::lock_guard<std::mutex> lock(state_->mutex);

    if (!enable) {
        if (state_->temporary_primary_id.has_value() && *state_->temporary_primary_id == id) {
            return restore_primary_display_locked();
        }
        return Result<void>::ok();
    }

    auto it = state_->displays.find(id);
    if (it == state_->displays.end()) {
        return Result<void>::err("Display not found: " + id);
    }
    if (it->second.device_name.empty()) {
        return Result<void>::err("Display does not have an attached Windows monitor device");
    }

    if (!state_->saved_primary_device.has_value()) {
        state_->saved_primary_device = find_primary_display_device();
    }

    const std::wstring &target_dev = it->second.device_name;
    DEVMODEW target_dm{};
    target_dm.dmSize = sizeof(target_dm);
    if (!EnumDisplaySettingsW(target_dev.c_str(), ENUM_CURRENT_SETTINGS, &target_dm)) {
        return Result<void>::err("Failed to query target virtual display settings");
    }

    const LONG offset_x = target_dm.dmPosition.x;
    const LONG offset_y = target_dm.dmPosition.y;

    for (const auto &dev : enumerate_active_display_devices()) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
            continue;
        }
        dm.dmPosition.x -= offset_x;
        dm.dmPosition.y -= offset_y;
        dm.dmFields = DM_POSITION;
        DWORD flags = CDS_UPDATEREGISTRY | CDS_NORESET;
        if (dev == target_dev) {
            flags |= CDS_SET_PRIMARY;
        }
        ChangeDisplaySettingsExW(dev.c_str(), &dm, nullptr, flags, nullptr);
    }

    const LONG commit = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    if (commit != DISP_CHANGE_SUCCESSFUL) {
        return Result<void>::err("Failed to switch temporary primary display (code=" + std::to_string(commit) + ")");
    }

    state_->temporary_primary_id = id;
    state_->refresh_monitor_bounds_locked(it->second);
    return Result<void>::ok();
}

void WindowsVirtualDisplay::start_watchdog() {
    watchdog_running_.store(true);
    watchdog_thread_ = std::thread([this]() {
        while (watchdog_running_.load()) {
            for (int i = 0; i < 5 && watchdog_running_.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!watchdog_running_.load()) {
                break;
            }
            HANDLE parsec_h = INVALID_HANDLE_VALUE;
            bool has_displays = false;
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                has_displays = !state_->displays.empty();
                parsec_h = state_->parsec_vdd_handle;
            }
            if (has_displays) {
                if (parsec_h != INVALID_HANDLE_VALUE) {
                    std::array<uint8_t, 32> upd_buf{};
                    DWORD bytes_returned = 0;
                    (void)DeviceIoControl(parsec_h, kIoctlParsecVddUpdate, upd_buf.data(),
                                          static_cast<DWORD>(upd_buf.size()), nullptr, 0, &bytes_returned, nullptr);
                } else {
                    const nlohmann::json hb = {
                        {"action", "heartbeat"},
                        {"pid", static_cast<uint64_t>(GetCurrentProcessId())},
                    };
                    if (send_vdd_command(hb.dump()).is_err()) {
                        const DWORD pid = GetCurrentProcessId();
                        (void)send_vdd_ioctl(kIoctlVddHeartbeat, &pid, sizeof(pid));
                    }
                }
            }
        }
    });
}

void WindowsVirtualDisplay::stop_watchdog() {
    watchdog_running_.store(false);
    if (watchdog_thread_.joinable()) {
        watchdog_thread_.join();
    }
}

// ============================================================================
// WindowsFrameCapture (DXGI Desktop Duplication + D3D11 Latest-Frame Mailbox)
// ============================================================================

WindowsFrameCapture::WindowsFrameCapture(std::shared_ptr<WindowsSharedState> state) : state_(std::move(state)) {}

WindowsFrameCapture::~WindowsFrameCapture() {
    std::vector<DisplayId> ids;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        for (const auto &[id, _] : sessions_) {
            ids.push_back(id);
        }
    }
    for (const auto &id : ids) {
        (void)stop(id);
    }
}

Result<void> WindowsFrameCapture::init_dxgi_for_session(CaptureSession &session, const std::wstring &device_name) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> matched_adapter;
    Microsoft::WRL::ComPtr<IDXGIOutput1> matched_output1;

    // Wait briefly for DWM/DXGI to publish newly attached virtual monitors.
    for (int attempt = 0; attempt < 15 && !matched_output1; ++attempt) {
        Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
        if (FAILED(hr)) {
            return Result<void>::err("CreateDXGIFactory1 failed (HRESULT=" + std::to_string(hr) + ")");
        }

        for (UINT adapter_idx = 0;; ++adapter_idx) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(adapter_idx, adapter.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            for (UINT output_idx = 0;; ++output_idx) {
                Microsoft::WRL::ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(output_idx, output.GetAddressOf()) == DXGI_ERROR_NOT_FOUND) {
                    break;
                }
                DXGI_OUTPUT_DESC desc{};
                if (SUCCEEDED(output->GetDesc(&desc))) {
                    if (device_name.empty() || device_name == desc.DeviceName) {
                        Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
                        if (SUCCEEDED(output.As(&output1))) {
                            matched_adapter = adapter;
                            matched_output1 = output1;
                            break;
                        }
                    }
                }
            }
            if (matched_output1) {
                break;
            }
        }
        if (!matched_output1 && attempt < 14) {
            Sleep(100);
        }
    }

    if (!matched_output1 || !matched_adapter) {
        return Result<void>::err("Matching DXGI output not found for display: " + wide_to_utf8(device_name));
    }

    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(matched_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                   session.device.GetAddressOf(), &feature_level, session.context.GetAddressOf());
    if (FAILED(hr)) {
        return Result<void>::err("D3D11CreateDevice failed (HRESULT=" + std::to_string(hr) + ")");
    }

    hr = matched_output1->DuplicateOutput(session.device.Get(), session.duplication.GetAddressOf());
    if (FAILED(hr)) {
        return Result<void>::err("IDXGIOutput1::DuplicateOutput failed (HRESULT=" + std::to_string(hr) + ")");
    }

    return Result<void>::ok();
}

void WindowsFrameCapture::capture_loop(const std::shared_ptr<CaptureSession> &session) {
    CachedCursorBitmap cursor_cache;
    while (session->running.load()) {
        if (!session->duplication) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        DXGI_OUTDUPL_FRAME_INFO frame_info{};
        Microsoft::WRL::ComPtr<IDXGIResource> desktop_resource;
        const HRESULT hr = session->duplication->AcquireNextFrame(16, &frame_info, desktop_resource.GetAddressOf());

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            continue;
        }
        if (hr == DXGI_ERROR_ACCESS_LOST) {
            // Display mode changed or desktop switched; attempt to reinitialize duplication.
            session->duplication.Reset();
            const auto dev_name = state_->get_display_device_name(session->display_id).value_or(L"");
            if (init_dxgi_for_session(*session, dev_name).is_err()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        if (FAILED(hr)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        Microsoft::WRL::ComPtr<ID3D11Texture2D> acquired_tex;
        if (SUCCEEDED(desktop_resource.As(&acquired_tex)) && acquired_tex) {
            D3D11_TEXTURE2D_DESC src_desc{};
            acquired_tex->GetDesc(&src_desc);

            std::lock_guard<std::mutex> lock(session->mailbox_mutex);

            bool need_alloc = !session->staging_texture;
            if (!need_alloc) {
                D3D11_TEXTURE2D_DESC dst_desc{};
                session->staging_texture->GetDesc(&dst_desc);
                if (dst_desc.Width != src_desc.Width || dst_desc.Height != src_desc.Height ||
                    dst_desc.Format != src_desc.Format) {
                    need_alloc = true;
                }
            }

            if (need_alloc) {
                D3D11_TEXTURE2D_DESC dst_desc{};
                dst_desc.Width = src_desc.Width;
                dst_desc.Height = src_desc.Height;
                dst_desc.MipLevels = 1;
                dst_desc.ArraySize = 1;
                dst_desc.Format = src_desc.Format;
                dst_desc.SampleDesc.Count = 1;
                dst_desc.SampleDesc.Quality = 0;
                dst_desc.Usage = D3D11_USAGE_STAGING;
                dst_desc.BindFlags = 0;
                dst_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                dst_desc.MiscFlags = 0;

                session->staging_texture.Reset();
                (void)session->device->CreateTexture2D(&dst_desc, nullptr, session->staging_texture.GetAddressOf());
            }

            if (session->staging_texture) {
                session->context->CopyResource(session->staging_texture.Get(), acquired_tex.Get());
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(session->context->Map(session->staging_texture.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                    const uint32_t dst_stride = src_desc.Width * 4u;
                    const size_t total_bytes = static_cast<size_t>(dst_stride) * src_desc.Height;
                    session->cpu_bgra_buffer.resize(total_bytes);
                    const auto *src_ptr = static_cast<const uint8_t *>(mapped.pData);
                    for (uint32_t row = 0; row < src_desc.Height; ++row) {
                        std::memcpy(session->cpu_bgra_buffer.data() + static_cast<size_t>(row) * dst_stride,
                                    src_ptr + static_cast<size_t>(row) * mapped.RowPitch, dst_stride);
                    }
                    session->context->Unmap(session->staging_texture.Get(), 0);

                    session->latest_frame.width = src_desc.Width;
                    session->latest_frame.height = src_desc.Height;
                    session->latest_frame.stride = dst_stride;
                    session->latest_frame.frame_index = ++session->frame_counter;
                    session->latest_frame.timestamp_ns = steady_now_ns();
                    session->latest_frame.handle_type = GpuHandleType::CpuRGBA;
                    session->latest_frame.is_bgra = true;
                    session->latest_frame.cpu_rgba = session->cpu_bgra_buffer;
                    session->latest_frame.native_texture = nullptr;
                    session->latest_frame.dma_buf_fd = -1;
                    const RECT b =
                        state_->get_display_bounds(session->display_id)
                            .value_or(RECT{0, 0, static_cast<LONG>(src_desc.Width), static_cast<LONG>(src_desc.Height)});
                    populate_cursor_overlay(*state_, session->display_id, b, session->latest_frame.cursor,
                                            cursor_cache);
                    session->has_frame = true;
                }
            }
        }

        (void)session->duplication->ReleaseFrame();
    }
}

void WindowsFrameCapture::desktop_region_capture_loop(const std::shared_ptr<CaptureSession> &session) {
    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = nullptr;
    void *bits = nullptr;
    uint32_t alloc_w = 0;
    uint32_t alloc_h = 0;
    CachedCursorBitmap cursor_cache;

    while (session->running.load()) {
        const auto bounds_opt = state_->get_display_bounds(session->display_id);
        const RECT bounds = bounds_opt.value_or(RECT{0, 0, 1920, 1080});
        const uint32_t w = static_cast<uint32_t>(std::max<LONG>(64, bounds.right - bounds.left));
        const uint32_t h = static_cast<uint32_t>(std::max<LONG>(64, bounds.bottom - bounds.top));

        if (bmp == nullptr || alloc_w != w || alloc_h != h) {
            if (bmp != nullptr) {
                DeleteObject(bmp);
                bmp = nullptr;
            }
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = static_cast<LONG>(w);
            bmi.bmiHeader.biHeight = -static_cast<LONG>(h);
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            bmp = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (bmp != nullptr) {
                SelectObject(mem_dc, bmp);
                alloc_w = w;
                alloc_h = h;
            }
        }

        if (bmp != nullptr && bits != nullptr) {
            BitBlt(mem_dc, 0, 0, static_cast<int>(w), static_cast<int>(h), screen_dc, bounds.left, bounds.top,
                   SRCCOPY);

            const size_t byte_size = static_cast<size_t>(w) * h * 4u;
            std::lock_guard<std::mutex> lock(session->mailbox_mutex);
            session->cpu_bgra_buffer.resize(byte_size);
            std::memcpy(session->cpu_bgra_buffer.data(), bits, byte_size);

            session->latest_frame.width = w;
            session->latest_frame.height = h;
            session->latest_frame.stride = w * 4u;
            session->latest_frame.frame_index = ++session->frame_counter;
            session->latest_frame.timestamp_ns = steady_now_ns();
            session->latest_frame.handle_type = GpuHandleType::CpuRGBA;
            session->latest_frame.is_bgra = true;
            session->latest_frame.cpu_rgba = session->cpu_bgra_buffer;
            session->latest_frame.native_texture = nullptr;
            session->latest_frame.dma_buf_fd = -1;
            populate_cursor_overlay(*state_, session->display_id, bounds, session->latest_frame.cursor, cursor_cache);
            session->has_frame = true;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    if (bmp != nullptr) {
        DeleteObject(bmp);
    }
    if (mem_dc != nullptr) {
        DeleteDC(mem_dc);
    }
    if (screen_dc != nullptr) {
        ReleaseDC(nullptr, screen_dc);
    }
}

void WindowsFrameCapture::isolated_capture_loop(const std::shared_ptr<CaptureSession> &session) {
    HDC screen_dc = GetDC(nullptr);
    HDC canvas_dc = CreateCompatibleDC(screen_dc);
    HBITMAP canvas_bmp = nullptr;
    void *canvas_bits = nullptr;
    uint32_t alloc_w = 0;
    uint32_t alloc_h = 0;

    while (session->running.load()) {
        const auto res = state_->get_display_resolution(session->display_id).value_or(Resolution{1920, 1080, 60, 1.0f});
        const uint32_t w = std::max<uint32_t>(64, res.width);
        const uint32_t h = std::max<uint32_t>(64, res.height);

        if (canvas_bmp == nullptr || alloc_w != w || alloc_h != h) {
            if (canvas_bmp != nullptr) {
                DeleteObject(canvas_bmp);
                canvas_bmp = nullptr;
            }
            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = static_cast<LONG>(w);
            bmi.bmiHeader.biHeight = -static_cast<LONG>(h); // Top-down DIB
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            canvas_bmp = CreateDIBSection(canvas_dc, &bmi, DIB_RGB_COLORS, &canvas_bits, nullptr, 0);
            if (canvas_bmp != nullptr) {
                SelectObject(canvas_dc, canvas_bmp);
                alloc_w = w;
                alloc_h = h;
            }
        }

        if (canvas_bmp != nullptr && canvas_bits != nullptr) {
            // Fill dark studio backdrop (BGRA: 0x24, 0x1D, 0x1A, 0xFF).
            auto *px = static_cast<uint32_t *>(canvas_bits);
            std::fill_n(px, static_cast<size_t>(w) * h, 0xFF1A1D24u);

            const HWND target = state_->get_display_target_window(session->display_id);
            if (target != nullptr && IsWindow(target)) {
                RECT wr{};
                if (GetWindowRect(target, &wr)) {
                    const int win_w = std::max(1, static_cast<int>(wr.right - wr.left));
                    const int win_h = std::max(1, static_cast<int>(wr.bottom - wr.top));
                    HDC win_dc = CreateCompatibleDC(screen_dc);
                    HBITMAP win_bmp = CreateCompatibleBitmap(screen_dc, win_w, win_h);
                    if (win_dc != nullptr && win_bmp != nullptr) {
                        HGDIOBJ old_obj = SelectObject(win_dc, win_bmp);
                        BOOL printed = PrintWindow(target, win_dc, PW_RENDERFULLCONTENT);
                        if (!printed) {
                            printed = PrintWindow(target, win_dc, 0);
                        }
                        if (printed) {
                            const int copy_w = std::min<int>(win_w, static_cast<int>(w));
                            const int copy_h = std::min<int>(win_h, static_cast<int>(h));
                            const int dst_x = (static_cast<int>(w) - copy_w) / 2;
                            const int dst_y = (static_cast<int>(h) - copy_h) / 2;
                            BitBlt(canvas_dc, dst_x, dst_y, copy_w, copy_h, win_dc, 0, 0, SRCCOPY);
                        }
                        SelectObject(win_dc, old_obj);
                    }
                    if (win_bmp != nullptr) {
                        DeleteObject(win_bmp);
                    }
                    if (win_dc != nullptr) {
                        DeleteDC(win_dc);
                    }
                }
            }

            const size_t byte_size = static_cast<size_t>(w) * h * 4u;
            std::lock_guard<std::mutex> lock(session->mailbox_mutex);
            session->cpu_bgra_buffer.resize(byte_size);
            std::memcpy(session->cpu_bgra_buffer.data(), canvas_bits, byte_size);

            session->latest_frame.width = w;
            session->latest_frame.height = h;
            session->latest_frame.stride = w * 4u;
            session->latest_frame.frame_index = ++session->frame_counter;
            session->latest_frame.timestamp_ns = steady_now_ns();
            session->latest_frame.handle_type = GpuHandleType::CpuRGBA;
            session->latest_frame.is_bgra = true;
            session->latest_frame.cpu_rgba = session->cpu_bgra_buffer;
            session->latest_frame.native_texture = nullptr;
            session->latest_frame.dma_buf_fd = -1;
            session->has_frame = true;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    if (canvas_bmp != nullptr) {
        DeleteObject(canvas_bmp);
    }
    if (canvas_dc != nullptr) {
        DeleteDC(canvas_dc);
    }
    if (screen_dc != nullptr) {
        ReleaseDC(nullptr, screen_dc);
    }
}

Result<void> WindowsFrameCapture::start(const DisplayId &id) {
    std::lock_guard<std::mutex> lock(sessions_mutex_);
    if (sessions_.contains(id)) {
        return Result<void>::ok();
    }

    const auto dev_name = state_->get_display_device_name(id);
    if (!dev_name.has_value()) {
        return Result<void>::err("Cannot start capture; unknown display: " + id);
    }

    auto session = std::make_shared<CaptureSession>();
    session->display_id = id;

    if (dev_name->empty()) {
        session->is_isolated_window = true;
        session->running.store(true);
        session->worker = std::thread([this, session]() { isolated_capture_loop(session); });
        sessions_.emplace(id, std::move(session));
        return Result<void>::ok();
    }

    auto init_res = init_dxgi_for_session(*session, *dev_name);
    session->running.store(true);
    if (init_res.is_ok()) {
        session->worker = std::thread([this, session]() { capture_loop(session); });
    } else {
        // Fallback to GDI desktop region capture when DXGI Desktop Duplication is unavailable
        // (e.g. newly attached IddCx outputs on hybrid Intel/NVIDIA adapters).
        session->worker = std::thread([this, session]() { desktop_region_capture_loop(session); });
    }
    sessions_.emplace(id, std::move(session));
    return Result<void>::ok();
}

Result<void> WindowsFrameCapture::stop(const DisplayId &id) {
    std::shared_ptr<CaptureSession> session;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) {
            return Result<void>::ok();
        }
        session = std::move(it->second);
        sessions_.erase(it);
    }

    session->running.store(false);
    if (session->worker.joinable()) {
        session->worker.join();
    }
    return Result<void>::ok();
}

std::optional<CapturedFrame> WindowsFrameCapture::acquire_latest_frame(const DisplayId &id) {
    std::shared_ptr<CaptureSession> session;
    {
        std::lock_guard<std::mutex> lock(sessions_mutex_);
        auto it = sessions_.find(id);
        if (it == sessions_.end()) {
            return std::nullopt;
        }
        session = it->second;
    }

    std::lock_guard<std::mutex> lock(session->mailbox_mutex);
    if (!session->has_frame) {
        return std::nullopt;
    }
    return session->latest_frame;
}

// ============================================================================
// WindowsInputInjector (Win32 SendInput mapped to virtual HMONITOR bounds)
// ============================================================================

WindowsInputInjector::WindowsInputInjector(std::shared_ptr<WindowsSharedState> state) : state_(std::move(state)) {}

void WindowsInputInjector::compute_virtual_desktop_coords(const RECT &monitor_bounds, float norm_x, float norm_y,
                                                          LONG &out_abs_x, LONG &out_abs_y) {
    const float clamped_x = std::clamp(norm_x, 0.0f, 1.0f);
    const float clamped_y = std::clamp(norm_y, 0.0f, 1.0f);

    const double mon_w = static_cast<double>(std::max<LONG>(1, monitor_bounds.right - monitor_bounds.left));
    const double mon_h = static_cast<double>(std::max<LONG>(1, monitor_bounds.bottom - monitor_bounds.top));

    const double desktop_x = static_cast<double>(monitor_bounds.left) + clamped_x * mon_w;
    const double desktop_y = static_cast<double>(monitor_bounds.top) + clamped_y * mon_h;

    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

    const double norm_vx = std::clamp((desktop_x - vx) / static_cast<double>(vw), 0.0, 1.0);
    const double norm_vy = std::clamp((desktop_y - vy) / static_cast<double>(vh), 0.0, 1.0);

    out_abs_x = static_cast<LONG>(std::llround(norm_vx * 65535.0));
    out_abs_y = static_cast<LONG>(std::llround(norm_vy * 65535.0));
}

Result<void> WindowsInputInjector::send_input(const DisplayId &id, const InputEvent &event) {
    const auto bounds_opt = state_->get_display_bounds(id);
    if (!bounds_opt.has_value()) {
        return Result<void>::err("Cannot inject input; display not found: " + id);
    }
    RECT bounds = *bounds_opt;

    const auto dev_name = state_->get_display_device_name(id);
    const bool isolated_mode = dev_name.has_value() && dev_name->empty();
    const HWND target_hwnd = isolated_mode ? state_->get_display_target_window(id) : nullptr;
    if (isolated_mode) {
        if (target_hwnd == nullptr || !IsWindow(target_hwnd)) {
            return Result<void>::ok();
        }
        RECT wr{};
        if (GetWindowRect(target_hwnd, &wr)) {
            bounds = wr;
        }
    }

    INPUT input{};
    if (const auto *move = std::get_if<MouseMoveEvent>(&event)) {
        const LONG disp_w = std::max<LONG>(1, bounds.right - bounds.left);
        const LONG disp_h = std::max<LONG>(1, bounds.bottom - bounds.top);
        if (!move->relative_mode) {
            const int32_t vx = static_cast<int32_t>(std::lround(std::clamp(move->norm_x, 0.0f, 1.0f) * disp_w));
            const int32_t vy = static_cast<int32_t>(std::lround(std::clamp(move->norm_y, 0.0f, 1.0f) * disp_h));
            state_->set_virtual_cursor(id, vx, vy);
            return Result<void>::ok();
        }
        const auto cur_v = state_->get_virtual_cursor(id).value_or(POINT{disp_w / 2, disp_h / 2});
        const int32_t next_vx =
            std::clamp<int32_t>(cur_v.x + static_cast<int32_t>(std::lround(move->rel_dx)), 0, disp_w - 1);
        const int32_t next_vy =
            std::clamp<int32_t>(cur_v.y + static_cast<int32_t>(std::lround(move->rel_dy)), 0, disp_h - 1);
        state_->set_virtual_cursor(id, next_vx, next_vy);

        POINT cur_pos{};
        if (GetCursorPos(&cur_pos) && !PtInRect(&bounds, cur_pos)) {
            LONG abs_x = 0;
            LONG abs_y = 0;
            compute_virtual_desktop_coords(bounds, move->norm_x, move->norm_y, abs_x, abs_y);
            INPUT warp{};
            warp.type = INPUT_MOUSE;
            warp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            warp.mi.dx = abs_x;
            warp.mi.dy = abs_y;
            (void)SendInput(1, &warp, sizeof(INPUT));
        }
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
        input.mi.dx = static_cast<LONG>(std::lround(move->rel_dx));
        input.mi.dy = static_cast<LONG>(std::lround(move->rel_dy));
    } else if (const auto *btn = std::get_if<MouseButtonEvent>(&event)) {
        const LONG disp_w = std::max<LONG>(1, bounds.right - bounds.left);
        const LONG disp_h = std::max<LONG>(1, bounds.bottom - bounds.top);
        const int32_t vx = static_cast<int32_t>(std::lround(std::clamp(btn->norm_x, 0.0f, 1.0f) * disp_w));
        const int32_t vy = static_cast<int32_t>(std::lround(std::clamp(btn->norm_y, 0.0f, 1.0f) * disp_h));
        state_->set_virtual_cursor(id, vx, vy);
        if (isolated_mode && btn->pressed && target_hwnd != nullptr && IsWindow(target_hwnd)) {
            SetForegroundWindow(target_hwnd);
        }
        POINT saved_cursor{};
        const bool restore_cursor = (GetCursorPos(&saved_cursor) != 0) && !PtInRect(&bounds, saved_cursor);

        LONG abs_x = 0;
        LONG abs_y = 0;
        compute_virtual_desktop_coords(bounds, btn->norm_x, btn->norm_y, abs_x, abs_y);

        DWORD flag = 0;
        switch (btn->button) {
        case 1:
            flag = btn->pressed ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
            break;
        case 2:
            flag = btn->pressed ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
            break;
        case 3:
            flag = btn->pressed ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
            break;
        default:
            return Result<void>::err("Unsupported mouse button: " + std::to_string(btn->button));
        }

        input.type = INPUT_MOUSE;
        input.mi.dx = abs_x;
        input.mi.dy = abs_y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | flag;
        const UINT sent = SendInput(1, &input, sizeof(INPUT));
        if (restore_cursor) {
            SetCursorPos(saved_cursor.x, saved_cursor.y);
        }
        if (sent == 0) {
            return Result<void>::err("SendInput failed: " + format_win32_error(GetLastError()));
        }
        return Result<void>::ok();
    } else if (const auto *wheel = std::get_if<MouseWheelEvent>(&event)) {
        std::vector<INPUT> inputs;
        if (std::abs(wheel->dy) > 0.001f) {
            INPUT v_in{};
            v_in.type = INPUT_MOUSE;
            v_in.mi.dwFlags = MOUSEEVENTF_WHEEL;
            v_in.mi.mouseData = static_cast<DWORD>(std::lround(wheel->dy * static_cast<float>(WHEEL_DELTA)));
            inputs.push_back(v_in);
        }
        if (std::abs(wheel->dx) > 0.001f) {
            INPUT h_in{};
            h_in.type = INPUT_MOUSE;
            h_in.mi.dwFlags = MOUSEEVENTF_HWHEEL;
            h_in.mi.mouseData = static_cast<DWORD>(std::lround(wheel->dx * static_cast<float>(WHEEL_DELTA)));
            inputs.push_back(h_in);
        }
        if (!inputs.empty()) {
            const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
            if (sent != inputs.size()) {
                return Result<void>::err("SendInput wheel failed: " + format_win32_error(GetLastError()));
            }
        }
        return Result<void>::ok();
    } else if (const auto *key = std::get_if<KeyEvent>(&event)) {
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = static_cast<WORD>(key->scancode & 0xFF);
        input.ki.dwFlags = KEYEVENTF_SCANCODE;
        if ((key->scancode & 0xE000) != 0) {
            input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        if (!key->pressed) {
            input.ki.dwFlags |= KEYEVENTF_KEYUP;
        }
    } else {
        return Result<void>::err("Unknown input event type");
    }

    if (SendInput(1, &input, sizeof(INPUT)) != 1) {
        return Result<void>::err("SendInput failed: " + format_win32_error(GetLastError()));
    }
    return Result<void>::ok();
}

// ============================================================================
// WindowsAppLauncher (CreateProcessW + EnumWindows/SetWindowPos placement)
// ============================================================================

WindowsAppLauncher::WindowsAppLauncher(std::shared_ptr<WindowsSharedState> state, IVirtualDisplay *display_backend)
    : state_(std::move(state)), display_backend_(display_backend) {}

WindowsAppLauncher::~WindowsAppLauncher() = default;

void WindowsAppLauncher::place_process_windows_on_monitor(DWORD pid, const RECT &bounds) {
    struct PlacementContext {
        DWORD pid;
        RECT bounds;
        bool moved_any = false;
    };

    PlacementContext ctx{pid, bounds, false};
    const auto enum_proc = [](HWND hwnd, LPARAM lparam) -> BOOL {
        auto *c = reinterpret_cast<PlacementContext *>(lparam);
        DWORD win_pid = 0;
        GetWindowThreadProcessId(hwnd, &win_pid);
        if (win_pid == c->pid && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == nullptr) {
            RECT win_rect{};
            GetWindowRect(hwnd, &win_rect);
            const int cur_w = std::max<int>(100, win_rect.right - win_rect.left);
            const int cur_h = std::max<int>(100, win_rect.bottom - win_rect.top);
            const int mon_w = std::max<int>(100, c->bounds.right - c->bounds.left);
            const int mon_h = std::max<int>(100, c->bounds.bottom - c->bounds.top);
            const int dst_w = std::min(cur_w, mon_w);
            const int dst_h = std::min(cur_h, mon_h);
            const int dst_x = c->bounds.left + (mon_w - dst_w) / 2;
            const int dst_y = c->bounds.top + (mon_h - dst_h) / 2;

            SetWindowPos(hwnd, nullptr, dst_x, dst_y, dst_w, dst_h, SWP_NOZORDER | SWP_NOACTIVATE);
            c->moved_any = true;
        }
        return TRUE;
    };

    for (int attempt = 0; attempt < 30 && !ctx.moved_any; ++attempt) {
        EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&ctx));
        if (!ctx.moved_any) {
            Sleep(100);
        }
    }
}

Result<LaunchedProcess> WindowsAppLauncher::launch(const LaunchRequest &request) {
    if (request.executable.empty()) {
        return Result<LaunchedProcess>::err("Executable path cannot be empty");
    }

    const auto bounds_opt = state_->get_display_bounds(request.target_display);
    if (!bounds_opt.has_value()) {
        return Result<LaunchedProcess>::err("Target display not found: " + request.target_display);
    }

    const auto dev_name = state_->get_display_device_name(request.target_display);
    const bool isolated_mode = dev_name.has_value() && dev_name->empty();

    if (request.set_temporary_primary && !isolated_mode && display_backend_ != nullptr) {
        auto prim_res = display_backend_->set_temporary_primary(request.target_display, true);
        if (prim_res.is_err()) {
            return Result<LaunchedProcess>::err("Failed to set temporary primary before launch: " + prim_res.error());
        }
    }

    std::wstring cmdline = quote_win32_arg(utf8_to_wide(request.executable));
    for (const auto &arg : request.args) {
        cmdline.push_back(L' ');
        cmdline += quote_win32_arg(utf8_to_wide(arg));
    }

    const std::wstring work_dir = utf8_to_wide(request.working_dir);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (!isolated_mode) {
        si.dwFlags = STARTF_USEPOSITION;
        si.dwX = static_cast<DWORD>(bounds_opt->left);
        si.dwY = static_cast<DWORD>(bounds_opt->top);
    }

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, cmdline.data(), nullptr, nullptr, FALSE, CREATE_NEW_PROCESS_GROUP, nullptr,
                                   work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);

    if (!ok) {
        const DWORD err = GetLastError();
        if (request.set_temporary_primary && !isolated_mode && display_backend_ != nullptr) {
            (void)display_backend_->set_temporary_primary(request.target_display, false);
        }
        return Result<LaunchedProcess>::err("CreateProcessW failed: " + format_win32_error(err));
    }

    const DWORD pid = pi.dwProcessId;
    (void)WaitForInputIdle(pi.hProcess, 1500);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (request.set_temporary_primary && !isolated_mode) {
        std::lock_guard<std::mutex> lock(proc_mutex_);
        temp_primary_by_pid_[static_cast<uint64_t>(pid)] = request.target_display;
    }

    const RECT target_bounds = *bounds_opt;
    const DisplayId target_display = request.target_display;
    auto shared_state = state_;
    std::thread([pid, target_bounds, isolated_mode, target_display, shared_state]() {
        if (isolated_mode) {
            struct FindCtx {
                DWORD pid;
                HWND found = nullptr;
            };
            FindCtx ctx{pid, nullptr};
            const auto find_proc = [](HWND hwnd, LPARAM lparam) -> BOOL {
                auto *c = reinterpret_cast<FindCtx *>(lparam);
                DWORD win_pid = 0;
                GetWindowThreadProcessId(hwnd, &win_pid);
                const LONG ex_style = GetWindowLongW(hwnd, GWL_EXSTYLE);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                const int w = wr.right - wr.left;
                const int h = wr.bottom - wr.top;
                if (win_pid == c->pid && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == nullptr &&
                    (ex_style & WS_EX_TOOLWINDOW) == 0 && w >= 50 && h >= 50) {
                    c->found = hwnd;
                    return FALSE;
                }
                return TRUE;
            };
            for (int attempt = 0; attempt < 30 && ctx.found == nullptr; ++attempt) {
                EnumWindows(find_proc, reinterpret_cast<LPARAM>(&ctx));
                if (ctx.found == nullptr) {
                    Sleep(100);
                }
            }
            if (ctx.found != nullptr) {
                const int max_w = std::max<int>(100, target_bounds.right - target_bounds.left);
                const int max_h = std::max<int>(100, target_bounds.bottom - target_bounds.top);
                SetWindowPos(ctx.found, nullptr, 0, 0, max_w, max_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                shared_state->set_display_target_window(target_display, ctx.found, pid);
            }
        } else {
            WindowsAppLauncher::place_process_windows_on_monitor(pid, target_bounds);
        }
    }).detach();

    return Result<LaunchedProcess>::ok(LaunchedProcess{
        .pid = static_cast<uint64_t>(pid),
        .target_display = request.target_display,
        .executable = request.executable,
        .running = true,
    });
}

bool WindowsAppLauncher::is_running(uint64_t pid) const {
    if (pid == 0) {
        return false;
    }
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return false;
    }
    DWORD exit_code = 0;
    const BOOL ok = GetExitCodeProcess(h, &exit_code);
    CloseHandle(h);
    return ok != 0 && exit_code == STILL_ACTIVE;
}

Result<void> WindowsAppLauncher::terminate(uint64_t pid) {
    if (pid == 0) {
        return Result<void>::err("Invalid PID 0");
    }

    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) {
        return Result<void>::err("OpenProcess failed: " + format_win32_error(GetLastError()));
    }

    const BOOL ok = TerminateProcess(h, 0);
    const DWORD err = GetLastError();
    CloseHandle(h);

    std::optional<DisplayId> revert_display;
    {
        std::lock_guard<std::mutex> lock(proc_mutex_);
        auto it = temp_primary_by_pid_.find(pid);
        if (it != temp_primary_by_pid_.end()) {
            revert_display = it->second;
            temp_primary_by_pid_.erase(it);
        }
    }
    if (revert_display.has_value() && display_backend_ != nullptr) {
        (void)display_backend_->set_temporary_primary(*revert_display, false);
    }

    if (!ok) {
        return Result<void>::err("TerminateProcess failed: " + format_win32_error(err));
    }
    return Result<void>::ok();
}

bool WindowsStartupManager::is_supported() const { return true; }

bool WindowsStartupManager::is_enabled() const {
    constexpr const wchar_t *kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr const wchar_t *kValueName = L"v-moni";
    DWORD type = 0;
    DWORD size = 0;
    const LONG status = RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName, RRF_RT_REG_SZ, &type, nullptr, &size);
    return status == ERROR_SUCCESS && size > sizeof(wchar_t);
}

Result<void> WindowsStartupManager::set_enabled(bool enable, const std::string &executable_path,
                                                const std::vector<std::string> &args) {
    constexpr const wchar_t *kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr const wchar_t *kValueName = L"v-moni";

    HKEY key = nullptr;
    const LONG open_status =
        RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key);
    if (open_status != ERROR_SUCCESS) {
        return Result<void>::err("Failed to open HKCU Run registry key (code " + std::to_string(open_status) + ")");
    }

    if (!enable) {
        const LONG del_status = RegDeleteValueW(key, kValueName);
        RegCloseKey(key);
        if (del_status != ERROR_SUCCESS && del_status != ERROR_FILE_NOT_FOUND) {
            return Result<void>::err("Failed to remove startup registry value (code " + std::to_string(del_status) +
                                     ")");
        }
        return Result<void>::ok();
    }

    std::wstring exe_w;
    if (executable_path.empty()) {
        std::array<wchar_t, MAX_PATH> module_buf{};
        const DWORD len = GetModuleFileNameW(nullptr, module_buf.data(), static_cast<DWORD>(module_buf.size()));
        if (len > 0 && len < module_buf.size()) {
            exe_w.assign(module_buf.data(), len);
        }
    } else {
        const int needed = MultiByteToWideChar(CP_UTF8, 0, executable_path.c_str(), -1, nullptr, 0);
        if (needed > 1) {
            exe_w.resize(static_cast<size_t>(needed - 1));
            MultiByteToWideChar(CP_UTF8, 0, executable_path.c_str(), -1, exe_w.data(), needed);
        }
    }

    if (exe_w.empty()) {
        RegCloseKey(key);
        return Result<void>::err("Cannot resolve v-moni executable path for startup registration");
    }

    std::wstring cmd = L"\"" + exe_w + L"\"";
    for (const auto &arg : args) {
        const int needed = MultiByteToWideChar(CP_UTF8, 0, arg.c_str(), -1, nullptr, 0);
        if (needed > 1) {
            std::wstring arg_w(static_cast<size_t>(needed - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, arg.c_str(), -1, arg_w.data(), needed);
            cmd += L" \"" + arg_w + L"\"";
        }
    }

    const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    const LONG set_status =
        RegSetValueExW(key, kValueName, 0, REG_SZ, reinterpret_cast<const BYTE *>(cmd.c_str()), bytes);
    RegCloseKey(key);
    if (set_status != ERROR_SUCCESS) {
        return Result<void>::err("Failed to write startup registry value (code " + std::to_string(set_status) + ")");
    }
    return Result<void>::ok();
}

} // namespace vmoni::win32

namespace vmoni {

PlatformBackend create_platform_backend() {
    auto shared = std::make_shared<win32::WindowsSharedState>();
    auto display = std::make_unique<win32::WindowsVirtualDisplay>(shared);
    auto *display_raw = display.get();
    auto capture = std::make_unique<win32::WindowsFrameCapture>(shared);
    auto input = std::make_unique<win32::WindowsInputInjector>(shared);
    auto launcher = std::make_unique<win32::WindowsAppLauncher>(shared, display_raw);
    auto startup = std::make_unique<win32::WindowsStartupManager>();

    return PlatformBackend{
        .display = std::move(display),
        .capture = std::move(capture),
        .input = std::move(input),
        .launcher = std::move(launcher),
        .startup = std::move(startup),
    };
}

} // namespace vmoni

#endif // _WIN32
