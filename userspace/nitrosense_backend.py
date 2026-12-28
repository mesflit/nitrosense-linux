#!/usr/bin/env python3
"""
Acer NitroSense Linux hardware backend.

Supports our native `nitrosense_wmi` kernel module (/sys/devices/platform/nitrosense/)
and transparently falls back to `linuwu_sense` / `acer-wmi` (/sys/devices/platform/acer-wmi/nitro_sense/)
when `nitrosense_wmi` is not yet loaded.
"""

from __future__ import annotations

import ctypes
import glob
import json
import os
import subprocess
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Optional

NITRO_SYSFS = Path("/sys/devices/platform/nitrosense")
LINUWU_SYSFS = Path("/sys/devices/platform/acer-wmi/nitro_sense")
ACER_WMI_BASE = Path("/sys/devices/platform/acer-wmi")

OP_MODE_TO_NAME = {
    0: "quiet",
    1: "balanced",
    4: "performance",
    5: "turbo",
    6: "eco",
}
NAME_TO_OP_MODE = {v: k for k, v in OP_MODE_TO_NAME.items()}

PP_TO_NAME = {
    "low-power": "eco",
    "quiet": "quiet",
    "balanced": "balanced",
    "balanced-performance": "performance",
    "performance": "turbo",
}
NAME_TO_PP = {v: k for k, v in PP_TO_NAME.items()}


def _read_text(path: Path) -> Optional[str]:
    try:
        return path.read_text(encoding="utf-8").strip()
    except OSError:
        return None


def _write_text(path: Path, value: str) -> None:
    path.write_text(f"{value}\n", encoding="utf-8")


@dataclass
class GpuInfo:
    pci_id: Optional[str] = None
    name: Optional[str] = None
    temp_c: Optional[int] = None
    gpu_util_pct: Optional[int] = None
    graphics_mhz: Optional[int] = None
    memory_mhz: Optional[int] = None
    power_w: Optional[float] = None
    power_limit_w: Optional[float] = None
    power_limit_writable: bool = False
    power_default_w: Optional[float] = None
    power_min_w: Optional[float] = None
    power_max_w: Optional[float] = None
    core_offset_mhz: Optional[int] = None
    mem_offset_mhz: Optional[int] = None


class NvmlController:
    """Optional NVML wrapper via ctypes for NVIDIA GPU telemetry and NitroSense OC offsets."""

    def __init__(self) -> None:
        self._lib: Optional[ctypes.CDLL] = None
        self._inited = False
        for soname in ("libnvidia-ml.so.1", "libnvidia-ml.so"):
            try:
                lib = ctypes.CDLL(soname)
                if lib.nvmlInit_v2() == 0:
                    self._lib = lib
                    self._inited = True
                    break
            except OSError:
                continue

    def available(self) -> bool:
        return self._inited and self._lib is not None

    def close(self) -> None:
        if self._inited and self._lib is not None:
            try:
                self._lib.nvmlShutdown()
            except Exception:
                pass
            self._inited = False

    def _get_handle(self, index: int = 0) -> Optional[ctypes.c_void_p]:
        if not self.available():
            return None
        handle = ctypes.c_void_p()
        if self._lib.nvmlDeviceGetHandleByIndex_v2(ctypes.c_uint(index), ctypes.byref(handle)) != 0:
            return None
        return handle

    def get_info(self, index: int = 0) -> GpuInfo:
        info = GpuInfo(pci_id=detect_nvidia_pci_id())
        if not self.available():
            return self._fallback_nvidia_smi(info)

        handle = self._get_handle(index)
        if not handle:
            return info

        name_buf = ctypes.create_string_buffer(96)
        if self._lib.nvmlDeviceGetName(handle, name_buf, 96) == 0:
            info.name = name_buf.value.decode("utf-8", "ignore")

        temp = ctypes.c_uint()
        if self._lib.nvmlDeviceGetTemperature(handle, ctypes.c_uint(0), ctypes.byref(temp)) == 0:
            info.temp_c = int(temp.value)

        class NvmlUtil(ctypes.Structure):
            _fields_ = [("gpu", ctypes.c_uint), ("memory", ctypes.c_uint)]

        util = NvmlUtil()
        if self._lib.nvmlDeviceGetUtilizationRates(handle, ctypes.byref(util)) == 0:
            info.gpu_util_pct = int(util.gpu)

        gclk = ctypes.c_uint()
        if self._lib.nvmlDeviceGetClockInfo(handle, ctypes.c_uint(0), ctypes.byref(gclk)) == 0:
            info.graphics_mhz = int(gclk.value)

        mclk = ctypes.c_uint()
        if self._lib.nvmlDeviceGetClockInfo(handle, ctypes.c_uint(2), ctypes.byref(mclk)) == 0:
            info.memory_mhz = int(mclk.value)

        pwr = ctypes.c_uint()
        if self._lib.nvmlDeviceGetPowerUsage(handle, ctypes.byref(pwr)) == 0:
            info.power_w = round(pwr.value / 1000.0, 1)

        if hasattr(self._lib, "nvmlDeviceGetPowerManagementLimit"):
            plim_cfg = ctypes.c_uint()
            if self._lib.nvmlDeviceGetPowerManagementLimit(handle, ctypes.byref(plim_cfg)) == 0:
                info.power_limit_writable = True
                info.power_limit_w = round(plim_cfg.value / 1000.0, 1)

        if hasattr(self._lib, "nvmlDeviceGetEnforcedPowerLimit"):
            plim = ctypes.c_uint()
            if self._lib.nvmlDeviceGetEnforcedPowerLimit(handle, ctypes.byref(plim)) == 0:
                if info.power_limit_w is None:
                    info.power_limit_w = round(plim.value / 1000.0, 1)

        if hasattr(self._lib, "nvmlDeviceGetPowerManagementDefaultLimit"):
            pdef = ctypes.c_uint()
            if self._lib.nvmlDeviceGetPowerManagementDefaultLimit(handle, ctypes.byref(pdef)) == 0:
                info.power_default_w = round(pdef.value / 1000.0, 1)

        if hasattr(self._lib, "nvmlDeviceGetPowerManagementLimitConstraints"):
            pmin, pmax = ctypes.c_uint(), ctypes.c_uint()
            if self._lib.nvmlDeviceGetPowerManagementLimitConstraints(handle, ctypes.byref(pmin), ctypes.byref(pmax)) == 0:
                info.power_min_w = round(pmin.value / 1000.0, 1)
                info.power_max_w = round(pmax.value / 1000.0, 1)

        if hasattr(self._lib, "nvmlDeviceGetGpcClkVfOffset"):
            off = ctypes.c_int()
            if self._lib.nvmlDeviceGetGpcClkVfOffset(handle, ctypes.byref(off)) == 0:
                info.core_offset_mhz = int(off.value)

        if hasattr(self._lib, "nvmlDeviceGetMemClkVfOffset"):
            off = ctypes.c_int()
            if self._lib.nvmlDeviceGetMemClkVfOffset(handle, ctypes.byref(off)) == 0:
                # NVML reports effective GDDR6 data rate (2x MHz); convert back to MHz to match set_clock_offsets
                info.mem_offset_mhz = int(off.value) // 2

        return info

    def set_clock_offsets(self, core_mhz: int, mem_mhz: int, index: int = 0) -> tuple[bool, str]:
        if not self.available():
            return False, "NVML library (libnvidia-ml.so.1) not available"
        handle = self._get_handle(index)
        if not handle:
            return False, "NVIDIA GPU handle unavailable (GPU may be runtime-suspended)"

        errors = []
        if hasattr(self._lib, "nvmlDeviceSetGpcClkVfOffset"):
            rc = self._lib.nvmlDeviceSetGpcClkVfOffset(handle, ctypes.c_int(core_mhz))
            if rc != 0:
                errors.append(f"GpcClkVfOffset({core_mhz}) rc={rc}")
        else:
            errors.append("nvmlDeviceSetGpcClkVfOffset unsupported by driver")

        if hasattr(self._lib, "nvmlDeviceSetMemClkVfOffset"):
            # NVML memory VF offset is effective data rate (2x MHz on GDDR6); NitroSense INI values are in MHz
            rc = self._lib.nvmlDeviceSetMemClkVfOffset(handle, ctypes.c_int(mem_mhz * 2))
            if rc != 0:
                errors.append(f"MemClkVfOffset({mem_mhz * 2}) rc={rc}")
        else:
            errors.append("nvmlDeviceSetMemClkVfOffset unsupported by driver")

        if errors:
            return False, "; ".join(errors)
        return True, f"Applied core={core_mhz:+d} MHz, mem={mem_mhz:+d} MHz"

    def set_power_limit(self, watts: float, index: int = 0) -> tuple[bool, str]:
        if not self.available():
            return False, "NVML library (libnvidia-ml.so.1) not available"
        handle = self._get_handle(index)
        if not handle:
            return False, "NVIDIA GPU handle unavailable (GPU may be runtime-suspended)"
        if not hasattr(self._lib, "nvmlDeviceSetPowerManagementLimit"):
            return False, "nvmlDeviceSetPowerManagementLimit unsupported by driver"

        target_mw = int(round(watts * 1000.0))
        if hasattr(self._lib, "nvmlDeviceGetPowerManagementLimitConstraints"):
            pmin, pmax = ctypes.c_uint(), ctypes.c_uint()
            if self._lib.nvmlDeviceGetPowerManagementLimitConstraints(handle, ctypes.byref(pmin), ctypes.byref(pmax)) == 0:
                target_mw = max(int(pmin.value), min(int(pmax.value), target_mw))

        rc = self._lib.nvmlDeviceSetPowerManagementLimit(handle, ctypes.c_uint(target_mw))
        if rc != 0:
            return False, f"PowerManagementLimit({target_mw / 1000.0:.1f}W) rc={rc}"
        return True, f"GPU power limit set to {target_mw / 1000.0:.1f} W"

    @staticmethod
    def _fallback_nvidia_smi(info: GpuInfo) -> GpuInfo:
        try:
            out = subprocess.check_output(
                [
                    "nvidia-smi",
                    "--query-gpu=name,temperature.gpu,utilization.gpu,clocks.gr,clocks.mem,power.draw",
                    "--format=csv,noheader,nounits",
                ],
                text=True,
                stderr=subprocess.DEVNULL,
                timeout=2,
            ).strip()
            parts = [p.strip() for p in out.splitlines()[0].split(",")]
            if len(parts) >= 6:
                info.name = parts[0]
                info.temp_c = int(parts[1]) if parts[1].isdigit() else None
                info.gpu_util_pct = int(parts[2]) if parts[2].isdigit() else None
                info.graphics_mhz = int(parts[3]) if parts[3].isdigit() else None
                info.memory_mhz = int(parts[4]) if parts[4].isdigit() else None
                try:
                    info.power_w = float(parts[5])
                except ValueError:
                    pass
        except Exception:
            pass
        return info


def detect_nvidia_pci_id() -> Optional[str]:
    for dev in glob.glob("/sys/bus/pci/devices/*"):
        vendor = _read_text(Path(dev) / "vendor")
        device = _read_text(Path(dev) / "device")
        cls = _read_text(Path(dev) / "class")
        if vendor == "0x10de" and device and cls and cls.startswith(("0x0300", "0x0302")):
            return f"10de:{device[2:].lower()}"
    return None


class NitroSenseBackend:
    """Unified sysfs interface to nitrosense_wmi (preferred) or linuwu_sense (fallback)."""

    def __init__(self) -> None:
        if NITRO_SYSFS.exists():
            self.backend = "nitrosense_wmi"
            self.sysfs = NITRO_SYSFS
            self.hwmon = self._find_hwmon(NITRO_SYSFS / "hwmon")
            self.pp_dir = self._find_platform_profile("nitrosense")
        elif LINUWU_SYSFS.exists():
            self.backend = "linuwu_sense"
            self.sysfs = LINUWU_SYSFS
            self.hwmon = self._find_hwmon(ACER_WMI_BASE / "hwmon")
            self.pp_dir = self._find_platform_profile("acer-wmi")
        else:
            self.backend = "none"
            self.sysfs = NITRO_SYSFS
            self.hwmon = None
            self.pp_dir = None

    @staticmethod
    def _find_hwmon(base: Path) -> Optional[Path]:
        if base.exists():
            for child in sorted(base.iterdir()):
                if child.name.startswith("hwmon"):
                    return child
        return None

    @staticmethod
    def _find_platform_profile(driver_name: str) -> Optional[Path]:
        pp_root = Path("/sys/class/platform-profile")
        if not pp_root.exists():
            return None
        for entry in sorted(pp_root.iterdir()):
            name = _read_text(entry / "name")
            if name == driver_name:
                return entry
        # fallback to first available
        for entry in sorted(pp_root.iterdir()):
            return entry
        return None

    def available(self) -> bool:
        return self.backend != "none"

    def dmi_info(self) -> dict[str, str]:
        dmi = Path("/sys/class/dmi/id")
        return {
            "vendor": _read_text(dmi / "sys_vendor") or "unknown",
            "product": _read_text(dmi / "product_name") or "unknown",
            "board": _read_text(dmi / "board_name") or "unknown",
            "bios": _read_text(dmi / "bios_version") or "unknown",
        }

    def power_info(self) -> dict[str, Any]:
        ac = None
        if self.backend == "nitrosense_wmi":
            v = _read_text(self.sysfs / "ac_status")
            if v is not None:
                ac = v == "1"
        if ac is None:
            for psy in sorted(Path("/sys/class/power_supply").glob("*")):
                if _read_text(psy / "type") == "Mains":
                    ac = _read_text(psy / "online") == "1"
                    break

        bat_pct = None
        bat_status = None
        for psy in sorted(Path("/sys/class/power_supply").glob("*")):
            if _read_text(psy / "type") == "Battery":
                cap = _read_text(psy / "capacity")
                bat_pct = int(cap) if cap and cap.isdigit() else None
                bat_status = _read_text(psy / "status")
                break

        boost = _read_text(self.sysfs / "battery_boost")
        return {
            "ac_online": ac,
            "battery_pct": bat_pct,
            "battery_status": bat_status,
            "battery_boost": (boost == "1") if boost is not None else None,
        }

    def read_sensors(self) -> dict[str, Any]:
        temps: dict[str, Optional[float]] = {}
        fans: dict[str, Optional[int]] = {}
        if self.hwmon:
            default_tlabels = {1: "CPU", 2: "GPU", 3: "System"}
            default_flabels = {1: "CPU Fan", 2: "GPU Fan", 3: "System Fan", 4: "GPU2 Fan"}
            for i in range(1, 5):
                tp = self.hwmon / f"temp{i}_input"
                if tp.exists():
                    lbl = _read_text(self.hwmon / f"temp{i}_label") or default_tlabels.get(i, f"Temp{i}")
                    raw = _read_text(tp)
                    temps[lbl] = round(int(raw) / 1000.0, 1) if raw and raw.lstrip("-").isdigit() else None
                fp = self.hwmon / f"fan{i}_input"
                if fp.exists():
                    lbl = _read_text(self.hwmon / f"fan{i}_label") or default_flabels.get(i, f"Fan{i}")
                    raw = _read_text(fp)
                    fans[lbl] = int(raw) if raw and raw.isdigit() else None
        return {"temps_c": temps, "fans_rpm": fans}

    def get_profile(self) -> Optional[str]:
        if self.backend == "nitrosense_wmi":
            raw = _read_text(self.sysfs / "operation_mode")
            if raw and raw.isdigit():
                return OP_MODE_TO_NAME.get(int(raw), f"mode_{raw}")
        if self.pp_dir:
            pp = _read_text(self.pp_dir / "profile")
            if pp:
                return PP_TO_NAME.get(pp, pp)
        return None

    def get_supported_profiles(self) -> list[str]:
        if self.backend == "nitrosense_wmi":
            raw = _read_text(self.sysfs / "supported_profiles")
            if raw:
                try:
                    mask = int(raw, 0)
                    return [name for bit, name in [(6, "eco"), (0, "quiet"), (1, "balanced"), (4, "performance"), (5, "turbo")] if mask & (1 << bit)]
                except ValueError:
                    pass
        if self.pp_dir:
            raw = _read_text(self.pp_dir / "choices")
            if raw:
                return [PP_TO_NAME.get(tok, tok) for tok in raw.split()]
        return []

    def set_profile(self, name: str) -> None:
        name = name.lower()
        if self.backend == "nitrosense_wmi" and name in NAME_TO_OP_MODE:
            _write_text(self.sysfs / "operation_mode", str(NAME_TO_OP_MODE[name]))
            return
        if self.pp_dir and name in NAME_TO_PP:
            _write_text(self.pp_dir / "profile", NAME_TO_PP[name])
            return
        raise ValueError(f"Unsupported profile '{name}' for backend '{self.backend}'")

    def get_fan_state(self) -> dict[str, Any]:
        speed_raw = _read_text(self.sysfs / "fan_speed")
        mode_raw = _read_text(self.sysfs / "fan_mode")
        cpu_pct = gpu_pct = None
        if speed_raw and "," in speed_raw:
            a, b = speed_raw.split(",", 1)
            cpu_pct = int(a) if a.isdigit() else None
            gpu_pct = int(b) if b.isdigit() else None
        if mode_raw is None and cpu_pct is not None and gpu_pct is not None:
            if cpu_pct == 0 and gpu_pct == 0:
                mode_raw = "auto"
            elif cpu_pct == 100 and gpu_pct == 100:
                mode_raw = "max"
            else:
                mode_raw = "custom"
        return {"mode": mode_raw, "cpu_pct": cpu_pct, "gpu_pct": gpu_pct}

    def set_fan_auto(self) -> None:
        _write_text(self.sysfs / "fan_speed", "0,0")

    def set_fan_max(self) -> None:
        _write_text(self.sysfs / "fan_speed", "100,100")

    def set_fan_custom(self, cpu_pct: int, gpu_pct: int) -> None:
        if not (0 <= cpu_pct <= 100 and 0 <= gpu_pct <= 100):
            raise ValueError("Fan percentages must be in 0..100")
        _write_text(self.sysfs / "fan_speed", f"{cpu_pct},{gpu_pct}")

    def read_feature(self, attr: str) -> Optional[str]:
        p = self.sysfs / attr
        return _read_text(p) if p.exists() else None

    def write_feature(self, attr: str, value: str) -> None:
        p = self.sysfs / attr
        if not p.exists():
            raise FileNotFoundError(f"Attribute '{attr}' is not exposed by backend '{self.backend}' (load nitrosense_wmi for full NitroSense 5.2.84 support)")
        _write_text(p, value)

    def set_kb_backlight(self, mode: int, speed: int, brightness: int, direction: int, r: int, g: int, b: int) -> None:
        self.write_feature("kb_backlight_mode", f"{mode} {speed} {brightness} {direction} {r} {g} {b}")

    def full_status(self, include_gpu: bool = True) -> dict[str, Any]:
        features = {}
        for attr in (
            "battery_limiter",
            "battery_calibration",
            "usb_charging",
            "backlight_timeout",
            "lcd_overdrive",
            "boot_animation_sound",
            "win_key_lock",
            "dgpu_mux_supported",
            "gpu_mode",
            "supported_sensors",
            "last_event",
        ):
            val = self.read_feature(attr)
            if val is not None:
                features[attr] = val

        gpu_dict = None
        if include_gpu:
            nvml = NvmlController()
            try:
                g = nvml.get_info()
                gpu_dict = {
                    "pci_id": g.pci_id,
                    "name": g.name,
                    "temp_c": g.temp_c,
                    "gpu_util_pct": g.gpu_util_pct,
                    "graphics_mhz": g.graphics_mhz,
                    "memory_mhz": g.memory_mhz,
                    "power_w": g.power_w,
                    "power_limit_w": g.power_limit_w,
                    "power_limit_writable": g.power_limit_writable,
                    "power_default_w": g.power_default_w,
                    "power_min_w": g.power_min_w,
                    "power_max_w": g.power_max_w,
                    "core_offset_mhz": g.core_offset_mhz,
                    "mem_offset_mhz": g.mem_offset_mhz,
                }
            finally:
                nvml.close()

        return {
            "backend": self.backend,
            "sysfs_path": str(self.sysfs),
            "dmi": self.dmi_info(),
            "power": self.power_info(),
            "profile": {
                "current": self.get_profile(),
                "supported": self.get_supported_profiles(),
            },
            "fan": self.get_fan_state(),
            "sensors": self.read_sensors(),
            "features": features,
            "gpu": gpu_dict,
        }


BUILTIN_DEFAULT_CONFIG: dict[str, Any] = {
    "model": "Nitro ANV15-41",
    "profiles": {
        "ac_default": "balanced",
        "battery_default": "eco",
        "auto_switch_on_power": True,
    },
    "features": {
        "battery_limiter": None,
        "usb_charging": None,
        "backlight_timeout": None,
        "lcd_overdrive": None,
        "boot_animation_sound": None,
        "win_key_lock": None,
    },
    "fan_curve": {
        "enabled": False,
        "poll_interval_sec": 2.0,
        "hysteresis_c": 3,
        "cpu_points": [[45, 25], [55, 35], [65, 50], [75, 70], [85, 90], [92, 100]],
        "gpu_points": [[45, 20], [55, 35], [65, 55], [75, 75], [82, 95], [88, 100]],
    },
    "gpu_oc": {
        "enabled": False,
        "sync_with_profile": True,
        "power_limit_w": None,
        "pci_profiles": {
            "10de:28a0": {"quiet": {"core_mhz": 0, "mem_mhz": 0}, "balanced": {"core_mhz": 0, "mem_mhz": 0}, "performance": {"core_mhz": 100, "mem_mhz": 200}},
            "10de:28a1": {"quiet": {"core_mhz": 0, "mem_mhz": 0}, "balanced": {"core_mhz": 0, "mem_mhz": 0}, "performance": {"core_mhz": 100, "mem_mhz": 200}},
            "10de:25ac": {"quiet": {"core_mhz": 0, "mem_mhz": 0}, "balanced": {"core_mhz": 0, "mem_mhz": 0}, "performance": {"core_mhz": 100, "mem_mhz": 0}},
            "10de:25ad": {"quiet": {"core_mhz": 0, "mem_mhz": 0}, "balanced": {"core_mhz": 0, "mem_mhz": 0}, "performance": {"core_mhz": 100, "mem_mhz": 200}},
        },
    },
    "game_mode": {
        "enabled": False,
        "detect_gamemode": True,
        "game_profile": "performance",
        "game_fan_mode": "auto",
        "game_dts_mode": "",
        "watched_processes": [
            "gamescope",
            "wine64-preloader",
            "cs2",
            "dota2",
            "cyberpunk2077",
            "eldenring",
            "witcher3",
            "gta5",
            "rdr2",
        ],
    },
}


def _merge_defaults(base: dict[str, Any], override: dict[str, Any]) -> dict[str, Any]:
    merged: dict[str, Any] = json.loads(json.dumps(base))
    for k, v in override.items():
        if isinstance(v, dict) and isinstance(merged.get(k), dict):
            merged[k] = _merge_defaults(merged[k], v)
        else:
            merged[k] = v
    return merged


def load_config(path: Path) -> dict[str, Any]:
    raw: dict[str, Any] = {}
    if path.exists():
        try:
            raw = json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            raw = {}
    else:
        default_local = Path(__file__).resolve().parent.parent / "config" / "anv15-41.json"
        if default_local.exists():
            try:
                raw = json.loads(default_local.read_text(encoding="utf-8"))
            except Exception:
                raw = {}
    cfg = _merge_defaults(BUILTIN_DEFAULT_CONFIG, raw)
    # Restore canonical ANV15-41.ini performance preset for 10de:28a1 if a prior bug zeroed it out
    p28a1 = cfg.get("gpu_oc", {}).get("pci_profiles", {}).get("10de:28a1", {}).get("performance")
    if isinstance(p28a1, dict) and p28a1.get("core_mhz") == 0 and p28a1.get("mem_mhz") == 0:
        p28a1["core_mhz"] = 100
        p28a1["mem_mhz"] = 200
    return cfg
