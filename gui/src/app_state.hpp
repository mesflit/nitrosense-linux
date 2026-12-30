#pragma once

#include "backend_client.hpp"
#include "theme.hpp"

#include <bamboo/canvas/Canvas2D.hpp>
#include <bamboo/core/app.hpp>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace nitrosense {

enum class NavTab : int {
    Home = 0,
    Fan = 1,
    Monitor = 2,
    Audio = 3,
    System = 4,
};

struct BannerState {
    bool visible = true;
    bool is_error = false;
    std::string text = "Donanım sensörleri ve WMI durumu okunuyor...";
};

class AppState {
public:
    AppState();
    ~AppState();

    // Lifecycle for live interactive desktop window
    void start_background_services();
    void stop_background_services();

    // Synchronously load a single snapshot (useful for headless verification & startup)
    void refresh_now_sync();

    // Called on the UI thread periodically to pick up background updates and repaint
    bool consume_dirty_and_sync_ui(bamboo::Ui& ui);

    // User actions (executed off the UI thread so WebGPU stays responsive)
    void trigger_refresh();
    void toggle_theme(bamboo::Ui& ui);
    void set_tab(NavTab tab);
    void dismiss_banner();
    void set_banner(const std::string& text, bool is_error);

    void select_profile(const std::string& profile);
    void set_fan_mode(const std::string& mode);
    void apply_custom_fan();
    void save_fan_curve();
    void toggle_fan_curve(bool enabled);

    void toggle_monitoring_pause();
    void toggle_gpu_oc_sync(bool enabled);
    void apply_gpu_ini_oc();
    void apply_gpu_custom();
    void reset_gpu_oc();

    void select_dts_mode(const std::string& mode);
    void update_dts_options();
    void apply_dts_eq();
    void reset_dts_eq();

    void save_game_mode();
    void toggle_feature(const std::string& attr, bool on);
    void set_usb_charging(const std::string& cutoff);
    void set_gpu_mux_mode(const std::string& mode_idx);
    void apply_kb_backlight(const std::string& hex_color);

    // Read-only state for declarative view
    NavTab active_tab = NavTab::Home;
    bool dark_theme = true;
    bool monitoring_paused = false;
    bool initial_load_done = false;
    bool config_loaded = false;
    int focused_nav_index = -1; // keyboard focus indicator

    BannerState banner;
    HardwareStatus hw;
    DaemonConfig cfg;
    DtsStatus dts;
    TelemetryHistory history;

    // Local interactive draft values (protected from polling overwrites by dirty flags)
    int custom_cpu_fan = 50;
    int custom_gpu_fan = 50;
    bool custom_fan_dirty = false;

    FanCurveConfig draft_curve;
    bool fan_curve_dirty = false;

    bool draft_gpu_sync = false;
    int draft_gpu_power_w = 60;
    int draft_gpu_core_mhz = 0;
    int draft_gpu_mem_mhz = 0;
    bool gpu_dirty = false;

    bool draft_dts_bass = true;
    bool draft_dts_dialog = false;
    bool draft_dts_eq = false;
    std::array<int, 10> draft_eq_bands = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    bool eq_dirty = false;

    GameModeConfig draft_game_mode;
    bool game_mode_dirty = false;

    int kb_mode = 0;
    int kb_brightness = 100;
    int kb_speed = 4;
    std::string kb_color_hex = "#c81024";

    // Reusable Canvas2D instances (retained-scene GPU cached)
    std::shared_ptr<bamboo::canvas::Canvas2D> gauge_cpu_temp;
    std::shared_ptr<bamboo::canvas::Canvas2D> gauge_gpu_temp;
    std::shared_ptr<bamboo::canvas::Canvas2D> gauge_sys_temp;
    std::shared_ptr<bamboo::canvas::Canvas2D> gauge_cpu_fan;
    std::shared_ptr<bamboo::canvas::Canvas2D> gauge_gpu_fan;
    std::shared_ptr<bamboo::canvas::Canvas2D> chart_temps;
    std::shared_ptr<bamboo::canvas::Canvas2D> chart_fans;
    std::shared_ptr<bamboo::canvas::Canvas2D> canvas_fan_curve;

    void redraw_canvases();

    // Pending window raise request from single-instance Nitro key socket
    std::atomic<bool> raise_requested{false};

private:
    void poll_loop();
    void raise_socket_loop();
    void apply_snapshot_locked(const HardwareStatus& next_hw,
                               const std::optional<DaemonConfig>& next_cfg,
                               const DtsStatus& next_dts);
    void run_async(std::function<ActionResult(BackendClient&)> fn,
                   std::function<void()> on_ok_ui = {});

    BackendClient m_client;
    std::mutex m_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_dirty{true};
    std::atomic<bool> m_poll_now{false};

    // Pending snapshots from background thread
    bool m_has_pending_snapshot = false;
    HardwareStatus m_pending_hw;
    std::optional<DaemonConfig> m_pending_cfg;
    DtsStatus m_pending_dts;

    bool m_has_pending_banner = false;
    BannerState m_pending_banner;
    std::vector<std::function<void()>> m_pending_ui_callbacks;

    std::thread m_poll_thread;
    std::thread m_raise_thread;
};

} // namespace nitrosense
