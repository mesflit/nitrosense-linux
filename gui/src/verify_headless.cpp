#include "app_state.hpp"
#include "theme.hpp"
#include "views.hpp"

#include <bamboo/bamboo.hpp>
#include <bamboo/core/embedded.hpp>
#include <bamboo/platform/desktop/IconImage.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool save_rgba_png(const std::string& path, const std::vector<std::uint8_t>& rgba,
                   int width, int height) {
    bamboo::desktop::IconBitmap bmp;
    bmp.width = width;
    bmp.height = height;
    bmp.rgba = rgba;
    std::vector<std::uint8_t> png;
    std::string err;
    if (!bamboo::desktop::encode_png_bitmap(bmp, png, &err)) {
        std::cerr << "PNG encode failed for " << path << ": " << err << "\n";
        return false;
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return out.good();
}

} // namespace

int main(int argc, char** argv) {
    const std::string out_dir = (argc > 1) ? argv[1] : "/tmp/nitrosense-verify";
    fs::create_directories(out_dir);

    auto app = std::make_shared<nitrosense::AppState>();
    app->refresh_now_sync();

    // Seed a few realistic rolling samples from the real current sensor reading so
    // live charts visibly verify line rendering during offscreen snapshot check.
    for (int i = 0; i < 12; ++i) {
        if (app->hw.valid) app->history.push(app->hw.sensors);
    }

    auto render_screen = [&](const std::string& filename, nitrosense::NavTab tab,
                             bool dark, int w, int h) -> bool {
        app->active_tab = tab;
        app->dark_theme = dark;
        app->redraw_canvases();

        auto emb = bamboo::Embedded::offscreen(
            nitrosense::make_bamboo_theme(dark),
            [app](bamboo::Ui& ui) { return nitrosense::build_root_view(ui, *app); });
        if (!emb) {
            std::cerr << "Embedded::offscreen failed for " << filename << "\n";
            return false;
        }
        auto rgba = emb->render(w, h);
        if (rgba.empty()) {
            std::cerr << "Empty framebuffer for " << filename << "\n";
            return false;
        }
        const std::string full = out_dir + "/" + filename;
        if (!save_rgba_png(full, rgba, w, h)) return false;
        std::cout << "Rendered " << full << " (" << w << "x" << h << ")\n";
        return true;
    };

    bool ok = true;
    ok &= render_screen("01_home_dark.png",    nitrosense::NavTab::Home,    true,  1140, 740);
    ok &= render_screen("02_fan_dark.png",     nitrosense::NavTab::Fan,     true,  1140, 740);
    ok &= render_screen("03_monitor_dark.png", nitrosense::NavTab::Monitor, true,  1140, 740);
    ok &= render_screen("04_audio_dark.png",   nitrosense::NavTab::Audio,   true,  1140, 740);
    ok &= render_screen("05_system_dark.png",  nitrosense::NavTab::System,  true,  1140, 740);
    ok &= render_screen("06_home_light.png",   nitrosense::NavTab::Home,    false, 1140, 740);
    ok &= render_screen("07_home_narrow.png",  nitrosense::NavTab::Home,    true,   860, 580);

    // Interactive click-through verification on offscreen WebGPU instance (R-35)
    {
        app->active_tab = nitrosense::NavTab::Home;
        app->dark_theme = true;
        app->monitoring_paused = false;
        app->set_banner("Test bildirimi", false);
        auto emb = bamboo::Embedded::offscreen(
            nitrosense::make_bamboo_theme(true),
            [app](bamboo::Ui& ui) { return nitrosense::build_root_view(ui, *app); });

        auto click_at = [&](float x, float y) {
            (void)emb->render(1140, 740);
            emb->set_pointer(x, y);
            emb->set_mouse_down(true);
            (void)emb->render(1140, 740);
            emb->set_mouse_down(false);
            (void)emb->render(1140, 740);
        };

        // Dismiss top banner ("Kapat" button near top right)
        click_at(1078.0f, 38.0f);
        std::cout << "Click banner dismiss -> visible=" << app->banner.visible << "\n";

        // Sidebar navigation tabs 2..5 and back to 1
        click_at(112.0f, 224.0f); // Fan Kontrolü
        std::cout << "Click nav Fan -> tab=" << static_cast<int>(app->active_tab) << "\n";
        click_at(112.0f, 276.0f); // İzleme ve GPU
        std::cout << "Click nav Monitor -> tab=" << static_cast<int>(app->active_tab) << "\n";
        // Click Pause chart button on Monitor page (top right)
        click_at(1045.0f, 35.0f);
        std::cout << "Click Monitor pause -> paused=" << app->monitoring_paused << "\n";
        click_at(1045.0f, 35.0f);
        std::cout << "Click Monitor resume -> paused=" << app->monitoring_paused << "\n";

        click_at(112.0f, 328.0f); // Ses (DTS:X)
        std::cout << "Click nav Audio -> tab=" << static_cast<int>(app->active_tab) << "\n";
        click_at(112.0f, 380.0f); // Sistem ve Pil
        std::cout << "Click nav System -> tab=" << static_cast<int>(app->active_tab) << "\n";

        // Toggle theme button at bottom of sidebar (Dark -> Light -> Dark)
        click_at(112.0f, 706.0f);
        std::cout << "Click theme toggle -> dark=" << app->dark_theme << "\n";
        click_at(112.0f, 706.0f);
        std::cout << "Click theme toggle back -> dark=" << app->dark_theme << "\n";

        click_at(112.0f, 172.0f); // Back to Ana Sayfa
        std::cout << "Click nav Home -> tab=" << static_cast<int>(app->active_tab) << "\n";
    }

    return ok ? 0 : 1;
}
