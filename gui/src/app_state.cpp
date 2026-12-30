#include "app_state.hpp"
#include "charts.hpp"

#include <bamboo/components/colorpicker/ColorPickerLogic.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace nitrosense {

AppState::AppState() {
    auto prefs = BackendClient::load_gui_prefs();
    dark_theme = prefs.dark_theme;

    gauge_cpu_temp   = std::make_shared<bamboo::canvas::Canvas2D>();
    gauge_gpu_temp   = std::make_shared<bamboo::canvas::Canvas2D>();
    gauge_sys_temp   = std::make_shared<bamboo::canvas::Canvas2D>();
    gauge_cpu_fan    = std::make_shared<bamboo::canvas::Canvas2D>();
    gauge_gpu_fan    = std::make_shared<bamboo::canvas::Canvas2D>();
    chart_temps      = std::make_shared<bamboo::canvas::Canvas2D>();
    chart_fans       = std::make_shared<bamboo::canvas::Canvas2D>();
    canvas_fan_curve = std::make_shared<bamboo::canvas::Canvas2D>();

    redraw_canvases();
}

AppState::~AppState() {
    stop_background_services();
}

void AppState::start_background_services() {
    if (m_running.exchange(true)) return;
    m_poll_now.store(true);
    m_poll_thread = std::thread([this] { poll_loop(); });
    m_raise_thread = std::thread([this] { raise_socket_loop(); });
}

void AppState::stop_background_services() {
    if (!m_running.exchange(false)) return;
    if (m_poll_thread.joinable()) m_poll_thread.join();
    if (m_raise_thread.joinable()) m_raise_thread.join();
    std::error_code ec;
    fs::remove(BackendClient::gui_socket_path(), ec);
}

void AppState::refresh_now_sync() {
    HardwareStatus st = m_client.fetch_status();
    std::optional<DaemonConfig> next_cfg;
    if (!config_loaded) {
        next_cfg = m_client.fetch_config(st.gpu.pci_id);
    }
    DtsStatus next_dts = m_client.fetch_dts_status();
    std::lock_guard<std::mutex> lock(m_mutex);
    apply_snapshot_locked(st, next_cfg, next_dts);
    redraw_canvases();
    m_dirty.store(true);
}

void AppState::poll_loop() {
    BackendClient poller;
    bool loaded_cfg_once = false;
    while (m_running.load()) {
        HardwareStatus st = poller.fetch_status();
        std::optional<DaemonConfig> next_cfg;
        if (!loaded_cfg_once && st.valid) {
            next_cfg = poller.fetch_config(st.gpu.pci_id);
            if (next_cfg) loaded_cfg_once = true;
        }
        DtsStatus next_dts = poller.fetch_dts_status();

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pending_hw = std::move(st);
            if (next_cfg) m_pending_cfg = std::move(next_cfg);
            m_pending_dts = std::move(next_dts);
            m_has_pending_snapshot = true;
        }
        m_dirty.store(true);

        // Sleep up to 1200ms in 50ms slices so explicit triggers respond immediately
        for (int i = 0; i < 24 && m_running.load(); ++i) {
            if (m_poll_now.exchange(false)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
}

void AppState::raise_socket_loop() {
    const std::string spath = BackendClient::gui_socket_path();
    try {
        fs::create_directories(fs::path(spath).parent_path());
        std::error_code ec;
        fs::remove(spath, ec);
    } catch (...) {}

    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) return;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (spath.size() >= sizeof(addr.sun_path)) {
        close(srv);
        return;
    }
    std::strncpy(addr.sun_path, spath.c_str(), sizeof(addr.sun_path) - 1);
    if (bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(srv, 4) != 0) {
        close(srv);
        return;
    }

    struct timeval tv{0, 250000};
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    while (m_running.load()) {
        int conn = accept(srv, nullptr, nullptr);
        if (conn < 0) continue;
        char buf[64];
        (void)recv(conn, buf, sizeof(buf), 0);
        close(conn);
        raise_requested.store(true);
        m_poll_now.store(true);
        m_dirty.store(true);
    }
    close(srv);
}

void AppState::apply_snapshot_locked(const HardwareStatus& next_hw,
                                     const std::optional<DaemonConfig>& next_cfg,
                                     const DtsStatus& next_dts) {
    hw = next_hw;
    dts = next_dts;

    if (!hw.valid) {
        banner.visible = true;
        banner.is_error = true;
        banner.text = hw.error.empty()
                          ? "NitroSense donanım sürücüsü algılanamadı."
                          : hw.error;
    } else if (!initial_load_done) {
        initial_load_done = true;
        banner.visible = false;
    }

    if (hw.valid && !monitoring_paused) {
        history.push(hw.sensors);
    }

    if (!custom_fan_dirty && hw.fan.cpu_pct && hw.fan.gpu_pct) {
        if (hw.fan.mode == "custom") {
            custom_cpu_fan = *hw.fan.cpu_pct;
            custom_gpu_fan = *hw.fan.gpu_pct;
        }
    }

    if (next_cfg.has_value()) {
        cfg = *next_cfg;
        config_loaded = true;
        if (!fan_curve_dirty) {
            draft_curve = cfg.fan_curve;
        }
        if (!gpu_dirty) {
            draft_gpu_sync = cfg.gpu_oc_enabled && cfg.gpu_oc_sync;
        }
        if (!game_mode_dirty) {
            draft_game_mode = cfg.game_mode;
        }
    }

    if (hw.daemon.connected && !fan_curve_dirty) {
        draft_curve.enabled = hw.daemon.fan_curve_enabled;
    }

    if (!gpu_dirty && !hw.gpu.name.empty()) {
        if (hw.gpu.power_limit_w) {
            draft_gpu_power_w = static_cast<int>(std::lround(*hw.gpu.power_limit_w));
        }
        if (hw.gpu.core_offset_mhz) draft_gpu_core_mhz = *hw.gpu.core_offset_mhz;
        if (hw.gpu.mem_offset_mhz) draft_gpu_mem_mhz = *hw.gpu.mem_offset_mhz;
    }

    if (!eq_dirty) {
        draft_dts_bass = dts.bass_boost;
        draft_dts_dialog = dts.dialog;
        draft_dts_eq = dts.eq_enabled;
        draft_eq_bands = dts.eq_bands;
    }
}

bool AppState::consume_dirty_and_sync_ui(bamboo::Ui& ui) {
    bool changed = m_dirty.exchange(false);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_has_pending_snapshot) {
            apply_snapshot_locked(m_pending_hw, m_pending_cfg, m_pending_dts);
            m_has_pending_snapshot = false;
            m_pending_cfg.reset();
            changed = true;
        }
        if (m_has_pending_banner) {
            banner = m_pending_banner;
            m_has_pending_banner = false;
            changed = true;
        }
        for (auto& cb : m_pending_ui_callbacks) {
            if (cb) cb();
            changed = true;
        }
        m_pending_ui_callbacks.clear();
    }

    if (raise_requested.exchange(false)) {
        ui.window_restore();
        changed = true;
    }

    if (changed) {
        redraw_canvases();
        ui.request_repaint();
    }
    return changed;
}

void AppState::redraw_canvases() {
    const NitroPalette p = get_palette(dark_theme);

    render_telemetry_gauge(*gauge_cpu_temp, 144.0f, 134.0f, "CPU",
                           hw.sensors.cpu_temp_c, "°C", 105.0, p.chart_cpu, p);
    render_telemetry_gauge(*gauge_gpu_temp, 144.0f, 134.0f, "GPU",
                           hw.sensors.gpu_temp_c, "°C", 100.0, p.chart_gpu, p);
    render_telemetry_gauge(*gauge_sys_temp, 144.0f, 134.0f, "Sistem",
                           hw.sensors.sys_temp_c, "°C", 90.0, p.chart_sys, p);
    render_telemetry_gauge(*gauge_cpu_fan, 144.0f, 134.0f, "CPU Fan",
                           hw.sensors.cpu_fan_rpm ? std::optional<double>(*hw.sensors.cpu_fan_rpm) : std::nullopt,
                           "RPM", 8000.0, p.chart_cpu, p);
    render_telemetry_gauge(*gauge_gpu_fan, 144.0f, 134.0f, "GPU Fan",
                           hw.sensors.gpu_fan_rpm ? std::optional<double>(*hw.sensors.gpu_fan_rpm) : std::nullopt,
                           "RPM", 8000.0, p.chart_gpu, p);

    render_live_chart(*chart_temps, 824.0f, 186.0f, "Sıcaklıklar (°C)", "°C", 100.0,
                      {
                          {"CPU", p.chart_cpu, &history.cpu_temp},
                          {"GPU", p.chart_gpu, &history.gpu_temp},
                          {"Sistem", p.chart_sys, &history.sys_temp},
                      },
                      p);

    render_live_chart(*chart_fans, 824.0f, 186.0f, "Fan Devri (RPM)", " RPM", 8000.0,
                      {
                          {"CPU Fan", p.chart_cpu, &history.cpu_rpm},
                          {"GPU Fan", p.chart_gpu, &history.gpu_rpm},
                      },
                      p);

    render_fan_curve_canvas(*canvas_fan_curve, 824.0f, 198.0f, draft_curve,
                            hw.sensors.cpu_temp_c, hw.sensors.gpu_temp_c, p);
}

void AppState::run_async(std::function<ActionResult(BackendClient&)> fn,
                         std::function<void()> on_ok_ui) {
    std::thread([this, fn = std::move(fn), on_ok_ui = std::move(on_ok_ui)]() {
        BackendClient worker;
        ActionResult res = fn(worker);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pending_banner.visible = true;
            m_pending_banner.is_error = !res.ok;
            m_pending_banner.text = res.message;
            m_has_pending_banner = true;
            if (res.ok && on_ok_ui) {
                m_pending_ui_callbacks.push_back(on_ok_ui);
            }
        }
        m_poll_now.store(true);
        m_dirty.store(true);
    }).detach();
}

void AppState::trigger_refresh() {
    m_poll_now.store(true);
    m_dirty.store(true);
}

void AppState::toggle_theme(bamboo::Ui& ui) {
    dark_theme = !dark_theme;
    bamboo::Theme next = make_bamboo_theme(dark_theme);
    ui.theme() = next;
    bamboo::Theme::set(next);
    BackendClient::save_gui_prefs({dark_theme});
    redraw_canvases();
    ui.request_repaint();
}

void AppState::set_tab(NavTab tab) {
    active_tab = tab;
    m_dirty.store(true);
}

void AppState::dismiss_banner() {
    banner.visible = false;
    m_dirty.store(true);
}

void AppState::set_banner(const std::string& text, bool is_error) {
    banner.visible = true;
    banner.is_error = is_error;
    banner.text = text;
    m_dirty.store(true);
}

void AppState::select_profile(const std::string& profile) {
    run_async([profile](BackendClient& c) { return c.set_profile(profile); });
}

void AppState::set_fan_mode(const std::string& mode) {
    fan_curve_dirty = false;
    if (mode == "auto") {
        run_async([](BackendClient& c) { return c.set_fan_auto(); });
    } else if (mode == "max") {
        run_async([](BackendClient& c) { return c.set_fan_max(); });
    } else if (mode == "custom") {
        apply_custom_fan();
    }
}

void AppState::apply_custom_fan() {
    const int cpu = std::clamp(custom_cpu_fan, 0, 100);
    const int gpu = std::clamp(custom_gpu_fan, 0, 100);
    run_async([cpu, gpu](BackendClient& c) { return c.set_fan_custom(cpu, gpu); },
              [this] { custom_fan_dirty = false; });
}

void AppState::toggle_fan_curve(bool enabled) {
    draft_curve.enabled = enabled;
    save_fan_curve();
}

void AppState::save_fan_curve() {
    const FanCurveConfig snap = draft_curve;
    run_async([snap](BackendClient& c) { return c.set_fan_curve(snap); },
              [this] { fan_curve_dirty = false; });
}

void AppState::toggle_monitoring_pause() {
    monitoring_paused = !monitoring_paused;
    m_dirty.store(true);
}

void AppState::toggle_gpu_oc_sync(bool enabled) {
    draft_gpu_sync = enabled;
    run_async([enabled](BackendClient& c) {
        return c.set_gpu_control(enabled, std::nullopt, std::nullopt, std::nullopt, false);
    });
}

void AppState::apply_gpu_ini_oc() {
    run_async([](BackendClient& c) { return c.apply_gpu_ini_oc(); },
              [this] { gpu_dirty = false; });
}

void AppState::apply_gpu_custom() {
    const bool sync = draft_gpu_sync;
    const int core = std::clamp(draft_gpu_core_mhz, -200, 250);
    const int mem = std::clamp(draft_gpu_mem_mhz, -500, 600);
    const std::optional<double> pwr = hw.gpu.power_limit_writable
                                          ? std::optional<double>(draft_gpu_power_w)
                                          : std::nullopt;
    run_async([sync, pwr, core, mem](BackendClient& c) {
        return c.set_gpu_control(sync, pwr, core, mem, false);
    }, [this] { gpu_dirty = false; });
}

void AppState::reset_gpu_oc() {
    const bool sync = draft_gpu_sync;
    run_async([sync](BackendClient& c) {
        return c.set_gpu_control(sync, std::nullopt, std::nullopt, std::nullopt, true);
    }, [this] {
        gpu_dirty = false;
        draft_gpu_core_mhz = 0;
        draft_gpu_mem_mhz = 0;
    });
}

void AppState::select_dts_mode(const std::string& mode) {
    const bool bass = draft_dts_bass;
    const bool dialog = draft_dts_dialog;
    const bool eq = draft_dts_eq;
    const auto bands = draft_eq_bands;
    run_async([mode, bass, dialog, eq, bands](BackendClient& c) {
        return c.set_dts(mode, bass, dialog, eq, bands);
    });
}

void AppState::update_dts_options() {
    const std::string mode = dts.mode.empty() ? "off" : dts.mode;
    const bool bass = draft_dts_bass;
    const bool dialog = draft_dts_dialog;
    const bool eq = draft_dts_eq;
    const auto bands = draft_eq_bands;
    run_async([mode, bass, dialog, eq, bands](BackendClient& c) {
        return c.set_dts(mode, bass, dialog, eq, bands);
    });
}

void AppState::apply_dts_eq() {
    draft_dts_eq = true;
    const std::string mode = (dts.mode.empty() || dts.mode == "off") ? "custom" : dts.mode;
    const bool bass = draft_dts_bass;
    const bool dialog = draft_dts_dialog;
    const auto bands = draft_eq_bands;
    run_async([mode, bass, dialog, bands](BackendClient& c) {
        return c.set_dts(mode, bass, dialog, true, bands);
    }, [this] { eq_dirty = false; });
}

void AppState::reset_dts_eq() {
    draft_eq_bands.fill(0);
    eq_dirty = false;
    const std::string mode = dts.mode.empty() ? "off" : dts.mode;
    const bool bass = draft_dts_bass;
    const bool dialog = draft_dts_dialog;
    const bool eq = draft_dts_eq;
    const auto bands = draft_eq_bands;
    run_async([mode, bass, dialog, eq, bands](BackendClient& c) {
        return c.set_dts(mode, bass, dialog, eq, bands);
    });
}

void AppState::save_game_mode() {
    const GameModeConfig snap = draft_game_mode;
    run_async([snap](BackendClient& c) { return c.set_game_mode(snap); },
              [this] { game_mode_dirty = false; });
}

void AppState::toggle_feature(const std::string& attr, bool on) {
    run_async([attr, on](BackendClient& c) {
        return c.set_feature(attr, on ? "1" : "0");
    });
}

void AppState::set_usb_charging(const std::string& cutoff) {
    run_async([cutoff](BackendClient& c) {
        return c.set_feature("usb_charging", cutoff);
    });
}

void AppState::set_gpu_mux_mode(const std::string& mode_idx) {
    run_async([mode_idx](BackendClient& c) {
        return c.set_feature("gpu_mode", mode_idx);
    });
}

void AppState::apply_kb_backlight(const std::string& hex_color) {
    kb_color_hex = hex_color;
    bamboo::colorpicker::logic::Rgb rgb{0.78, 0.06, 0.14};
    bamboo::colorpicker::logic::hex_to_rgb(hex_color, rgb);
    const int r = static_cast<int>(std::lround(std::clamp(rgb.r, 0.0, 1.0) * 255.0));
    const int g = static_cast<int>(std::lround(std::clamp(rgb.g, 0.0, 1.0) * 255.0));
    const int b = static_cast<int>(std::lround(std::clamp(rgb.b, 0.0, 1.0) * 255.0));
    const int mode = kb_mode;
    const int speed = kb_speed;
    const int bright = kb_brightness;
    run_async([mode, speed, bright, r, g, b](BackendClient& c) {
        return c.set_kb_backlight(mode, speed, bright, 1, r, g, b);
    });
}

} // namespace nitrosense
