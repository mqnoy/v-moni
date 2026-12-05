#include "core/version.hpp"
#include "platform/interfaces.hpp"
#include "ui/app_ui.hpp"

#include <SDL3/SDL.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

volatile std::sig_atomic_t g_signal_received = 0;

void handle_termination_signal(int signum) { g_signal_received = signum; }

class SdlSessionGuard {
  public:
    explicit SdlSessionGuard(bool initialized) : initialized_(initialized) {}
    ~SdlSessionGuard() {
        if (initialized_) {
            SDL_Quit();
        }
    }

    SdlSessionGuard(const SdlSessionGuard &) = delete;
    SdlSessionGuard &operator=(const SdlSessionGuard &) = delete;

  private:
    bool initialized_ = false;
};

class DisplayCleanupGuard {
  public:
    explicit DisplayCleanupGuard(vmoni::PlatformBackend &backend) : backend_(backend) {}
    ~DisplayCleanupGuard() {
        if (backend_.display) {
            auto res = backend_.display->destroy_all_displays();
            if (!res.is_ok()) {
                std::fprintf(stderr, "[v-moni] Warning: cleanup destroy_all_displays failed: %s\n",
                             res.error().c_str());
            }
        }
    }

    DisplayCleanupGuard(const DisplayCleanupGuard &) = delete;
    DisplayCleanupGuard &operator=(const DisplayCleanupGuard &) = delete;

  private:
    vmoni::PlatformBackend &backend_;
};

} // namespace

int main(int argc, char **argv) {
    vmoni::ui::AppLaunchOptions launch_options{};
    if (argc > 0 && argv[0] != nullptr && argv[0][0] != '\0') {
        std::error_code ec;
        const auto canon = std::filesystem::weakly_canonical(argv[0], ec);
        launch_options.executable_path = (!ec && !canon.empty()) ? canon.string() : std::string(argv[0]);
    }

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            const std::string_view ver = vmoni::version();
            std::printf("v-moni %.*s\n", static_cast<int>(ver.size()), ver.data());
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf("v-moni — Cross-platform GPU-accelerated virtual monitor\n"
                        "Usage: vmoni [--version] [--help] [--autostart] [--config <path>]\n");
            return 0;
        }
        if (std::strcmp(argv[i], "--autostart") == 0) {
            launch_options.autostart = true;
        } else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            launch_options.config_path = argv[++i];
        }
    }

    std::signal(SIGINT, handle_termination_signal);
    std::signal(SIGTERM, handle_termination_signal);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "[v-moni] Failed to initialize SDL3: %s\n", SDL_GetError());
        return 1;
    }
    SdlSessionGuard sdl_guard(true);

    vmoni::PlatformBackend backend = vmoni::create_platform_backend();
    DisplayCleanupGuard display_cleanup(backend);

    vmoni::ui::AppUI app_ui(backend, std::move(launch_options));
    if (!app_ui.init()) {
        std::fprintf(stderr, "[v-moni] Failed to initialize UI: %s\n", SDL_GetError());
        return 1;
    }

    while (app_ui.is_running() && g_signal_received == 0) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            app_ui.handle_event(event);
        }

        if (g_signal_received != 0 || !app_ui.is_running()) {
            break;
        }

        app_ui.update();
        app_ui.render();

        // Keep latency minimal when interactive viewers are active; save CPU when idle.
        SDL_Delay(app_ui.has_active_viewers() ? 1 : 8);
    }

    if (g_signal_received != 0) {
        std::fprintf(stderr, "[v-moni] Signal %d received, cleaning up virtual displays...\n",
                     static_cast<int>(g_signal_received));
    }

    app_ui.shutdown();
    return 0;
}
