#include "backend_client.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace nitrosense {

namespace {

using bamboo::json::Value;

Value j_str(std::string s) {
    Value v;
    v.kind = Value::Kind::String;
    v.string = std::move(s);
    return v;
}

Value j_num(double n) {
    Value v;
    v.kind = Value::Kind::Number;
    v.number = n;
    return v;
}

Value j_bool(bool b) {
    Value v;
    v.kind = Value::Kind::Bool;
    v.boolean = b;
    return v;
}

Value j_obj() {
    Value v;
    v.kind = Value::Kind::Object;
    return v;
}

Value j_arr() {
    Value v;
    v.kind = Value::Kind::Array;
    return v;
}

std::string as_str(const Value* v, const std::string& fallback = "") {
    if (!v) return fallback;
    if (v->kind == Value::Kind::String) return v->string;
    if (v->kind == Value::Kind::Number) {
        std::ostringstream os;
        os << v->number;
        return os.str();
    }
    if (v->kind == Value::Kind::Bool) return v->boolean ? "1" : "0";
    return fallback;
}

std::optional<double> as_double(const Value* v) {
    if (!v || v->kind != Value::Kind::Number) return std::nullopt;
    return v->number;
}

std::optional<int> as_int(const Value* v) {
    if (!v || v->kind != Value::Kind::Number) return std::nullopt;
    return static_cast<int>(std::llround(v->number));
}

std::optional<bool> as_bool(const Value* v) {
    if (!v || v->kind != Value::Kind::Bool) return std::nullopt;
    return v->boolean;
}

std::string trim(std::string s) {
    auto not_ws = [](unsigned char c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; };
    while (!s.empty() && !not_ws(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && !not_ws(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::optional<std::string> read_file_trimmed(const fs::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    return trim(ss.str());
}

std::string home_dir() {
    const char* h = std::getenv("HOME");
    return (h && *h) ? std::string(h) : std::string("/tmp");
}

std::string run_capture(const std::vector<std::string>& argv, int* exit_code = nullptr) {
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        if (exit_code) *exit_code = -1;
        return {};
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        if (exit_code) *exit_code = -1;
        return {};
    }
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        std::vector<char*> cargs;
        cargs.reserve(argv.size() + 1);
        for (const auto& s : argv) cargs.push_back(const_cast<char*>(s.c_str()));
        cargs.push_back(nullptr);
        execvp(cargs[0], cargs.data());
        _exit(127);
    }
    close(pipefd[1]);
    std::string output;
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
        output.append(buf, static_cast<std::size_t>(n));
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (exit_code) {
        *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
    return output;
}

std::string op_mode_to_name(int raw) {
    switch (raw) {
        case 0: return "quiet";
        case 1: return "balanced";
        case 4: return "performance";
        case 5: return "turbo";
        case 6: return "eco";
        default: return "mode_" + std::to_string(raw);
    }
}

int name_to_op_mode(const std::string& name) {
    if (name == "quiet") return 0;
    if (name == "balanced") return 1;
    if (name == "performance") return 4;
    if (name == "turbo") return 5;
    if (name == "eco") return 6;
    return -1;
}

std::string pp_to_name(const std::string& pp) {
    if (pp == "low-power") return "eco";
    if (pp == "quiet") return "quiet";
    if (pp == "balanced") return "balanced";
    if (pp == "balanced-performance") return "performance";
    if (pp == "performance") return "turbo";
    return pp;
}

std::string name_to_pp(const std::string& name) {
    if (name == "eco") return "low-power";
    if (name == "quiet") return "quiet";
    if (name == "balanced") return "balanced";
    if (name == "performance") return "balanced-performance";
    if (name == "turbo") return "performance";
    return name;
}

} // namespace

TelemetryHistory::TelemetryHistory() {
    cpu_temp.assign(kMaxSamples, std::nullopt);
    gpu_temp.assign(kMaxSamples, std::nullopt);
    sys_temp.assign(kMaxSamples, std::nullopt);
    cpu_rpm.assign(kMaxSamples, std::nullopt);
    gpu_rpm.assign(kMaxSamples, std::nullopt);
}

void TelemetryHistory::push(const SensorReadings& s) {
    auto append = [](std::deque<std::optional<double>>& q, std::optional<double> v) {
        q.push_back(v);
        while (q.size() > kMaxSamples) q.pop_front();
    };
    append(cpu_temp, s.cpu_temp_c);
    append(gpu_temp, s.gpu_temp_c);
    append(sys_temp, s.sys_temp_c);
    append(cpu_rpm, s.cpu_fan_rpm ? std::optional<double>(*s.cpu_fan_rpm) : std::nullopt);
    append(gpu_rpm, s.gpu_fan_rpm ? std::optional<double>(*s.gpu_fan_rpm) : std::nullopt);
}

BackendClient::BackendClient() = default;

std::optional<Value> BackendClient::ipc_call(const Value& req, int timeout_ms) {
    if (!fs::exists(m_socket_path)) return std::nullopt;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return std::nullopt;

    struct timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (m_socket_path.size() >= sizeof(addr.sun_path)) {
        close(fd);
        return std::nullopt;
    }
    std::strncpy(addr.sun_path, m_socket_path.c_str(), sizeof(addr.sun_path) - 1);

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return std::nullopt;
    }

    const std::string payload = bamboo::json::stringify(req);
    std::size_t sent = 0;
    while (sent < payload.size()) {
        ssize_t n = send(fd, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            close(fd);
            return std::nullopt;
        }
        sent += static_cast<std::size_t>(n);
    }

    std::string raw;
    char buf[8192];
    while (true) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<std::size_t>(n));
    }
    close(fd);

    if (raw.empty()) return std::nullopt;
    return bamboo::json::parse(raw);
}

std::string BackendClient::detect_sysfs_root(std::string& backend_name) const {
    if (fs::exists("/sys/devices/platform/nitrosense")) {
        backend_name = "nitrosense_wmi";
        return "/sys/devices/platform/nitrosense";
    }
    if (fs::exists("/sys/devices/platform/acer-wmi/nitro_sense")) {
        backend_name = "linuwu_sense";
        return "/sys/devices/platform/acer-wmi/nitro_sense";
    }
    backend_name = "none";
    return {};
}

HardwareStatus BackendClient::read_sysfs_fallback() {
    HardwareStatus st;
    std::string backend;
    const std::string root_str = detect_sysfs_root(backend);
    st.backend = backend;
    st.sysfs_path = root_str;
    if (backend == "none") {
        st.valid = false;
        st.error = "NitroSense veya Acer WMI sürücüsü bulunamadı. Önce sudo ./install.sh ile nitrosense_wmi modülünü yükleyin.";
        return st;
    }

    const fs::path root(root_str);
    st.valid = true;

    // DMI
    st.dmi.vendor = read_file_trimmed("/sys/class/dmi/id/sys_vendor").value_or("Acer");
    st.dmi.product = read_file_trimmed("/sys/class/dmi/id/product_name").value_or("Acer Nitro");
    st.dmi.board = read_file_trimmed("/sys/class/dmi/id/board_name").value_or("");
    st.dmi.bios = read_file_trimmed("/sys/class/dmi/id/bios_version").value_or("");

    // Power
    if (backend == "nitrosense_wmi") {
        if (auto v = read_file_trimmed(root / "ac_status")) {
            st.power.ac_online = (*v == "1");
        }
    }
    if (fs::exists("/sys/class/power_supply")) {
        for (const auto& entry : fs::directory_iterator("/sys/class/power_supply")) {
            auto typ = read_file_trimmed(entry.path() / "type");
            if (!typ) continue;
            if (*typ == "Mains" && !st.power.ac_online) {
                st.power.ac_online = (read_file_trimmed(entry.path() / "online").value_or("0") == "1");
            } else if (*typ == "Battery" && !st.power.battery_pct) {
                if (auto cap = read_file_trimmed(entry.path() / "capacity")) {
                    try { st.power.battery_pct = std::stoi(*cap); } catch (...) {}
                }
                st.power.battery_status = read_file_trimmed(entry.path() / "status").value_or("");
            }
        }
    }
    if (auto boost = read_file_trimmed(root / "battery_boost")) {
        st.power.battery_boost = (*boost == "1");
    }

    // Profiles
    if (backend == "nitrosense_wmi") {
        if (auto op = read_file_trimmed(root / "operation_mode")) {
            try { st.current_profile = op_mode_to_name(std::stoi(*op)); } catch (...) {}
        }
        if (auto sup = read_file_trimmed(root / "supported_profiles")) {
            try {
                unsigned long mask = std::stoul(*sup, nullptr, 0);
                const std::pair<int, const char*> bits[] = {
                    {6, "eco"}, {0, "quiet"}, {1, "balanced"}, {4, "performance"}, {5, "turbo"}
                };
                for (auto [bit, name] : bits) {
                    if (mask & (1ul << bit)) st.supported_profiles.emplace_back(name);
                }
            } catch (...) {}
        }
    }
    if (st.current_profile.empty() && fs::exists("/sys/class/platform-profile")) {
        for (const auto& entry : fs::directory_iterator("/sys/class/platform-profile")) {
            if (auto prof = read_file_trimmed(entry.path() / "profile")) {
                st.current_profile = pp_to_name(*prof);
            }
            if (st.supported_profiles.empty()) {
                if (auto ch = read_file_trimmed(entry.path() / "choices")) {
                    std::istringstream iss(*ch);
                    std::string tok;
                    while (iss >> tok) st.supported_profiles.push_back(pp_to_name(tok));
                }
            }
            break;
        }
    }

    // Fan state
    if (auto fmode = read_file_trimmed(root / "fan_mode")) {
        st.fan.mode = *fmode;
    }
    if (auto fspd = read_file_trimmed(root / "fan_speed")) {
        auto comma = fspd->find(',');
        if (comma != std::string::npos) {
            try {
                st.fan.cpu_pct = std::stoi(fspd->substr(0, comma));
                st.fan.gpu_pct = std::stoi(fspd->substr(comma + 1));
            } catch (...) {}
        }
    }

    // HWMON sensors
    fs::path hwmon_base = (backend == "nitrosense_wmi")
                              ? (root / "hwmon")
                              : fs::path("/sys/devices/platform/acer-wmi/hwmon");
    if (fs::exists(hwmon_base)) {
        for (const auto& entry : fs::directory_iterator(hwmon_base)) {
            if (entry.path().filename().string().rfind("hwmon", 0) != 0) continue;
            for (int i = 1; i <= 4; ++i) {
                auto tpath = entry.path() / ("temp" + std::to_string(i) + "_input");
                if (auto raw = read_file_trimmed(tpath)) {
                    auto lbl = read_file_trimmed(entry.path() / ("temp" + std::to_string(i) + "_label"));
                    std::string name = lbl.value_or(i == 1 ? "CPU" : (i == 2 ? "GPU" : "System"));
                    try {
                        double c = std::round(std::stod(*raw) / 100.0) / 10.0;
                        if (name == "CPU") st.sensors.cpu_temp_c = c;
                        else if (name == "GPU") st.sensors.gpu_temp_c = c;
                        else if (name == "System") st.sensors.sys_temp_c = c;
                    } catch (...) {}
                }
                auto fpath = entry.path() / ("fan" + std::to_string(i) + "_input");
                if (auto raw = read_file_trimmed(fpath)) {
                    auto lbl = read_file_trimmed(entry.path() / ("fan" + std::to_string(i) + "_label"));
                    std::string name = lbl.value_or(i == 1 ? "CPU Fan" : "GPU Fan");
                    try {
                        int rpm = std::stoi(*raw);
                        if (name == "CPU Fan") st.sensors.cpu_fan_rpm = rpm;
                        else if (name == "GPU Fan") st.sensors.gpu_fan_rpm = rpm;
                    } catch (...) {}
                }
            }
            break;
        }
    }

    // Features
    const char* attrs[] = {
        "battery_limiter", "battery_calibration", "usb_charging",
        "backlight_timeout", "lcd_overdrive", "boot_animation_sound",
        "win_key_lock", "dgpu_mux_supported", "gpu_mode",
        "supported_sensors", "last_event"
    };
    for (const char* attr : attrs) {
        if (auto v = read_file_trimmed(root / attr)) {
            st.features[attr] = *v;
        }
    }

    return st;
}

HardwareStatus BackendClient::fetch_status() {
    Value req = j_obj();
    req.object["cmd"] = j_str("status");
    req.object["include_gpu"] = j_bool(true);

    auto resp = ipc_call(req, 2500);
    if (!resp || !as_bool(resp->get("ok")).value_or(false)) {
        return read_sysfs_fallback();
    }

    const Value* data = resp->get("data");
    if (!data || data->kind != Value::Kind::Object) {
        return read_sysfs_fallback();
    }

    HardwareStatus st;
    st.valid = true;
    st.daemon.connected = true;
    st.backend = as_str(data->get("backend"), "nitrosense_wmi");
    st.sysfs_path = as_str(data->get("sysfs_path"));

    if (const Value* dmi = data->get("dmi")) {
        st.dmi.vendor = as_str(dmi->get("vendor"));
        st.dmi.product = as_str(dmi->get("product"));
        st.dmi.board = as_str(dmi->get("board"));
        st.dmi.bios = as_str(dmi->get("bios"));
    }

    if (const Value* pwr = data->get("power")) {
        st.power.ac_online = as_bool(pwr->get("ac_online"));
        st.power.battery_pct = as_int(pwr->get("battery_pct"));
        st.power.battery_status = as_str(pwr->get("battery_status"));
        st.power.battery_boost = as_bool(pwr->get("battery_boost"));
    }

    if (const Value* prof = data->get("profile")) {
        st.current_profile = as_str(prof->get("current"));
        if (const Value* sup = prof->get("supported"); sup && sup->kind == Value::Kind::Array) {
            for (const auto& item : sup->array) {
                st.supported_profiles.push_back(as_str(&item));
            }
        }
    }

    if (const Value* fan = data->get("fan")) {
        st.fan.mode = as_str(fan->get("mode"), "auto");
        st.fan.cpu_pct = as_int(fan->get("cpu_pct"));
        st.fan.gpu_pct = as_int(fan->get("gpu_pct"));
    }

    if (const Value* sens = data->get("sensors")) {
        if (const Value* temps = sens->get("temps_c")) {
            st.sensors.cpu_temp_c = as_double(temps->get("CPU"));
            st.sensors.gpu_temp_c = as_double(temps->get("GPU"));
            st.sensors.sys_temp_c = as_double(temps->get("System"));
        }
        if (const Value* fans = sens->get("fans_rpm")) {
            st.sensors.cpu_fan_rpm = as_int(fans->get("CPU Fan"));
            st.sensors.gpu_fan_rpm = as_int(fans->get("GPU Fan"));
        }
    }

    if (const Value* feats = data->get("features"); feats && feats->kind == Value::Kind::Object) {
        for (const auto& [k, v] : feats->object) {
            st.features[k] = as_str(&v);
        }
    }

    if (const Value* gpu = data->get("gpu"); gpu && gpu->kind == Value::Kind::Object) {
        st.gpu.pci_id = as_str(gpu->get("pci_id"));
        st.gpu.name = as_str(gpu->get("name"));
        st.gpu.temp_c = as_int(gpu->get("temp_c"));
        st.gpu.util_pct = as_int(gpu->get("gpu_util_pct"));
        st.gpu.graphics_mhz = as_int(gpu->get("graphics_mhz"));
        st.gpu.memory_mhz = as_int(gpu->get("memory_mhz"));
        st.gpu.power_w = as_double(gpu->get("power_w"));
        st.gpu.power_limit_w = as_double(gpu->get("power_limit_w"));
        st.gpu.power_limit_writable = as_bool(gpu->get("power_limit_writable")).value_or(false);
        st.gpu.power_default_w = as_double(gpu->get("power_default_w"));
        st.gpu.power_min_w = as_double(gpu->get("power_min_w"));
        st.gpu.power_max_w = as_double(gpu->get("power_max_w"));
        st.gpu.core_offset_mhz = as_int(gpu->get("core_offset_mhz"));
        st.gpu.mem_offset_mhz = as_int(gpu->get("mem_offset_mhz"));
    }

    if (const Value* d = data->get("daemon"); d && d->kind == Value::Kind::Object) {
        st.daemon.fan_curve_enabled = as_bool(d->get("fan_curve_enabled")).value_or(false);
        st.daemon.gpu_oc_enabled = as_bool(d->get("gpu_oc_enabled")).value_or(false);
        st.daemon.game_mode_enabled = as_bool(d->get("game_mode_enabled")).value_or(false);
        st.daemon.game_mode_active = as_bool(d->get("game_mode_active")).value_or(false);
        st.daemon.detected_game = as_str(d->get("detected_game"));
    }

    return st;
}

std::optional<DaemonConfig> BackendClient::fetch_config(const std::string& pci_id) {
    Value req = j_obj();
    req.object["cmd"] = j_str("get_config");
    auto resp = ipc_call(req, 2000);

    const Value* cfg_root = nullptr;
    std::optional<Value> file_parsed;
    if (resp && as_bool(resp->get("ok")).value_or(false)) {
        cfg_root = resp->get("config");
    } else {
        for (const char* path : {"/etc/nitrosense/config.json", "config/anv15-41.json"}) {
            if (auto txt = read_file_trimmed(path)) {
                file_parsed = bamboo::json::parse(*txt);
                if (file_parsed) {
                    cfg_root = &(*file_parsed);
                    break;
                }
            }
        }
    }
    if (!cfg_root || cfg_root->kind != Value::Kind::Object) return std::nullopt;

    DaemonConfig out;
    if (const Value* fc = cfg_root->get("fan_curve")) {
        out.fan_curve.enabled = as_bool(fc->get("enabled")).value_or(false);
        out.fan_curve.hysteresis_c = as_int(fc->get("hysteresis_c")).value_or(3);
        auto parse_pts = [](const Value* arr, std::array<CurvePoint, 6>& dst) {
            if (!arr || arr->kind != Value::Kind::Array) return;
            for (std::size_t i = 0; i < std::min<std::size_t>(6, arr->array.size()); ++i) {
                const auto& pair = arr->array[i];
                if (pair.kind == Value::Kind::Array && pair.array.size() >= 2) {
                    dst[i].temp_c = as_int(&pair.array[0]).value_or(dst[i].temp_c);
                    dst[i].speed_pct = as_int(&pair.array[1]).value_or(dst[i].speed_pct);
                }
            }
        };
        parse_pts(fc->get("cpu_points"), out.fan_curve.cpu_points);
        parse_pts(fc->get("gpu_points"), out.fan_curve.gpu_points);
    }

    if (const Value* oc = cfg_root->get("gpu_oc")) {
        out.gpu_oc_enabled = as_bool(oc->get("enabled")).value_or(false);
        out.gpu_oc_sync = as_bool(oc->get("sync_with_profile")).value_or(true);
        out.gpu_power_limit_w = as_double(oc->get("power_limit_w"));
        if (!pci_id.empty()) {
            if (const Value* tbl = oc->get("pci_profiles")) {
                if (const Value* dev = tbl->get(pci_id)) {
                    if (const Value* perf = dev->get("performance")) {
                        GpuOcIniEntry e;
                        e.core_mhz = as_int(perf->get("core_mhz")).value_or(0);
                        e.mem_mhz = as_int(perf->get("mem_mhz")).value_or(0);
                        out.performance_ini_oc = e;
                    }
                }
            }
        }
    }

    if (const Value* gm = cfg_root->get("game_mode")) {
        out.game_mode.enabled = as_bool(gm->get("enabled")).value_or(false);
        out.game_mode.detect_gamemode = as_bool(gm->get("detect_gamemode")).value_or(true);
        out.game_mode.game_profile = as_str(gm->get("game_profile"), "performance");
        out.game_mode.game_fan_mode = as_str(gm->get("game_fan_mode"), "auto");
        out.game_mode.game_dts_mode = as_str(gm->get("game_dts_mode"), "");
        if (const Value* procs = gm->get("watched_processes"); procs && procs->kind == Value::Kind::Array) {
            std::string csv;
            for (std::size_t i = 0; i < procs->array.size(); ++i) {
                if (i > 0) csv += ", ";
                csv += as_str(&procs->array[i]);
            }
            out.game_mode.watched_processes_csv = csv;
        }
    }

    return out;
}

std::string BackendClient::find_ctl_command() const {
    if (fs::exists("/usr/local/bin/nitrosensectl")) return "/usr/local/bin/nitrosensectl";
    if (fs::exists("/usr/local/lib/nitrosense/nitrosensectl.py")) {
        return "/usr/local/lib/nitrosense/nitrosensectl.py";
    }
    // Check relative to executable or current repo
    char exe_buf[4096];
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len > 0) {
        exe_buf[len] = '\0';
        fs::path p = fs::path(exe_buf).parent_path();
        for (int up = 0; up < 4; ++up) {
            fs::path cand = p / "userspace" / "nitrosensectl.py";
            if (fs::exists(cand)) return cand.string();
            p = p.parent_path();
        }
    }
    if (fs::exists("userspace/nitrosensectl.py")) return "userspace/nitrosensectl.py";
    return "nitrosensectl";
}

DtsStatus BackendClient::fetch_dts_status() {
    DtsStatus st;
    fs::path state_path = fs::path(home_dir()) / ".config" / "nitrosense" / "dts-state.json";
    if (auto txt = read_file_trimmed(state_path)) {
        if (auto parsed = bamboo::json::parse(*txt)) {
            st.mode = as_str(parsed->get("mode"), "off");
            st.bass_boost = as_bool(parsed->get("bass_boost")).value_or(true);
            st.dialog = as_bool(parsed->get("dialog")).value_or(false);
            st.eq_enabled = as_bool(parsed->get("eq_enabled")).value_or(false);
            st.target_sink = as_str(parsed->get("custom_target"), "");
            if (const Value* arr = parsed->get("eq_bands"); arr && arr->kind == Value::Kind::Array) {
                for (std::size_t i = 0; i < std::min<std::size_t>(10, arr->array.size()); ++i) {
                    st.eq_bands[i] = std::clamp(as_int(&arr->array[i]).value_or(0), -12, 12);
                }
            }
        }
    }

    int rc = -1;
    run_capture({"systemctl", "--user", "is-active", "--quiet", "nitrosense-dts.service"}, &rc);
    st.service_running = (rc == 0);
    if (!st.service_running) st.mode = "off";
    return st;
}

ActionResult BackendClient::write_sysfs_direct(const std::string& rel_path,
                                               const std::string& value) {
    std::string backend;
    const std::string root = detect_sysfs_root(backend);
    if (backend == "none") {
        return {false, "Donanım sürücüsü yüklü değil (nitrosense_wmi bulunamadı)."};
    }
    fs::path target = fs::path(root) / rel_path;
    if (!fs::exists(target)) {
        return {false, "Bu özellik mevcut sürücüde desteklenmiyor: " + rel_path};
    }
    std::ofstream out(target);
    if (!out.is_open()) {
        return {false, "Yazma izni yok. nitrosensed servisini başlatın veya wheel grubu udev kuralını yükleyin."};
    }
    out << value << "\n";
    out.flush();
    if (!out.good()) {
        return {false, "Donanım yazma hatası (" + rel_path + ")."};
    }
    return {true, "Güncellendi."};
}

ActionResult BackendClient::set_profile(const std::string& profile) {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_profile");
    req.object["profile"] = j_str(profile);
    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) {
            return {true, "Çalışma modu '" + profile + "' olarak ayarlandı."};
        }
        return {false, "İşlem reddedildi: " + as_str(resp->get("error"), "bilinmeyen hata")};
    }
    std::string backend;
    detect_sysfs_root(backend);
    if (backend == "nitrosense_wmi") {
        int code = name_to_op_mode(profile);
        if (code >= 0) return write_sysfs_direct("operation_mode", std::to_string(code));
    }
    if (fs::exists("/sys/class/platform-profile")) {
        for (const auto& entry : fs::directory_iterator("/sys/class/platform-profile")) {
            std::ofstream out(entry.path() / "profile");
            if (out.is_open()) {
                out << name_to_pp(profile) << "\n";
                if (out.good()) return {true, "Çalışma modu güncellendi."};
            }
            break;
        }
    }
    return {false, "Profil değiştirilemedi (nitrosensed servisini başlatın)."};
}

ActionResult BackendClient::set_fan_auto() {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_fan");
    req.object["mode"] = j_str("auto");
    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) return {true, "Fanlar Otomatik moda alındı."};
        return {false, as_str(resp->get("error"), "Fan modu değiştirilemedi.")};
    }
    auto r = write_sysfs_direct("fan_speed", "0,0");
    if (r.ok) r.message = "Fanlar Otomatik moda alındı.";
    return r;
}

ActionResult BackendClient::set_fan_max() {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_fan");
    req.object["mode"] = j_str("max");
    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) return {true, "Fanlar Maksimum hıza alındı."};
        return {false, as_str(resp->get("error"), "Fan modu değiştirilemedi.")};
    }
    auto r = write_sysfs_direct("fan_speed", "100,100");
    if (r.ok) r.message = "Fanlar Maksimum hıza alındı.";
    return r;
}

ActionResult BackendClient::set_fan_custom(int cpu_pct, int gpu_pct) {
    cpu_pct = std::clamp(cpu_pct, 0, 100);
    gpu_pct = std::clamp(gpu_pct, 0, 100);
    Value req = j_obj();
    req.object["cmd"] = j_str("set_fan");
    req.object["mode"] = j_str("custom");
    req.object["cpu"] = j_num(cpu_pct);
    req.object["gpu"] = j_num(gpu_pct);
    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) {
            return {true, "Özel fan hızları uygulandı: CPU %" + std::to_string(cpu_pct) +
                              ", GPU %" + std::to_string(gpu_pct) + "."};
        }
        return {false, as_str(resp->get("error"), "Özel fan hızı uygulanamadı.")};
    }
    auto r = write_sysfs_direct("fan_speed", std::to_string(cpu_pct) + "," + std::to_string(gpu_pct));
    if (r.ok) {
        r.message = "Özel fan hızları uygulandı: CPU %" + std::to_string(cpu_pct) +
                    ", GPU %" + std::to_string(gpu_pct) + ".";
    }
    return r;
}

ActionResult BackendClient::set_fan_curve(const FanCurveConfig& cfg) {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_fan_curve");
    req.object["enabled"] = j_bool(cfg.enabled);
    req.object["hysteresis_c"] = j_num(std::clamp(cfg.hysteresis_c, 1, 15));

    Value cpu_arr = j_arr();
    for (const auto& pt : cfg.cpu_points) {
        Value p = j_arr();
        p.array.push_back(j_num(std::clamp(pt.temp_c, 30, 100)));
        p.array.push_back(j_num(std::clamp(pt.speed_pct, 20, 100)));
        cpu_arr.array.push_back(std::move(p));
    }
    Value gpu_arr = j_arr();
    for (const auto& pt : cfg.gpu_points) {
        Value p = j_arr();
        p.array.push_back(j_num(std::clamp(pt.temp_c, 30, 100)));
        p.array.push_back(j_num(std::clamp(pt.speed_pct, 20, 100)));
        gpu_arr.array.push_back(std::move(p));
    }
    req.object["cpu_points"] = std::move(cpu_arr);
    req.object["gpu_points"] = std::move(gpu_arr);

    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) {
            return {true, cfg.enabled
                              ? "Sıcaklığa göre fan eğrisi etkinleştirildi ve kaydedildi."
                              : "Fan eğrisi devre dışı bırakıldı (fanlar Oto moda döndü)."};
        }
        return {false, "Fan eğrisi kaydedilemedi: " + as_str(resp->get("error"), "bilinmeyen hata")};
    }
    return {false, "Fan eğrisi için nitrosensed servisi çalışıyor olmalıdır."};
}

ActionResult BackendClient::set_feature(const std::string& attr, const std::string& value) {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_feature");
    req.object["attr"] = j_str(attr);
    req.object["value"] = j_str(value);
    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) {
            return {true, "Donanım ayarı güncellendi: " + attr + " = " + value};
        }
        return {false, "Ayar reddedildi: " + as_str(resp->get("error"), "bilinmeyen hata")};
    }
    auto r = write_sysfs_direct(attr, value);
    if (r.ok) r.message = "Donanım ayarı güncellendi: " + attr + " = " + value;
    return r;
}

ActionResult BackendClient::set_kb_backlight(int mode, int speed, int brightness, int direction,
                                             int r, int g, int b) {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_kb");
    req.object["mode"] = j_num(mode);
    req.object["speed"] = j_num(speed);
    req.object["brightness"] = j_num(brightness);
    req.object["direction"] = j_num(direction);
    req.object["r"] = j_num(r);
    req.object["g"] = j_num(g);
    req.object["b"] = j_num(b);
    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) {
            return {true, "Klavye arka ışığı efekti EC WMI üzerine gönderildi."};
        }
        return {false, "Klavye efekti gönderilemedi: " + as_str(resp->get("error"), "hata")};
    }
    std::ostringstream os;
    os << mode << ' ' << speed << ' ' << brightness << ' ' << direction << ' '
       << r << ' ' << g << ' ' << b;
    auto res = write_sysfs_direct("kb_backlight_mode", os.str());
    if (res.ok) res.message = "Klavye arka ışığı efekti gönderildi.";
    return res;
}

ActionResult BackendClient::set_gpu_control(bool oc_sync, std::optional<double> power_limit_w,
                                            std::optional<int> core_mhz, std::optional<int> mem_mhz,
                                            bool reset) {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_gpu_control");
    req.object["enabled"] = j_bool(oc_sync);
    req.object["sync_with_profile"] = j_bool(oc_sync);
    if (reset) {
        req.object["reset"] = j_bool(true);
    } else {
        if (core_mhz) req.object["core_mhz"] = j_num(*core_mhz);
        if (mem_mhz) req.object["mem_mhz"] = j_num(*mem_mhz);
        if (power_limit_w) req.object["power_limit_w"] = j_num(*power_limit_w);
    }
    if (auto resp = ipc_call(req, 3500)) {
        bool ok = as_bool(resp->get("ok")).value_or(false);
        std::string msg = as_str(resp->get("message"));
        if (msg.empty()) msg = as_str(resp->get("error"), ok ? "GPU ayarları uygulandı." : "GPU ayarı başarısız.");
        return {ok, msg};
    }
    return {false, "GPU saat offseti ve güç limiti için nitrosensed servisi çalışıyor olmalıdır."};
}

ActionResult BackendClient::apply_gpu_ini_oc() {
    Value req = j_obj();
    req.object["cmd"] = j_str("gpu_oc_apply");
    if (auto resp = ipc_call(req, 3500)) {
        bool ok = as_bool(resp->get("ok")).value_or(false);
        std::string msg = as_str(resp->get("message"));
        if (msg.empty()) msg = as_str(resp->get("error"), ok ? "Nitro INI OC uygulandı." : "Nitro INI OC uygulanamadı.");
        return {ok, msg};
    }
    return {false, "Nitro INI OC için nitrosensed servisine ulaşılamadı."};
}

ActionResult BackendClient::set_game_mode(const GameModeConfig& cfg) {
    Value req = j_obj();
    req.object["cmd"] = j_str("set_game_mode");
    req.object["enabled"] = j_bool(cfg.enabled);
    req.object["detect_gamemode"] = j_bool(cfg.detect_gamemode);
    req.object["game_profile"] = j_str(cfg.game_profile);
    req.object["game_fan_mode"] = j_str(cfg.game_fan_mode);
    req.object["game_dts_mode"] = j_str(cfg.game_dts_mode);

    Value procs = j_arr();
    std::stringstream ss(cfg.watched_processes_csv);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        tok = trim(tok);
        if (!tok.empty()) procs.array.push_back(j_str(tok));
    }
    req.object["watched_processes"] = std::move(procs);

    if (auto resp = ipc_call(req)) {
        if (as_bool(resp->get("ok")).value_or(false)) {
            return {true, "Oyun Algılama Otomasyonu ayarları kaydedildi."};
        }
        return {false, "Oyun otomasyonu kaydedilemedi: " + as_str(resp->get("error"), "hata")};
    }
    return {false, "Oyun otomasyonu için nitrosensed servisine ulaşılamadı."};
}

ActionResult BackendClient::set_dts(const std::string& mode, bool bass_boost, bool dialog,
                                    bool eq_enabled, const std::array<int, 10>& bands) {
    const std::string ctl = find_ctl_command();
    std::vector<std::string> argv;
    if (ctl.size() >= 3 && ctl.substr(ctl.size() - 3) == ".py") {
        argv.push_back("python3");
    }
    argv.push_back(ctl);
    argv.push_back("audio");
    argv.push_back(mode);
    argv.push_back("--bass");
    argv.push_back(bass_boost ? "on" : "off");
    argv.push_back("--dialog");
    argv.push_back(dialog ? "on" : "off");
    argv.push_back("--eq");
    argv.push_back(eq_enabled ? "on" : "off");

    std::ostringstream bss;
    for (std::size_t i = 0; i < bands.size(); ++i) {
        if (i > 0) bss << ',';
        bss << bands[i];
    }
    argv.push_back("--bands");
    argv.push_back(bss.str());

    int rc = -1;
    std::string out = trim(run_capture(argv, &rc));
    if (rc == 0) {
        return {true, out.empty() ? "DTS:X Ultra ses profili güncellendi." : out};
    }
    return {false, out.empty() ? "DTS:X Ultra PipeWire komutu başarısız oldu." : out};
}

BackendClient::GuiPrefs BackendClient::load_gui_prefs() {
    GuiPrefs prefs;
    fs::path p = fs::path(home_dir()) / ".config" / "nitrosense" / "gui-state.json";
    if (auto txt = read_file_trimmed(p)) {
        if (auto parsed = bamboo::json::parse(*txt)) {
            prefs.dark_theme = as_bool(parsed->get("dark_theme")).value_or(true);
        }
    }
    return prefs;
}

void BackendClient::save_gui_prefs(const GuiPrefs& prefs) {
    try {
        fs::path dir = fs::path(home_dir()) / ".config" / "nitrosense";
        fs::create_directories(dir);
        fs::path p = dir / "gui-state.json";
        Value obj = j_obj();
        obj.object["dark_theme"] = j_bool(prefs.dark_theme);
        std::ofstream out(p);
        out << bamboo::json::stringify(obj) << "\n";
    } catch (...) {}
}

std::string BackendClient::gui_socket_path() {
    const char* rt = std::getenv("XDG_RUNTIME_DIR");
    std::string base = (rt && *rt) ? std::string(rt) : ("/run/user/" + std::to_string(getuid()));
    return base + "/nitrosense-gui.sock";
}

bool BackendClient::try_raise_existing_instance() {
    const std::string spath = gui_socket_path();
    if (!fs::exists(spath)) return false;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;

    struct timeval tv{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (spath.size() >= sizeof(addr.sun_path)) {
        close(fd);
        return false;
    }
    std::strncpy(addr.sun_path, spath.c_str(), sizeof(addr.sun_path) - 1);

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        const char msg[] = "raise";
        (void)send(fd, msg, sizeof(msg) - 1, MSG_NOSIGNAL);
        close(fd);
        return true;
    }
    close(fd);
    std::error_code ec;
    fs::remove(spath, ec);
    return false;
}

} // namespace nitrosense
