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
        if Path("/tmp/.X11-unix/X0").exists():
            env["DISPLAY"] = ":0"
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

    def apply_gpu_oc_for_profile(self, profile_name: Optional[str]) -> tuple[bool, str]:
        oc_cfg = self.config.get("gpu_oc", {})
        if not oc_cfg.get("enabled", False):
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
                    }
                    return {"ok": True, "data": data}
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
                    elif mode == "max":
                        self.config.setdefault("fan_curve", {})["enabled"] = False
                        self.hw.set_fan_max()
                    elif mode == "custom":
                        self.config.setdefault("fan_curve", {})["enabled"] = False
                        self.hw.set_fan_custom(int(req["cpu"]), int(req["gpu"]))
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
                    ok, msg = self.apply_gpu_oc_for_profile(self.hw.get_profile())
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
