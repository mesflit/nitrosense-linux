#!/usr/bin/env python3
"""
nitrosense_dts: Native PipeWire filter-chain audio DSP manager for
Acer Nitro ANV15-41 (1025:1758) XPERI DTS:X Ultra speaker profiles.

Generates a dual-rate (44.1 kHz / 48 kHz) PipeWire filter-chain graph using
built-in bq_raw / bq_peaking / bq_lowshelf nodes (zero external LADSPA/LV2
dependencies) and runs it via a lightweight per-user systemd service so
switching DTS sound modes never restarts the main PipeWire server.
"""

from __future__ import annotations

import json
import math
import os
import subprocess
from pathlib import Path
from typing import Any, Optional

SYSTEM_PROFILES_JSON = Path("/usr/local/share/nitrosense/dts_profiles_10251758.json")
LOCAL_PROFILES_JSON = Path(__file__).resolve().parent.parent / "audio" / "dts_profiles_10251758.json"

USER_CFG_DIR = Path.home() / ".config" / "nitrosense"
USER_DTS_CONF = USER_CFG_DIR / "dts-active.conf"
USER_DTS_STATE = USER_CFG_DIR / "dts-state.json"
USER_SYSTEMD_DIR = Path.home() / ".config" / "systemd" / "user"
USER_SERVICE_NAME = "nitrosense-dts.service"
USER_SERVICE_FILE = USER_SYSTEMD_DIR / USER_SERVICE_NAME

DTS_SINK_NODE_NAME = "nitrosense_dts_sink"


def load_dts_profiles() -> dict[str, Any]:
    for path in (SYSTEM_PROFILES_JSON, LOCAL_PROFILES_JSON):
        if path.exists():
            return json.loads(path.read_text(encoding="utf-8"))
    return {"profiles": {}}


def detect_internal_speaker_sink() -> Optional[str]:
    """Find the PipeWire ALSA node.name for the laptop internal speakers."""
    try:
        out = subprocess.check_output(
            ["pw-cli", "ls", "Node"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=3,
        )
    except Exception:
        return None

    blocks = out.split("\tid ")
    fallback = None
    for blk in blocks[1:]:
        if 'media.class = "Audio/Sink"' not in blk:
            continue
        name = None
        for line in blk.splitlines():
            line = line.strip()
            if line.startswith('node.name = "'):
                name = line.split('"', 2)[1]
                break
        if not name or name == DTS_SINK_NODE_NAME:
            continue
        if "Speaker" in name and name.startswith("alsa_output.pci-"):
            return name
        if "analog-stereo" in name and name.startswith("alsa_output.pci-"):
            fallback = name
    return fallback


def _fmt_coeff(v: float) -> str:
    return f"{v:.8f}"


def render_pipewire_filter_conf(
    profile_key: str,
    profile: dict[str, Any],
    target_sink: Optional[str],
    bass_boost_enable: Optional[bool] = None,
    dialog_enable: Optional[bool] = None,
) -> str:
    """Build a complete PipeWire filter-chain config with exact 44.1k/48k bq_raw stages."""
    stages_48 = profile["stages_48k"]
    stages_44 = profile["stages_44k"]
    use_bass = profile.get("tbhdx_enable", False) if bass_boost_enable is None else bass_boost_enable
    use_dialog = profile.get("dialog_enable", False) if dialog_enable is None else dialog_enable

    makeup_db = float(profile.get("makeup_gain_db", 0.0))
    makeup_lin = math.pow(10.0, makeup_db / 20.0)

    nodes_blocks: list[str] = []
    node_names: list[str] = []

    for idx, (s48, s44) in enumerate(zip(stages_48, stages_44)):
        nname = f"dts_bq_{idx}"
        node_names.append(nname)
        # Apply safe makeup gain on the final bq_raw numerator
        scale = makeup_lin if idx == len(stages_48) - 1 else 1.0
        b44 = (s44["b0"] * scale, s44["b1"] * scale, s44["b2"] * scale, s44["a1"], s44["a2"])
        b48 = (s48["b0"] * scale, s48["b1"] * scale, s48["b2"] * scale, s48["a1"], s48["a2"])
        nodes_blocks.append(
            f"""                    {{
                        type   = builtin
                        name   = {nname}
                        label  = bq_raw
                        config = {{
                            coefficients = [
                                {{ rate = 44100, b0 = {_fmt_coeff(b44[0])}, b1 = {_fmt_coeff(b44[1])}, b2 = {_fmt_coeff(b44[2])}, a0 = 1.0, a1 = {_fmt_coeff(b44[3])}, a2 = {_fmt_coeff(b44[4])} }}
                                {{ rate = 48000, b0 = {_fmt_coeff(b48[0])}, b1 = {_fmt_coeff(b48[1])}, b2 = {_fmt_coeff(b48[2])}, a0 = 1.0, a1 = {_fmt_coeff(b48[3])}, a2 = {_fmt_coeff(b48[4])} }}
                            ]
                        }}
                    }}"""
        )

    # Optional TBHDX psychoacoustic upper-bass warmth (tuned to XML Speaker Custom Size)
    if use_bass:
        bass_lvl = int(profile.get("tbhdx_bass_level", 35))
        bass_hz = float(max(130, min(260, int(profile.get("tbhdx_speaker_hz", 220)) * 0.72)))
        bass_gain = round(min(3.5, max(1.0, bass_lvl * 0.065)), 2)
        node_names.append("dts_tbhdx_bass")
        nodes_blocks.append(
            f"""                    {{
                        type    = builtin
                        name    = dts_tbhdx_bass
                        label   = bq_peaking
                        control = {{ "Freq" = {bass_hz:.1f} "Q" = 0.85 "Gain" = {bass_gain:.2f} }}
                    }}"""
        )

    # Optional Dialog Enhancement (DE) vocal clarity
    if use_dialog:
        de_lvl = int(profile.get("dialog_level", 25))
        de_gain = round(min(3.0, max(1.0, de_lvl * 0.06)), 2)
        node_names.append("dts_dialog_clarity")
        nodes_blocks.append(
            f"""                    {{
                        type    = builtin
                        name    = dts_dialog_clarity
                        label   = bq_peaking
                        control = {{ "Freq" = 1850.0 "Q" = 0.90 "Gain" = {de_gain:.2f} }}
                    }}"""
        )

    links_blocks = [
        f'                    {{ output = "{a}:Out" input = "{b}:In" }}'
        for a, b in zip(node_names, node_names[1:])
    ]

    target_line = f'                target.object = "{target_sink}"\n' if target_sink else ""
    title = f"NitroSense DTS:X ({profile['name']})"

    return f"""# Auto-generated by nitrosense_dts for Acer Nitro ANV15-41 (1025:1758)
# Active DTS profile: {profile_key} ({profile.get('dts_mode', '')})
context.properties = {{
    log.level = 0
}}

context.spa-libs = {{
    audio.convert.* = audioconvert/libspa-audioconvert
    support.*       = support/libspa-support
}}

context.modules = [
    {{ name = libpipewire-module-rt
        flags = [ ifexists nofail ]
    }}
    {{ name = libpipewire-module-protocol-native }}
    {{ name = libpipewire-module-client-node }}
    {{ name = libpipewire-module-adapter }}
    {{ name = libpipewire-module-filter-chain
        args = {{
            node.description = "{title}"
            media.name       = "{title}"
            filter.graph = {{
                nodes = [
{chr(10).join(nodes_blocks)}
                ]
                links = [
{chr(10).join(links_blocks)}
                ]
            }}
            audio.channels = 2
            audio.position = [ FL FR ]
            capture.props = {{
                node.name        = "{DTS_SINK_NODE_NAME}"
                media.class      = Audio/Sink
                priority.session = 1050
            }}
            playback.props = {{
                node.name        = "nitrosense_dts_output"
                node.passive     = true
{target_line}            }}
        }}
    }}
]
"""


def _ensure_user_service() -> None:
    USER_SYSTEMD_DIR.mkdir(parents=True, exist_ok=True)
    unit = f"""[Unit]
Description=Acer NitroSense DTS:X Ultra PipeWire Speaker DSP
After=pipewire.service wireplumber.service
BindsTo=pipewire.service

[Service]
Type=simple
ExecStart=/usr/bin/pipewire -c {USER_DTS_CONF}
Restart=on-failure
RestartSec=1

[Install]
WantedBy=default.target
"""
    if not USER_SERVICE_FILE.exists() or USER_SERVICE_FILE.read_text(encoding="utf-8") != unit:
        USER_SERVICE_FILE.write_text(unit, encoding="utf-8")
        subprocess.run(
            ["systemctl", "--user", "daemon-reload"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )


def get_dts_status() -> dict[str, Any]:
    data = load_dts_profiles()
    state: dict[str, Any] = {"mode": "off", "bass_boost": True, "dialog": False}
    if USER_DTS_STATE.exists():
        try:
            state.update(json.loads(USER_DTS_STATE.read_text(encoding="utf-8")))
        except Exception:
            pass

    active = False
    try:
        rc = subprocess.run(
            ["systemctl", "--user", "is-active", "--quiet", USER_SERVICE_NAME],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        ).returncode
        active = rc == 0
    except Exception:
        pass

    if not active and state.get("mode") != "off":
        state["service_running"] = False
    else:
        state["service_running"] = active

    return {
        "mode": state.get("mode", "off") if active else "off",
        "saved_mode": state.get("mode", "off"),
        "service_running": active,
        "bass_boost": bool(state.get("bass_boost", True)),
        "dialog": bool(state.get("dialog", False)),
        "target_sink": detect_internal_speaker_sink(),
        "available_modes": list(data.get("profiles", {}).keys()),
        "profiles": {
            k: {"name": v["name"], "description": v["description"]}
            for k, v in data.get("profiles", {}).items()
        },
    }


def set_dts_mode(
    mode: str,
    bass_boost: Optional[bool] = None,
    dialog: Optional[bool] = None,
) -> tuple[bool, str]:
    mode = mode.lower().strip()
    data = load_dts_profiles()
    profiles = data.get("profiles", {})
    USER_CFG_DIR.mkdir(parents=True, exist_ok=True)

    if mode == "off":
        USER_DTS_STATE.write_text(
            json.dumps({"mode": "off", "bass_boost": bool(bass_boost), "dialog": bool(dialog)}, indent=2),
            encoding="utf-8",
        )
        subprocess.run(["systemctl", "--user", "disable", "--now", USER_SERVICE_NAME], check=False)
        return True, "DTS:X Ultra ses işleme kapatıldı (ham ALC245 hoparlör)."

    if mode not in profiles:
        return False, f"Geçersiz DTS modu: '{mode}'. Geçerli modlar: off, {', '.join(profiles.keys())}"

    prof = profiles[mode]
    use_bass = prof.get("tbhdx_enable", False) if bass_boost is None else bass_boost
    use_dialog = prof.get("dialog_enable", False) if dialog is None else dialog
    target_sink = detect_internal_speaker_sink()

    conf_text = render_pipewire_filter_conf(
        mode, prof, target_sink, bass_boost_enable=use_bass, dialog_enable=use_dialog
    )
    USER_DTS_CONF.write_text(conf_text, encoding="utf-8")
    USER_DTS_STATE.write_text(
        json.dumps({"mode": mode, "bass_boost": use_bass, "dialog": use_dialog}, indent=2),
        encoding="utf-8",
    )

    _ensure_user_service()
    res = subprocess.run(
        ["systemctl", "--user", "enable", USER_SERVICE_NAME],
        capture_output=True,
        text=True,
        check=False,
    )
    res2 = subprocess.run(
        ["systemctl", "--user", "restart", USER_SERVICE_NAME],
        capture_output=True,
        text=True,
        check=False,
    )
    if res2.returncode != 0:
        err = (res2.stderr or res.stderr or "").strip()
        return False, f"PipeWire DTS servisi başlatılamadı: {err}"

    return True, f"DTS:X Ultra '{prof['name']}' modu aktif (Acer 1025:1758 {len(prof['stages_48k'])} biquad)."
