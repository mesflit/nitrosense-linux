#!/usr/bin/env python3
"""
nitrosensectl - CLI controller and live monitor for Acer NitroSense on Linux.
"""

from __future__ import annotations

import argparse
import json
import socket
import sys
import time
from pathlib import Path
from typing import Any, Optional

from nitrosense_backend import (
    NitroSenseBackend,
    NvmlController,
    detect_nvidia_pci_id,
    load_config,
)
from nitrosense_dts import get_dts_status, set_dts_mode

DEFAULT_SOCKET = Path("/run/nitrosensed.sock")
DEFAULT_CONFIG = Path("/etc/nitrosense/config.json")


def ipc_call(payload: dict[str, Any], sock_path: Path = DEFAULT_SOCKET) -> Optional[dict[str, Any]]:
    if not sock_path.exists():
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(3.0)
            s.connect(str(sock_path))
            s.sendall(json.dumps(payload).encode("utf-8"))
            chunks = []
            while True:
                data = s.recv(65536)
                if not data:
                    break
                chunks.append(data)
            return json.loads(b"".join(chunks).decode("utf-8"))
    except OSError:
        return None


def render_status(st: dict[str, Any]) -> str:
    dmi = st["dmi"]
    pwr = st["power"]
    prof = st["profile"]
    fan = st["fan"]
    sens = st["sensors"]
    feats = st["features"]
    gpu = st.get("gpu")

    lines = [
        f"Acer NitroSense Linux - {dmi['product']} (BIOS {dmi['bios']}, Board {dmi['board']})",
        f"Backend : {st['backend']} ({st['sysfs_path']})",
        "-" * 68,
        f"Power   : AC={'Online' if pwr['ac_online'] else 'Battery'} | "
        f"Battery={pwr['battery_pct']}% ({pwr['battery_status']})"
        + (f" | BatteryBoost={'ON' if pwr['battery_boost'] else 'OFF'}" if pwr.get("battery_boost") is not None else ""),
        f"Profile : {prof['current']}   (supported: {', '.join(prof['supported']) or 'n/a'})",
        f"Fans    : mode={fan['mode']} (target CPU={fan['cpu_pct']}%, GPU={fan['gpu_pct']}%)",
    ]

    if sens["temps_c"]:
        t_str = "  ".join(f"{k}={v:.1f}°C" for k, v in sens["temps_c"].items() if v is not None)
        lines.append(f"Temps   : {t_str}")
    if sens["fans_rpm"]:
        f_str = "  ".join(f"{k}={v} RPM" for k, v in sens["fans_rpm"].items() if v is not None)
        lines.append(f"RPM     : {f_str}")

    if gpu and (gpu.get("name") or gpu.get("pci_id")):
        gparts = [gpu.get("name") or f"NVIDIA [{gpu.get('pci_id')}]"]
        if gpu.get("temp_c") is not None:
            gparts.append(f"{gpu['temp_c']}°C")
        if gpu.get("gpu_util_pct") is not None:
            gparts.append(f"util={gpu['gpu_util_pct']}%")
        if gpu.get("graphics_mhz") is not None:
            gparts.append(f"core={gpu['graphics_mhz']}MHz")
        if gpu.get("memory_mhz") is not None:
            gparts.append(f"mem={gpu['memory_mhz']}MHz")
        if gpu.get("power_w") is not None:
            gparts.append(f"{gpu['power_w']}W")
        if gpu.get("core_offset_mhz") is not None:
            gparts.append(f"OC={gpu['core_offset_mhz']:+d}/{gpu.get('mem_offset_mhz', 0):+d}MHz")
        lines.append("dGPU    : " + " | ".join(gparts))

    lines.append("-" * 68)
    feat_labels = [
        ("battery_limiter", "Battery 80% Limiter"),
        ("battery_calibration", "Battery Calibration"),
        ("usb_charging", "USB Power-Off Charge"),
        ("backlight_timeout", "KB Backlight 30s Off"),
        ("lcd_overdrive", "LCD Overdrive"),
        ("boot_animation_sound", "Boot Anim & Sound"),
        ("win_key_lock", "Windows Key Lock"),
        ("dgpu_mux_supported", "dGPU MUX Supported"),
        ("gpu_mode", "GPU Mode"),
    ]
    for key, label in feat_labels:
        if key in feats:
            val = feats[key]
            if key == "usb_charging":
                val = "Off" if val == "0" else f"Stop at {val}%"
            elif key in ("battery_limiter", "battery_calibration", "backlight_timeout", "lcd_overdrive", "win_key_lock", "dgpu_mux_supported"):
                val = "ON" if val == "1" else "OFF"
            lines.append(f"  {label:22s}: {val}")

    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(prog="nitrosensectl", description="Acer NitroSense Linux CLI")
    parser.add_argument("--json", action="store_true", help="Output JSON")
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("status", help="Show full NitroSense hardware status")

    w_p = sub.add_parser("watch", help="Live terminal monitor")
    w_p.add_argument("-i", "--interval", type=float, default=1.0)

    p_p = sub.add_parser("profile", help="Get or set thermal/operating profile")
    p_p.add_argument("name", nargs="?", choices=["eco", "quiet", "balanced", "performance", "turbo"])

    f_p = sub.add_parser("fan", help="Control fan mode/speed")
    f_sub = f_p.add_subparsers(dest="fan_cmd", required=True)
    f_sub.add_parser("auto", help="Set all fans to Auto")
    f_sub.add_parser("max", help="Set all fans to Max/Turbo")
    fc_p = f_sub.add_parser("custom", help="Set custom CPU and GPU fan %% (0..100)")
    fc_p.add_argument("cpu", type=int)
    fc_p.add_argument("gpu", type=int)

    b_p = sub.add_parser("battery", help="Battery health & USB power-off charging")
    b_sub = b_p.add_subparsers(dest="bat_cmd", required=True)
    bl = b_sub.add_parser("limiter", help="80%% charge limit")
    bl.add_argument("state", choices=["on", "off"])
    bc = b_sub.add_parser("calibration", help="Battery calibration")
    bc.add_argument("state", choices=["on", "off"])
    bu = b_sub.add_parser("usb-charging", help="USB power-off charging cutoff %%")
    bu.add_argument("cutoff", type=int, choices=[0, 10, 20, 30])

    ft_p = sub.add_parser("feature", help="Toggle hardware features")
    ft_p.add_argument("name", choices=["backlight-timeout", "lcd-overdrive", "boot-sound", "win-key-lock", "gpu-mode"])
    ft_p.add_argument("value", help="on|off or numeric value (0/1/2)")

    kb_p = sub.add_parser("kb", help="Set EC keyboard backlight/RGB effect")
    kb_p.add_argument("mode", type=int)
    kb_p.add_argument("speed", type=int)
    kb_p.add_argument("brightness", type=int)
    kb_p.add_argument("direction", type=int)
    kb_p.add_argument("r", type=int)
    kb_p.add_argument("g", type=int)
    kb_p.add_argument("b", type=int)

    oc_p = sub.add_parser("gpu-oc", help="Manage Nitro ANV15-41.ini NVIDIA GPU OC offsets")
    oc_p.add_argument("action", choices=["status", "apply", "reset"])

    au_p = sub.add_parser("audio", help="Control XPERI DTS:X Ultra PipeWire DSP & 10-band EQ")
    au_p.add_argument(
        "mode",
        nargs="?",
        default="status",
        choices=["status", "off", "music", "movie", "voice", "strategy", "rpg", "shooter", "custom", "headphone"],
    )
    au_p.add_argument("--bass", choices=["on", "off"], default=None, help="Override TBHDX bass enhancement")
    au_p.add_argument("--dialog", choices=["on", "off"], default=None, help="Override Dialog Enhancement")
    au_p.add_argument("--eq", choices=["on", "off"], default=None, help="Enable or disable 10-band Eagle-GEQ")
    au_p.add_argument("--bands", default=None, help="10 comma-separated dB gains (-12..12) for 32..16000 Hz")
    au_p.add_argument("--eq-reset", action="store_true", help="Reset all 10 EQ bands to 0 dB")

    args = parser.parse_args()
    hw = NitroSenseBackend()

    if args.cmd == "status":
        resp = ipc_call({"cmd": "status"})
        st = resp["data"] if resp and resp.get("ok") else hw.full_status()
        print(json.dumps(st, indent=2) if args.json else render_status(st))
        return 0

    if args.cmd == "watch":
        try:
            while True:
                st = hw.full_status()
                sys.stdout.write("\033[2J\033[H")
                sys.stdout.write(render_status(st) + "\n")
                sys.stdout.flush()
                time.sleep(args.interval)
        except KeyboardInterrupt:
            return 0

    if args.cmd == "profile":
        if not args.name:
            print(hw.get_profile() or "unknown")
            return 0
        resp = ipc_call({"cmd": "set_profile", "profile": args.name})
        if resp and resp.get("ok"):
            print(f"Profile set to {args.name} (via nitrosensed)")
            return 0
        hw.set_profile(args.name)
        print(f"Profile set to {args.name}")
        return 0

    if args.cmd == "fan":
        if args.fan_cmd == "auto":
            resp = ipc_call({"cmd": "set_fan", "mode": "auto"})
            if not (resp and resp.get("ok")):
                hw.set_fan_auto()
            print("Fans set to auto")
        elif args.fan_cmd == "max":
            resp = ipc_call({"cmd": "set_fan", "mode": "max"})
            if not (resp and resp.get("ok")):
                hw.set_fan_max()
            print("Fans set to max")
        elif args.fan_cmd == "custom":
            resp = ipc_call({"cmd": "set_fan", "mode": "custom", "cpu": args.cpu, "gpu": args.gpu})
            if not (resp and resp.get("ok")):
                hw.set_fan_custom(args.cpu, args.gpu)
            print(f"Fans set to custom CPU={args.cpu}%, GPU={args.gpu}%")
        return 0

    if args.cmd == "battery":
        if args.bat_cmd == "limiter":
            val = "1" if args.state == "on" else "0"
            hw.write_feature("battery_limiter", val)
            print(f"Battery 80% limiter: {args.state}")
        elif args.bat_cmd == "calibration":
            val = "1" if args.state == "on" else "0"
            hw.write_feature("battery_calibration", val)
            print(f"Battery calibration: {args.state}")
        elif args.bat_cmd == "usb-charging":
            hw.write_feature("usb_charging", str(args.cutoff))
            print(f"USB power-off charging cutoff: {args.cutoff}%")
        return 0

    if args.cmd == "feature":
        attr_map = {
            "backlight-timeout": "backlight_timeout",
            "lcd-overdrive": "lcd_overdrive",
            "boot-sound": "boot_animation_sound",
            "win-key-lock": "win_key_lock",
            "gpu-mode": "gpu_mode",
        }
        val = {"on": "1", "off": "0", "hybrid": "0", "discrete": "1"}.get(args.value.lower(), args.value)
        hw.write_feature(attr_map[args.name], val)
        print(f"Set {args.name} = {val}")
        return 0

    if args.cmd == "kb":
        hw.set_kb_backlight(args.mode, args.speed, args.brightness, args.direction, args.r, args.g, args.b)
        print("Keyboard backlight effect updated")
        return 0

    if args.cmd == "gpu-oc":
        cfg = load_config(DEFAULT_CONFIG)
        pci_id = detect_nvidia_pci_id()
        table = cfg.get("gpu_oc", {}).get("pci_profiles", {}).get(pci_id or "", {})
        if args.action == "status":
            nvml = NvmlController()
            try:
                info = nvml.get_info()
                out = {
                    "pci_id": pci_id,
                    "gpu": info.name,
                    "current_core_offset_mhz": info.core_offset_mhz,
                    "current_mem_offset_mhz": info.mem_offset_mhz,
                    "nitrosense_ini_table": table,
                }
                print(json.dumps(out, indent=2))
            finally:
                nvml.close()
        elif args.action == "apply":
            prof = (hw.get_profile() or "balanced").lower()
            key = "quiet" if prof == "eco" else ("performance" if prof == "turbo" else prof)
            entry = table.get(key, {"core_mhz": 0, "mem_mhz": 0})
            nvml = NvmlController()
            try:
                ok, msg = nvml.set_clock_offsets(int(entry["core_mhz"]), int(entry["mem_mhz"]))
                print(msg)
                return 0 if ok else 1
            finally:
                nvml.close()
        elif args.action == "reset":
            nvml = NvmlController()
            try:
                ok, msg = nvml.set_clock_offsets(0, 0)
                print(msg)
                return 0 if ok else 1
            finally:
                nvml.close()
        return 0

    if args.cmd == "audio":
        if args.mode == "status" and args.eq is None and args.bands is None and not args.eq_reset:
            st = get_dts_status()
            if args.json:
                print(json.dumps(st, indent=2, ensure_ascii=False))
            else:
                print(f"DTS:X Ultra (Acer 1025:1758) : {st['mode']} (service={'running' if st['service_running'] else 'stopped'})")
                print(f"Target Audio Sink           : {st['target_sink'] or 'auto'}")
                print(f"TBHDX Bass Boost            : {'ON' if st['bass_boost'] else 'OFF'}")
                print(f"Dialog Enhancement          : {'ON' if st['dialog'] else 'OFF'}")
                eq_str = ", ".join(f"{f}Hz:{g:+.0f}dB" for f, g in zip(st["eq_freqs"], st["eq_bands"]))
                print(f"10-Band Eagle-GEQ           : {'ON' if st['eq_enabled'] else 'OFF'} [{eq_str}]")
                print(f"Available Modes             : off, {', '.join(st['available_modes'])}")
            return 0
        bass = None if args.bass is None else (args.bass == "on")
        dialog = None if args.dialog is None else (args.dialog == "on")
        eq_en = None if args.eq is None else (args.eq == "on")
        eq_bands = None
        if args.eq_reset:
            eq_bands = [0.0] * 10
        elif args.bands is not None:
            parts = [p.strip() for p in args.bands.split(",")]
            if len(parts) != 10:
                print("Error: --bands requires exactly 10 comma-separated dB values", file=sys.stderr)
                return 2
            eq_bands = [float(p) for p in parts]
        target_mode = args.mode
        if target_mode == "status":
            cur = get_dts_status()
            target_mode = cur["mode"] if cur["mode"] != "off" else "custom"
        ok, msg = set_dts_mode(target_mode, bass_boost=bass, dialog=dialog, eq_enabled=eq_en, eq_bands=eq_bands)
        print(msg)
        return 0 if ok else 1

    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except PermissionError as exc:
        print(f"Permission denied: {exc} (run with sudo or via nitrosensed)", file=sys.stderr)
        sys.exit(13)
    except Exception as exc:
        print(f"Error: {exc}", file=sys.stderr)
        sys.exit(1)
