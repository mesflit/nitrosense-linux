#!/usr/bin/env python3
"""
nitrosensed - Acer NitroSense Linux background daemon.

Responsibilities:
- Restores saved NitroSense settings on startup
- Monitors AC/Battery transitions and switches thermal profile automatically
- Syncs Nitro ANV15-41.ini GPU OC offsets on profile changes (opt-in)
- Runs optional software fan curve controller with hysteresis
- Serves local Unix domain socket JSON-RPC at /run/nitrosensed.sock
"""

from __future__ import annotations

import argparse
import glob
import grp
import json
import logging
import os
import pwd
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any, Optional

from nitrosense_backend import (
    NitroSenseBackend,
    NvmlController,
    detect_nvidia_pci_id,
    load_config,
)

DEFAULT_CONFIG = Path("/etc/nitrosense/config.json")
DEFAULT_SOCKET = Path("/run/nitrosensed.sock")
GUI_BIN = "/usr/local/bin/nitrosense-gui"
CTL_BIN = "/usr/local/bin/nitrosensectl"

# Linux evdev input_event (64-bit: timeval sec, usec, u16 type, u16 code, s32 value)
INPUT_EVENT_FMT = "llHHi"
INPUT_EVENT_SIZE = struct.calcsize(INPUT_EVENT_FMT)
EV_KEY = 1
EV_MSC = 4
MSC_SCAN = 4
NITRO_KEYCODES = {
    148,  # KEY_PROG1 (NitroSense hwdb & WMI mapping)
    202,  # KEY_PROG3 (legacy WMI mapping)
    425,  # KEY_PRESENTATION (default Acer hwdb fallback for scancode 0xF5)
}
NITRO_SCANCODES = {0xF5, 0xE075}
TARGET_INPUT_NAMES = (
    "at translated set 2 keyboard",
    "acer nitrosense wmi hotkeys",
    "acer wmi hotkeys",
)

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [nitrosensed] %(levelname)s: %(message)s",
)
log = logging.getLogger("nitrosensed")


def _find_graphical_user_env() -> Optional[tuple[pwd.struct_passwd, dict[str, str]]]:
    """Locate the active local desktop user session and Wayland/X11 environment."""
    candidates: list[int] = []
    try:
        out = subprocess.check_output(
            ["loginctl", "list-sessions", "--no-legend"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=2,
        )
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 4 and parts[3].startswith("seat") and parts[1].isdigit():
                uid = int(parts[1])
                if uid >= 1000 and uid not in candidates:
                    candidates.append(uid)
    except Exception:
        pass

    for runtime_dir in sorted(glob.glob("/run/user/*")):
        bn = os.path.basename(runtime_dir)
        if bn.isdigit():
            uid = int(bn)
            if uid >= 1000 and uid not in candidates:
                candidates.append(uid)

    for uid in candidates:
        runtime = Path(f"/run/user/{uid}")
        if not runtime.is_dir():
            continue
        wayland_socks = sorted(
            p.name for p in runtime.glob("wayland-*") if not p.name.endswith(".lock")
        )
        bus_sock = runtime / "bus"
        if not wayland_socks and not bus_sock.exists():
            continue
        try:
            pw = pwd.getpwuid(uid)
        except KeyError:
            continue

        env = {
            "HOME": pw.pw_dir,
            "USER": pw.pw_name,
            "LOGNAME": pw.pw_name,
            "PATH": "/usr/local/bin:/usr/bin:/bin",
            "XDG_RUNTIME_DIR": str(runtime),
            "QT_QPA_PLATFORM": "wayland;xcb",
        }
        if wayland_socks:
            env["WAYLAND_DISPLAY"] = wayland_socks[0]
        if bus_sock.exists():
            env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={bus_sock}"
        x11_socks = sorted(Path("/tmp/.X11-unix").glob("X*")) if Path("/tmp/.X11-unix").is_dir() else []
        if x11_socks:
            env["DISPLAY"] = f":{x11_socks[0].name[1:]}"
        return pw, env
    return None


_spawned_gui_procs: list[subprocess.Popen[Any]] = []


def launch_nitrosense_gui() -> None:
    """Launch or focus nitrosense-gui inside the active graphical user session."""
    # Reap any previously exited GUI helper processes
    _spawned_gui_procs[:] = [p for p in _spawned_gui_procs if p.poll() is None]

    gui_cmd = [GUI_BIN] if os.path.exists(GUI_BIN) else [
        sys.executable,
        str(Path(__file__).resolve().parent / "nitrosense_gui.py"),
    ]
    sess = _find_graphical_user_env()
    if not sess:
        log.warning("Nitro key pressed, but no active graphical user session found")
        return
    pw, env = sess
    try:
        user_groups = os.getgrouplist(pw.pw_name, pw.pw_gid)
    except Exception:
        user_groups = [pw.pw_gid]
    try:
        proc = subprocess.Popen(
            gui_cmd,
            env=env,
            user=pw.pw_uid,
            group=pw.pw_gid,
            extra_groups=user_groups,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        _spawned_gui_procs.append(proc)
        log.info("Nitro key pressed -> launched/raised nitrosense-gui for user '%s'", pw.pw_name)
    except Exception as exc:
        log.warning("Failed to launch nitrosense-gui for user '%s': %s", pw.pw_name, exc)


def _run_in_user_session(cmd: list[str], timeout: float = 5.0) -> Optional[str]:
    """Run a quick command inside the active graphical user session (e.g. PipeWire DTS control)."""
    sess = _find_graphical_user_env()
    if not sess:
        return None
    pw, env = sess
    try:
        user_groups = os.getgrouplist(pw.pw_name, pw.pw_gid)
    except Exception:
        user_groups = [pw.pw_gid]
    try:
        res = subprocess.run(
            cmd,
            env=env,
            user=pw.pw_uid,
            group=pw.pw_gid,
            extra_groups=user_groups,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
        return res.stdout.strip()
    except Exception as exc:
        log.warning("User-session command %s failed: %s", cmd, exc)
        return None


def _open_nitro_input_fds() -> list[tuple[int, str]]:
    fds: list[tuple[int, str]] = []
    for ev_path in sorted(glob.glob("/dev/input/event*")):
        ev_name = os.path.basename(ev_path)
        name_file = Path(f"/sys/class/input/{ev_name}/device/name")
        try:
            dev_name = name_file.read_text(encoding="utf-8").strip()
        except OSError:
            continue
        if dev_name.lower() in TARGET_INPUT_NAMES:
            try:
                fd = os.open(ev_path, os.O_RDONLY | os.O_NONBLOCK)
                fds.append((fd, f"{ev_path} ({dev_name})"))
            except OSError as exc:
                log.debug("Could not open %s: %s", ev_path, exc)
    return fds


def interpolate_curve(temp_c: float, points: list[list[int]]) -> int:
    if not points:
        return 0
    pts = sorted(points, key=lambda p: p[0])
    if temp_c <= pts[0][0]:
        return int(pts[0][1])
    if temp_c >= pts[-1][0]:
        return int(pts[-1][1])
    for (t0, f0), (t1, f1) in zip(pts, pts[1:]):
        if t0 <= temp_c <= t1:
            if t1 == t0:
                return int(f1)
            ratio = (temp_c - t0) / (t1 - t0)
            return int(round(f0 + ratio * (f1 - f0)))
    return int(pts[-1][1])


class NitroSenseDaemon:
    def __init__(self, config_path: Path, socket_path: Path) -> None:
        self.config_path = config_path
        self.socket_path = socket_path
        self.config = load_config(config_path)
        self.hw = NitroSenseBackend()
        self.stop_event = threading.Event()
        self.lock = threading.Lock()
        self._last_ac: Optional[bool] = None
        self._last_profile: Optional[str] = None
        self._last_curve_cpu_temp: float = 0.0
        self._last_curve_gpu_temp: float = 0.0
        self._last_curve_speeds: tuple[int, int] = (-1, -1)
        self._game_mode_active: bool = False
        self._detected_game: Optional[str] = None
        self._game_absent_ticks: int = 0
        self._pre_game_profile: Optional[str] = None
        self._pre_game_fan: Optional[str] = None
        self._pre_game_dts: Optional[str] = None

    def save_config(self) -> None:
        try:
            self.config_path.parent.mkdir(parents=True, exist_ok=True)
            tmp = self.config_path.with_suffix(".json.tmp")
            tmp.write_text(json.dumps(self.config, indent=2) + "\n", encoding="utf-8")
            os.replace(tmp, self.config_path)
        except Exception as exc:
            log.warning("Could not persist config to %s: %s", self.config_path, exc)

    def _detect_running_game(self) -> Optional[str]:
        gm = self.config.get("game_mode", {})
        if not gm.get("enabled", False):
            return None

        if gm.get("detect_gamemode", True) and shutil.which("gamemoded"):
            out = _run_in_user_session(["gamemoded", "-s"], timeout=2.0)
            if out and "is active" in out.lower():
                return "gamemoded"

        watched = [
            str(w).strip().lower()
            for w in gm.get("watched_processes", [])
            if str(w).strip()
        ]
        if not watched:
            return None

        try:
            for entry in os.scandir("/proc"):
                if not entry.name.isdigit():
                    continue
                comm_path = os.path.join(entry.path, "comm")
                try:
                    with open(comm_path, "r", encoding="utf-8", errors="ignore") as f:
                        comm = f.read().strip().lower()
                except OSError:
                    continue
                for target in watched:
                    if target in comm:
                        return comm
                if any(t in ("steam_app_", "gamescope", "wine64-preloader", "proton") for t in watched):
                    cmd_path = os.path.join(entry.path, "cmdline")
                    try:
                        with open(cmd_path, "rb") as f:
                            cmdline = f.read(512).replace(b"\x00", b" ").decode("utf-8", "ignore").lower()
                    except OSError:
                        continue
                    for target in watched:
                        if target in cmdline:
                            return target
        except OSError:
            pass
        return None

    def _set_user_dts_mode(self, mode: str) -> None:
        ctl = [CTL_BIN] if os.path.exists(CTL_BIN) else [
            sys.executable,
            str(Path(__file__).resolve().parent / "nitrosensectl.py"),
        ]
        _run_in_user_session(ctl + ["audio", mode], timeout=5.0)

    def _get_user_dts_mode(self) -> Optional[str]:
        ctl = [CTL_BIN] if os.path.exists(CTL_BIN) else [
            sys.executable,
            str(Path(__file__).resolve().parent / "nitrosensectl.py"),
        ]
        out = _run_in_user_session(ctl + ["--json", "audio", "status"], timeout=3.0)
        if not out:
            return None
        try:
            return str(json.loads(out).get("mode", "off"))
        except Exception:
            return None

    def _restore_pre_game_state(self) -> None:
        if not self._game_mode_active:
            return
        log.info("Auto Game Mode deactivated -> restoring pre-game state")
        self._game_mode_active = False
        self._detected_game = None
        if self._pre_game_profile:
            try:
                self.hw.set_profile(self._pre_game_profile)
                self._last_profile = self.hw.get_profile()
            except Exception as exc:
                log.warning("Could not restore pre-game profile: %s", exc)
        if self._pre_game_fan == "auto":
            try:
                self.hw.set_fan_auto()
            except Exception:
                pass
        if self._pre_game_dts:
            self._set_user_dts_mode(self._pre_game_dts)
        self._pre_game_profile = None
        self._pre_game_fan = None
        self._pre_game_dts = None

    def _tick_game_mode(self) -> None:
        gm = self.config.get("game_mode", {})
        if not gm.get("enabled", False):
            if self._game_mode_active:
                self._restore_pre_game_state()
            return

        detected = self._detect_running_game()
        if detected:
            self._game_absent_ticks = 0
            self._detected_game = detected
            if not self._game_mode_active:
                self._pre_game_profile = self.hw.get_profile()
                self._pre_game_fan = self.hw.get_fan_state().get("mode")
                target_dts = str(gm.get("game_dts_mode") or "").strip()
                if target_dts:
                    self._pre_game_dts = self._get_user_dts_mode()
                self._game_mode_active = True

                target_prof = str(gm.get("game_profile") or "performance")
                try:
                    self.hw.set_profile(target_prof)
                    self._last_profile = self.hw.get_profile()
                    if self.config.get("gpu_oc", {}).get("sync_with_profile", True):
                        self.apply_gpu_oc_for_profile(self._last_profile)
                except Exception as exc:
                    log.warning("Auto Game Mode profile '%s' failed: %s", target_prof, exc)

                if gm.get("game_fan_mode") == "max":
                    try:
                        self.hw.set_fan_max()
                    except Exception:
                        pass

                if target_dts:
                    self._set_user_dts_mode(target_dts)

                log.info(
                    "Auto Game Mode active (%s) -> profile=%s fan=%s dts=%s",
                    detected,
                    target_prof,
                    gm.get("game_fan_mode", "auto"),
                    target_dts or "unchanged",
                )
        elif self._game_mode_active:
            self._game_absent_ticks += 1
            if self._game_absent_ticks >= 2:
                self._restore_pre_game_state()

    def apply_initial_features(self) -> None:
        feats = self.config.get("features", {})
        for key, val in feats.items():
            if val is None:
                continue
            try:
                self.hw.write_feature(key, str(int(val) if isinstance(val, bool) else val))
                log.info("Applied feature %s=%s", key, val)
            except Exception as exc:
                log.warning("Could not apply feature %s=%s: %s", key, val, exc)

        pwr_lim = self.config.get("gpu_oc", {}).get("power_limit_w")
        if pwr_lim is not None:
            nvml = NvmlController()
            try:
                ok, msg = nvml.set_power_limit(float(pwr_lim))
                log.info("Startup GPU power limit (%sW): ok=%s %s", pwr_lim, ok, msg)
            finally:
                nvml.close()

    def apply_gpu_oc_for_profile(self, profile_name: Optional[str], force: bool = False) -> tuple[bool, str]:
        oc_cfg = self.config.get("gpu_oc", {})
        if not force and not oc_cfg.get("enabled", False):
            return False, "GPU OC disabled in config"
        pci_id = detect_nvidia_pci_id()
        if not pci_id:
            return False, "No NVIDIA dGPU detected"
        prof_table = oc_cfg.get("pci_profiles", {}).get(pci_id)
        if not prof_table:
            return False, f"No OC table for PCI ID {pci_id}"
        key = (profile_name or "balanced").lower()
        if key == "eco":
            key = "quiet"
        elif key == "turbo":
            key = "performance"
        entry = prof_table.get(key, {"core_mhz": 0, "mem_mhz": 0})
        nvml = NvmlController()
        try:
            ok, msg = nvml.set_clock_offsets(int(entry["core_mhz"]), int(entry["mem_mhz"]))
            if ok:
                log.info("GPU OC [%s/%s]: %s", pci_id, key, msg)
            else:
                log.warning("GPU OC [%s/%s] skipped: %s", pci_id, key, msg)
            return ok, msg
        finally:
            nvml.close()

    def _tick_power_and_profile(self) -> None:
        pwr = self.hw.power_info()
        ac = pwr.get("ac_online")
        prof_cfg = self.config.get("profiles", {})

        if ac is not None and ac != self._last_ac:
            self._last_ac = ac
            if prof_cfg.get("auto_switch_on_power", True):
                target = prof_cfg.get("ac_default" if ac else "battery_default")
                if target:
                    try:
                        self.hw.set_profile(target)
                        log.info("Power state changed (AC=%s) -> switched profile to %s", ac, target)
                    except Exception as exc:
                        log.warning("Failed auto-switching profile to %s: %s", target, exc)

        cur_prof = self.hw.get_profile()
        if cur_prof != self._last_profile:
            self._last_profile = cur_prof
            if self.config.get("gpu_oc", {}).get("sync_with_profile", True):
                self.apply_gpu_oc_for_profile(cur_prof)

    def _tick_fan_curve(self) -> None:
        fc = self.config.get("fan_curve", {})
        if not fc.get("enabled", False):
            return
        sensors = self.hw.read_sensors()
        temps = sensors.get("temps_c", {})
        cpu_t = temps.get("CPU")
        gpu_t = temps.get("GPU") or 0.0
        if cpu_t is None:
            return

        hyst = float(fc.get("hysteresis_c", 3))
        if abs(cpu_t - self._last_curve_cpu_temp) < hyst and abs(gpu_t - self._last_curve_gpu_temp) < hyst:
            return

        cpu_pct = max(20, min(100, interpolate_curve(cpu_t, fc.get("cpu_points", []))))
        gpu_pct = max(20, min(100, interpolate_curve(gpu_t, fc.get("gpu_points", [])))) if gpu_t > 0 else 0
        if (cpu_pct, gpu_pct) != self._last_curve_speeds:
            try:
                self.hw.set_fan_custom(cpu_pct, gpu_pct)
                self._last_curve_cpu_temp = cpu_t
                self._last_curve_gpu_temp = gpu_t
                self._last_curve_speeds = (cpu_pct, gpu_pct)
                log.debug("Fan curve: CPU=%.1fC->%d%%, GPU=%.1fC->%d%%", cpu_t, cpu_pct, gpu_t, gpu_pct)
            except Exception as exc:
                log.warning("Fan curve write failed: %s", exc)

    def handle_request(self, req: dict[str, Any]) -> dict[str, Any]:
        cmd = req.get("cmd")
        with self.lock:
            try:
                if cmd == "status":
                    data = self.hw.full_status(include_gpu=req.get("include_gpu", True))
                    data["daemon"] = {
                        "fan_curve_enabled": self.config.get("fan_curve", {}).get("enabled", False),
                        "gpu_oc_enabled": self.config.get("gpu_oc", {}).get("enabled", False),
                        "game_mode_enabled": self.config.get("game_mode", {}).get("enabled", False),
                        "game_mode_active": self._game_mode_active,
                        "detected_game": self._detected_game,
                    }
                    return {"ok": True, "data": data}
                if cmd == "get_config":
                    return {
                        "ok": True,
                        "config": self.config,
                        "game_mode_active": self._game_mode_active,
                        "detected_game": self._detected_game,
                    }
                if cmd == "set_fan_curve":
                    fc = self.config.setdefault("fan_curve", {})
                    enabled = bool(req.get("enabled", False))
                    fc["enabled"] = enabled
                    if "hysteresis_c" in req:
                        fc["hysteresis_c"] = max(1, min(15, int(req["hysteresis_c"])))
                    if "cpu_points" in req and isinstance(req["cpu_points"], list):
                        fc["cpu_points"] = sorted(
                            [[max(30, min(100, int(p[0]))), max(0, min(100, int(p[1])))] for p in req["cpu_points"]],
                            key=lambda x: x[0],
                        )
                    if "gpu_points" in req and isinstance(req["gpu_points"], list):
                        fc["gpu_points"] = sorted(
                            [[max(30, min(100, int(p[0]))), max(0, min(100, int(p[1])))] for p in req["gpu_points"]],
                            key=lambda x: x[0],
                        )
                    self._last_curve_cpu_temp = 0.0
                    self._last_curve_gpu_temp = 0.0
                    self._last_curve_speeds = (-1, -1)
                    if enabled:
                        self._tick_fan_curve()
                    else:
                        self.hw.set_fan_auto()
                    self.save_config()
                    return {"ok": True, "fan_curve": fc}
                if cmd == "set_gpu_control":
                    oc_cfg = self.config.setdefault("gpu_oc", {})
                    if "enabled" in req:
                        oc_cfg["enabled"] = bool(req["enabled"])
                    if "sync_with_profile" in req:
                        oc_cfg["sync_with_profile"] = bool(req["sync_with_profile"])
                    msgs: list[str] = []
                    nvml = NvmlController()
                    try:
                        info = nvml.get_info()
                        if req.get("reset"):
                            ok_c, m_c = nvml.set_clock_offsets(0, 0)
                            msgs.append(m_c)
                            if info.power_limit_writable and info.power_default_w:
                                ok_p, m_p = nvml.set_power_limit(info.power_default_w)
                                msgs.append(m_p)
                            oc_cfg["power_limit_w"] = None
                            oc_cfg.pop("manual_core_mhz", None)
                            oc_cfg.pop("manual_mem_mhz", None)
                            self.save_config()
                            return {"ok": ok_c, "message": " | ".join(msgs)}

                        all_ok = True
                        if "core_mhz" in req or "mem_mhz" in req:
                            core = max(-200, min(250, int(req.get("core_mhz", 0))))
                            mem = max(-500, min(600, int(req.get("mem_mhz", 0))))
                            ok_c, m_c = nvml.set_clock_offsets(core, mem)
                            all_ok = all_ok and ok_c
                            msgs.append(m_c)
                            if ok_c:
                                oc_cfg["manual_core_mhz"] = core
                                oc_cfg["manual_mem_mhz"] = mem
                        if req.get("power_limit_w") is not None:
                            if info.power_limit_writable:
                                watts = float(req["power_limit_w"])
                                ok_p, m_p = nvml.set_power_limit(watts)
                                all_ok = all_ok and ok_p
                                msgs.append(m_p)
                                if ok_p:
                                    oc_cfg["power_limit_w"] = watts
                            else:
                                msgs.append("Güç limiti bu dizüstü GPU'da EC/Dynamic Boost tarafından yönetiliyor")
                        self.save_config()
                        return {"ok": all_ok, "message": " | ".join(msgs) or "GPU ayarları kaydedildi"}
                    finally:
                        nvml.close()
                if cmd == "set_game_mode":
                    gm = self.config.setdefault("game_mode", {})
                    if "enabled" in req:
                        gm["enabled"] = bool(req["enabled"])
                    if "detect_gamemode" in req:
                        gm["detect_gamemode"] = bool(req["detect_gamemode"])
                    if "game_profile" in req:
                        gm["game_profile"] = str(req["game_profile"])
                    if "game_fan_mode" in req:
                        gm["game_fan_mode"] = str(req["game_fan_mode"])
                    if "game_dts_mode" in req:
                        gm["game_dts_mode"] = str(req["game_dts_mode"])
                    if "watched_processes" in req and isinstance(req["watched_processes"], list):
                        gm["watched_processes"] = [str(x).strip() for x in req["watched_processes"] if str(x).strip()]
                    if not gm.get("enabled", False) and self._game_mode_active:
                        self._restore_pre_game_state()
                    self.save_config()
                    return {"ok": True, "game_mode": gm}
                if cmd == "set_profile":
                    self.hw.set_profile(req["profile"])
                    self._last_profile = self.hw.get_profile()
                    if self.config.get("gpu_oc", {}).get("sync_with_profile", True):
                        self.apply_gpu_oc_for_profile(self._last_profile)
                    return {"ok": True, "profile": self._last_profile}
                if cmd == "set_fan":
                    mode = req["mode"]
                    if mode == "auto":
                        self.config.setdefault("fan_curve", {})["enabled"] = False
                        self.hw.set_fan_auto()
                        self.save_config()
                    elif mode == "max":
                        self.config.setdefault("fan_curve", {})["enabled"] = False
                        self.hw.set_fan_max()
                        self.save_config()
                    elif mode == "custom":
                        self.config.setdefault("fan_curve", {})["enabled"] = False
                        self.hw.set_fan_custom(int(req["cpu"]), int(req["gpu"]))
                        self.save_config()
                    else:
                        return {"ok": False, "error": f"Unknown fan mode: {mode}"}
                    return {"ok": True}
                if cmd == "set_feature":
                    self.hw.write_feature(req["attr"], str(req["value"]))
                    return {"ok": True}
                if cmd == "set_kb":
                    self.hw.set_kb_backlight(
                        int(req["mode"]), int(req["speed"]), int(req["brightness"]),
                        int(req["direction"]), int(req["r"]), int(req["g"]), int(req["b"]),
                    )
                    return {"ok": True}
                if cmd == "gpu_oc_apply":
                    ok, msg = self.apply_gpu_oc_for_profile(self.hw.get_profile(), force=True)
                    return {"ok": ok, "message": msg}
                if cmd == "gpu_oc_reset":
                    nvml = NvmlController()
                    try:
                        ok, msg = nvml.set_clock_offsets(0, 0)
                        return {"ok": ok, "message": msg}
                    finally:
                        nvml.close()
                return {"ok": False, "error": f"Unknown command: {cmd}"}
            except Exception as exc:
                return {"ok": False, "error": str(exc)}

    def _serve_socket(self) -> None:
        if self.socket_path.exists():
            self.socket_path.unlink()
        self.socket_path.parent.mkdir(parents=True, exist_ok=True)
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(str(self.socket_path))
        sock_gid = None
        for grp_name in ("wheel", "sudo"):
            try:
                sock_gid = grp.getgrnam(grp_name).gr_gid
                break
            except KeyError:
                continue
        if sock_gid is not None:
            os.chown(self.socket_path, 0, sock_gid)
            os.chmod(self.socket_path, 0o660)
        else:
            os.chmod(self.socket_path, 0o666)
        srv.listen(8)
        srv.settimeout(1.0)
        log.info("Listening on %s (backend=%s)", self.socket_path, self.hw.backend)

        try:
            while not self.stop_event.is_set():
                try:
                    conn, _ = srv.accept()
                except socket.timeout:
                    continue
                with conn:
                    raw = conn.recv(65536)
                    if not raw:
                        continue
                    try:
                        req = json.loads(raw.decode("utf-8"))
                        resp = self.handle_request(req)
                    except Exception as exc:
                        resp = {"ok": False, "error": str(exc)}
                    conn.sendall(json.dumps(resp).encode("utf-8"))
        finally:
            srv.close()
            if self.socket_path.exists():
                self.socket_path.unlink()

    def _watch_nitro_key(self) -> None:
        fds = _open_nitro_input_fds()
        if not fds:
            log.info("Nitro key watcher: no matching keyboard/WMI input devices readable")
            return
        log.info("Nitro key watcher listening on: %s", ", ".join(n for _, n in fds))
        last_trigger = 0.0
        pending_scan_hit = False
        try:
            while not self.stop_event.is_set():
                rlist, _, _ = select.select([fd for fd, _ in fds], [], [], 0.5)
                for fd in rlist:
                    try:
                        chunk = os.read(fd, INPUT_EVENT_SIZE * 16)
                    except OSError:
                        continue
                    for off in range(0, len(chunk) - INPUT_EVENT_SIZE + 1, INPUT_EVENT_SIZE):
                        _sec, _usec, ev_type, ev_code, ev_val = struct.unpack_from(
                            INPUT_EVENT_FMT, chunk, off
                        )
                        if ev_type == EV_MSC and ev_code == MSC_SCAN:
                            pending_scan_hit = ev_val in NITRO_SCANCODES
                        elif ev_type == EV_KEY and ev_val == 1:
                            hit = (ev_code in NITRO_KEYCODES) or pending_scan_hit
                            pending_scan_hit = False
                            if hit:
                                now = time.monotonic()
                                if now - last_trigger >= 0.5:
                                    last_trigger = now
                                    launch_nitrosense_gui()
        finally:
            for fd, _ in fds:
                try:
                    os.close(fd)
                except OSError:
                    pass

    def run(self) -> int:
        if not self.hw.available():
            log.error("No NitroSense or Acer WMI sysfs interface found. Load nitrosense_wmi first.")
            return 1

        self.apply_initial_features()
        sock_thread = threading.Thread(target=self._serve_socket, daemon=True)
        sock_thread.start()
        key_thread = threading.Thread(target=self._watch_nitro_key, daemon=True)
        key_thread.start()

        poll = float(self.config.get("fan_curve", {}).get("poll_interval_sec", 2.0))
        while not self.stop_event.is_set():
            with self.lock:
                self._tick_power_and_profile()
                self._tick_game_mode()
                self._tick_fan_curve()
            self.stop_event.wait(poll)

        sock_thread.join(timeout=2.0)
        key_thread.join(timeout=2.0)
        log.info("Shutting down nitrosensed")
        return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Acer NitroSense Linux Daemon")
    parser.add_argument("-c", "--config", type=Path, default=DEFAULT_CONFIG)
    parser.add_argument("-s", "--socket", type=Path, default=DEFAULT_SOCKET)
    args = parser.parse_args()

    daemon = NitroSenseDaemon(args.config, args.socket)

    def _sig_handler(signum: int, _frame: Any) -> None:
        daemon.stop_event.set()

    signal.signal(signal.SIGTERM, _sig_handler)
    signal.signal(signal.SIGINT, _sig_handler)
    return daemon.run()


if __name__ == "__main__":
    sys.exit(main())
