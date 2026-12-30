#include "app_state.hpp"
#include "backend_client.hpp"
#include "theme.hpp"
#include "views.hpp"

#include <bamboo/bamboo.hpp>

#include <memory>

using namespace bamboo;

int main() {
    if (nitrosense::BackendClient::try_raise_existing_instance()) {
        return 0;
    }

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
