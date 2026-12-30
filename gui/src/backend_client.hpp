#pragma once

#include <bamboo/json/json.hpp>

#include <array>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nitrosense {

inline constexpr std::array<int, 10> kEagleGeqFreqs = {
    32, 64, 125, 250, 500, 1000, 2000, 4000, 8000, 16000
};

struct DmiInfo {
    std::string vendor;
    std::string product;
    std::string board;
    std::string bios;
};

struct PowerInfo {
    std::optional<bool> ac_online;
    std::optional<int> battery_pct;
    std::string battery_status;
    std::optional<bool> battery_boost;
};

struct FanState {
    std::string mode = "auto";
    std::optional<int> cpu_pct;
    std::optional<int> gpu_pct;
};

struct SensorReadings {
    std::optional<double> cpu_temp_c;
    std::optional<double> gpu_temp_c;
    std::optional<double> sys_temp_c;
    std::optional<int> cpu_fan_rpm;
    std::optional<int> gpu_fan_rpm;
};

struct GpuInfo {
    std::string pci_id;
    std::string name;
    std::optional<int> temp_c;
    std::optional<int> util_pct;
    std::optional<int> graphics_mhz;
    std::optional<int> memory_mhz;
    std::optional<double> power_w;
    std::optional<double> power_limit_w;
    bool power_limit_writable = false;
    std::optional<double> power_default_w;
    std::optional<double> power_min_w;
    std::optional<double> power_max_w;
    std::optional<int> core_offset_mhz;
    std::optional<int> mem_offset_mhz;
};

struct DaemonLiveInfo {
    bool connected = false;
    bool fan_curve_enabled = false;
    bool gpu_oc_enabled = false;
    bool game_mode_enabled = false;
    bool game_mode_active = false;
    std::string detected_game;
};

struct HardwareStatus {
    bool valid = false;
    std::string error;
    std::string backend = "none";
    std::string sysfs_path;
    DmiInfo dmi;
    PowerInfo power;
    std::string current_profile;
    std::vector<std::string> supported_profiles;
    FanState fan;
    SensorReadings sensors;
    std::map<std::string, std::string> features;
    GpuInfo gpu;
    DaemonLiveInfo daemon;
};

struct CurvePoint {
    int temp_c = 50;
    int speed_pct = 40;
};

struct FanCurveConfig {
    bool enabled = false;
    int hysteresis_c = 3;
    std::array<CurvePoint, 6> cpu_points = {{
        {45, 25}, {55, 35}, {65, 50}, {75, 70}, {85, 90}, {92, 100}
    }};
    std::array<CurvePoint, 6> gpu_points = {{
        {45, 20}, {55, 35}, {65, 55}, {75, 75}, {82, 95}, {88, 100}
    }};
};

struct GameModeConfig {
    bool enabled = false;
    bool detect_gamemode = true;
    std::string game_profile = "performance";
    std::string game_fan_mode = "auto";
    std::string game_dts_mode;
    std::string watched_processes_csv =
        "gamescope, wine64-preloader, cs2, dota2, cyberpunk2077, eldenring, witcher3, gta5, rdr2";
};

struct GpuOcIniEntry {
    int core_mhz = 0;
    int mem_mhz = 0;
};

struct DaemonConfig {
    FanCurveConfig fan_curve;
    bool gpu_oc_enabled = false;
    bool gpu_oc_sync = true;
    std::optional<double> gpu_power_limit_w;
    std::optional<GpuOcIniEntry> performance_ini_oc;
    GameModeConfig game_mode;
};

struct DtsStatus {
    std::string mode = "off";
    bool service_running = false;
    bool bass_boost = true;
    bool dialog = false;
    bool eq_enabled = false;
    std::array<int, 10> eq_bands = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    std::string target_sink;
};

struct ActionResult {
    bool ok = false;
    std::string message;
};

struct TelemetryHistory {
    static constexpr std::size_t kMaxSamples = 60;

    std::deque<std::optional<double>> cpu_temp;
    std::deque<std::optional<double>> gpu_temp;
    std::deque<std::optional<double>> sys_temp;
    std::deque<std::optional<double>> cpu_rpm;
    std::deque<std::optional<double>> gpu_rpm;

    TelemetryHistory();
    void push(const SensorReadings& s);
};

class BackendClient {
public:
    BackendClient();

    HardwareStatus fetch_status();
    std::optional<DaemonConfig> fetch_config(const std::string& pci_id);
    DtsStatus fetch_dts_status();

    ActionResult set_profile(const std::string& profile);
    ActionResult set_fan_auto();
    ActionResult set_fan_max();
    ActionResult set_fan_custom(int cpu_pct, int gpu_pct);
    ActionResult set_fan_curve(const FanCurveConfig& cfg);
    ActionResult set_feature(const std::string& attr, const std::string& value);
    ActionResult set_kb_backlight(int mode, int speed, int brightness, int direction,
                                  int r, int g, int b);
    ActionResult set_gpu_control(bool oc_sync, std::optional<double> power_limit_w,
                                 std::optional<int> core_mhz, std::optional<int> mem_mhz,
                                 bool reset);
    ActionResult apply_gpu_ini_oc();
    ActionResult set_game_mode(const GameModeConfig& cfg);
    ActionResult set_dts(const std::string& mode, bool bass_boost, bool dialog,
                         bool eq_enabled, const std::array<int, 10>& bands);

    // GUI user preferences persisted in ~/.config/nitrosense/gui-state.json
    struct GuiPrefs {
        bool dark_theme = true;
    };
    static GuiPrefs load_gui_prefs();
    static void save_gui_prefs(const GuiPrefs& prefs);

    // Single-instance raise protocol for physical Nitro key
    static std::string gui_socket_path();
    static bool try_raise_existing_instance();

private:
    std::optional<bamboo::json::Value> ipc_call(const bamboo::json::Value& req,
                                                int timeout_ms = 2500);
    HardwareStatus read_sysfs_fallback();
    ActionResult write_sysfs_direct(const std::string& rel_path, const std::string& value);
    std::string detect_sysfs_root(std::string& backend_name) const;
    std::string find_ctl_command() const;

    std::string m_socket_path = "/run/nitrosensed.sock";
};

} // namespace nitrosense
