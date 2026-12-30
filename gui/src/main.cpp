#include "app_state.hpp"
#include "backend_client.hpp"
#include "theme.hpp"
#include "views.hpp"

#include <bamboo/bamboo.hpp>

#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <memory>
#include <string>

using namespace bamboo;

namespace {

// BamboUI's Linux backend currently expects an X11/XWayland GLFW platform;
// running under native Wayland causes a SIGSEGV inside Xlib/Dawn surface
// paths. Prefer X11/XWayland automatically (discovering /tmp/.X11-unix/X*
// if DISPLAY is unset) unless the user explicitly sets NITROSENSE_WAYLAND=1.
void configure_glfw_platform() {
    const char* force_wl = std::getenv("NITROSENSE_WAYLAND");
    if (force_wl && std::strcmp(force_wl, "1") == 0) return;

    const char* display = std::getenv("DISPLAY");
    if (!display || !*display) {
        std::error_code ec;
        if (std::filesystem::exists("/tmp/.X11-unix", ec)) {
            for (const auto& entry : std::filesystem::directory_iterator("/tmp/.X11-unix", ec)) {
                const std::string name = entry.path().filename().string();
                if (name.size() >= 2 && name[0] == 'X') {
                    const std::string disp = ":" + name.substr(1);
                    setenv("DISPLAY", disp.c_str(), 1);
                    display = std::getenv("DISPLAY");
                    break;
                }
            }
        }
    }
    if (!display || !*display) return;

    using GlfwInitHintFn = void (*)(int, int);
    auto* init_hint = reinterpret_cast<GlfwInitHintFn>(dlsym(RTLD_DEFAULT, "glfwInitHint"));
    if (init_hint) {
        constexpr int kGlfwPlatform = 0x00050003;
        constexpr int kGlfwPlatformX11 = 0x00060004;
        init_hint(kGlfwPlatform, kGlfwPlatformX11);
    }
}

} // namespace

int main() {
    if (nitrosense::BackendClient::try_raise_existing_instance()) {
        return 0;
    }

    configure_glfw_platform();

    auto app = std::make_shared<nitrosense::AppState>();
    app->start_background_services();

    WindowOptions options;
    options.title = "NitroSense Linux";
    options.width = 1140;
    options.height = 740;
    options.native_titlebar = true;
    options.size_limits = WindowSizeLimits{860, 580, 0, 0};
    options.app.app_id = "io.github.mesflit.nitrosense";
    options.app.wm_class = "nitrosense";
    options.app.desktop.name = "NitroSense Linux";
    options.app.icon.name = "nitrosense";
    options.app.icon.svg = std::string(nitrosense::kNitroBrandSvg);

    bool hooks_installed = false;

    const int rc = App::run(
        options, nitrosense::make_bamboo_theme(app->dark_theme),
        [app, &hooks_installed](Ui& ui) -> Element {
            if (!hooks_installed) {
                hooks_installed = true;
                nitrosense::register_global_shortcuts(ui, *app);

                // Periodic UI-thread pump to pick up background poller & raise events
                std::shared_ptr<std::function<void()>> pump =
                    std::make_shared<std::function<void()>>();
                *pump = [&ui, app, pump]() {
                    app->consume_dirty_and_sync_ui(ui);
                    ui.schedule_after(0.15f, *pump);
                };
                ui.schedule_after(0.05f, *pump);
            }
            return nitrosense::build_root_view(ui, *app);
        });

    app->stop_background_services();
    return rc;
}
