#!/usr/bin/env python3
"""
nitrosense-gui: Native Linux (PySide6 / Qt6) desktop interface adapted from
Acer NitroSense 5.2.84 (app.asar) for nitrosense_wmi and linuwu_sense.

Design direction (extracted from NitroSense 5.2.84 styles.css & tr.json):
- Brand palette: Deep obsidian neutrals + Nitro Ember Red (#C81024 / #FF334B)
  + Warm Amber focus accent (#FF761A), with full Dark and Light themes both
  verified against WCAG AA contrast ratios.
- Zero dead controls: every tab, toggle, slider, and button maps to a real
  sysfs/WMI/NVML action or shows an explicit hardware unsupported/error state.
"""

from __future__ import annotations

import collections
import json
import os
import socket
import sys
from pathlib import Path
from typing import Any, Deque, Optional

from PySide6.QtCore import Qt, QTimer, QRectF, QPointF, QSocketNotifier
from PySide6.QtGui import (
    QAction,
    QCloseEvent,
    QColor,
    QFont,
    QIcon,
    QKeySequence,
    QPainter,
    QPainterPath,
    QPen,
    QShortcut,
)
from PySide6.QtWidgets import (
    QApplication,
    QButtonGroup,
    QCheckBox,
    QColorDialog,
    QComboBox,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMainWindow,
    QMenu,
    QPushButton,
    QScrollArea,
    QSizePolicy,
    QSlider,
    QSpinBox,
    QStackedWidget,
    QSystemTrayIcon,
    QVBoxLayout,
    QWidget,
)

from nitrosense_backend import (
    NitroSenseBackend,
    NvmlController,
    detect_nvidia_pci_id,
    load_config,
)
from nitrosense_dts import EAGLE_GEQ_FREQS, get_dts_status, set_dts_mode

DEFAULT_SOCKET = Path("/run/nitrosensed.sock")
DEFAULT_CONFIG = Path("/etc/nitrosense/config.json")
USER_GUI_STATE = Path.home() / ".config" / "nitrosense" / "gui-state.json"


def load_app_icon() -> QIcon:
    for candidate in (
        Path("/usr/share/icons/hicolor/scalable/apps/nitrosense.svg"),
        Path(__file__).resolve().parent.parent / "desktop" / "nitrosense.svg",
    ):
        if candidate.exists():
            icon = QIcon(str(candidate))
            if not icon.isNull():
                return icon
    return QIcon.fromTheme("nitrosense")

# Real NitroSense 5.2.84 profile labels from tr.json
PROFILE_LABELS = {
    "eco": ("Eko", "Pil ömrünü uzatmak için düşük güç ve sessiz çalışma"),
    "quiet": ("Sessiz", "Web ve ofis kullanımı için düşük fan sesi"),
    "balanced": ("Dengeli", "Günlük kullanım için performans ve sıcaklık dengesi"),
    "performance": ("Performans", "Oyun ve ağır iş yükü için yüksek güç ve soğutma"),
    "turbo": ("Turbo", "Maksimum CPU/GPU güç ve fan çıkışı"),
}

THEMES: dict[str, dict[str, str]] = {
    "dark": {
        "canvas": "#111113",
        "sidebar": "#161619",
        "surface": "#1A1A1E",
        "surface_alt": "#222228",
        "border": "#6C6C78",
        "border_subtle": "#303038",
        "text": "#F5F5F7",
        "text_muted": "#B8B8C0",
        "accent": "#C81024",
        "accent_hover": "#E01930",
        "accent_text": "#FFFFFF",
        "accent_soft": "#381216",
        "accent_line": "#FF334B",
        "focus": "#FF761A",
        "ok": "#3CC47C",
        "warn": "#FF9F2E",
        "err": "#FF4D5E",
        "chart_cpu": "#FF334B",
        "chart_gpu": "#FF9F2E",
        "chart_sys": "#64B5F6",
    },
    "light": {
        "canvas": "#F4F4F6",
        "sidebar": "#EAEAEF",
        "surface": "#FFFFFF",
        "surface_alt": "#F0F0F4",
        "border": "#767684",
        "border_subtle": "#D2D2DC",
        "text": "#141418",
        "text_muted": "#4E4E58",
        "accent": "#B80D20",
        "accent_hover": "#9A0A1B",
        "accent_text": "#FFFFFF",
        "accent_soft": "#FDECEF",
        "accent_line": "#B80D20",
        "focus": "#B80D20",
        "ok": "#16794B",
        "warn": "#9C5600",
        "err": "#B80D20",
        "chart_cpu": "#B80D20",
        "chart_gpu": "#C46200",
        "chart_sys": "#1565C0",
    },
}


def build_stylesheet(t: dict[str, str]) -> str:
    return f"""
    QMainWindow, QWidget {{
        background-color: {t['canvas']};
        color: {t['text']};
        font-family: "Noto Sans", "Segoe UI", sans-serif;
        font-size: 13px;
    }}
    QFrame#Sidebar {{
        background-color: {t['sidebar']};
        border-right: 1px solid {t['border_subtle']};
    }}
    QFrame#Card {{
        background-color: {t['surface']};
        border: 1px solid {t['border_subtle']};
        border-radius: 8px;
    }}
    QFrame#BannerError {{
        background-color: {t['accent_soft']};
        border: 1px solid {t['accent_line']};
        border-radius: 6px;
    }}
    QFrame#BannerInfo {{
        background-color: {t['surface_alt']};
        border: 1px solid {t['border']};
        border-radius: 6px;
    }}
    QLabel {{
        background: transparent;
        color: {t['text']};
    }}
    QLabel#Muted {{
        color: {t['text_muted']};
        font-size: 12px;
    }}
    QLabel#SectionTitle {{
        font-size: 16px;
        font-weight: 700;
    }}
    QLabel#BrandTitle {{
        font-size: 18px;
        font-weight: 800;
        color: {t['accent_line']};
    }}
    QLabel#MetricValue {{
        font-family: "JetBrains Mono", "DejaVu Sans Mono", monospace;
        font-size: 20px;
        font-weight: 700;
    }}
    QPushButton {{
        background-color: {t['surface_alt']};
        color: {t['text']};
        border: 1px solid {t['border']};
        border-radius: 6px;
        padding: 8px 14px;
        min-height: 28px;
        font-weight: 600;
    }}
    QPushButton:hover {{
        border-color: {t['accent_line']};
        background-color: {t['surface']};
    }}
    QPushButton:focus {{
        border: 2px solid {t['focus']};
    }}
    QPushButton:disabled {{
        opacity: 0.45;
        color: {t['text_muted']};
    }}
    QPushButton[primary="true"] {{
        background-color: {t['accent']};
        color: {t['accent_text']};
        border: 1px solid {t['accent']};
    }}
    QPushButton[primary="true"]:hover {{
        background-color: {t['accent_hover']};
        border-color: {t['accent_hover']};
    }}
    QPushButton[nav="true"] {{
        text-align: left;
        background-color: transparent;
        border: 1px solid transparent;
        border-radius: 6px;
        padding: 10px 14px;
        font-size: 13px;
        font-weight: 600;
    }}
    QPushButton[nav="true"]:hover {{
        background-color: {t['surface_alt']};
        border-color: {t['border_subtle']};
    }}
    QPushButton[nav="true"]:checked {{
        background-color: {t['accent_soft']};
        border-color: {t['accent_line']};
        color: {t['text']};
    }}
    QPushButton[modeCard="true"] {{
        text-align: left;
        padding: 12px 14px;
        min-height: 44px;
        background-color: {t['surface_alt']};
        border: 1px solid {t['border']};
        border-radius: 6px;
    }}
    QPushButton[modeCard="true"]:checked {{
        background-color: {t['accent']};
        border-color: {t['accent']};
        color: {t['accent_text']};
    }}
    QComboBox, QSpinBox, QLineEdit {{
        background-color: {t['surface_alt']};
        color: {t['text']};
        border: 1px solid {t['border']};
        border-radius: 6px;
        padding: 6px 10px;
        min-height: 28px;
    }}
    QComboBox:focus, QSpinBox:focus, QLineEdit:focus {{
        border: 2px solid {t['focus']};
    }}
    QCheckBox {{
        background: transparent;
        spacing: 10px;
        font-weight: 600;
        padding: 4px 0;
    }}
    QCheckBox::indicator {{
        width: 20px;
        height: 20px;
        border-radius: 4px;
        border: 2px solid {t['border']};
        background-color: {t['surface_alt']};
    }}
    QCheckBox::indicator:checked {{
        background-color: {t['accent']};
        border-color: {t['accent']};
    }}
    QCheckBox:focus {{
        color: {t['focus']};
    }}
    QSlider {{
        background: transparent;
    }}
    QSlider::groove:horizontal {{
        height: 6px;
        background: {t['border_subtle']};
        border-radius: 3px;
    }}
    QSlider::sub-page:horizontal {{
        background: {t['accent']};
        border-radius: 3px;
    }}
    QSlider::handle:horizontal {{
        background: {t['text']};
        border: 2px solid {t['accent']};
        width: 16px;
        height: 16px;
        margin: -6px 0;
        border-radius: 8px;
    }}
    QSlider::groove:vertical {{
        width: 6px;
        background: {t['border_subtle']};
        border-radius: 3px;
    }}
    QSlider::add-page:vertical {{
        background: {t['accent']};
        border-radius: 3px;
    }}
    QSlider::handle:vertical {{
        background: {t['text']};
        border: 2px solid {t['accent']};
        width: 14px;
        height: 14px;
        margin: 0 -5px;
        border-radius: 7px;
    }}
    QScrollArea {{
        border: none;
        background: transparent;
    }}
    """


class TelemetryGauge(QWidget):
    """Custom QPainter arc gauge for live temperature or fan RPM."""

    def __init__(self, title: str, unit: str, max_val: float, color_key: str) -> None:
        super().__init__()
        self.title = title
        self.unit = unit
        self.max_val = max_val
        self.color_key = color_key
        self.value: Optional[float] = None
        self.subtext: str = ""
        self.theme: dict[str, str] = THEMES["dark"]
        self.setMinimumSize(116, 136)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Fixed)

    def set_theme(self, theme: dict[str, str]) -> None:
        self.theme = theme
        self.update()

    def set_reading(self, value: Optional[float], subtext: str = "") -> None:
        self.value = value
        self.subtext = subtext
        self.update()

    def paintEvent(self, _event: Any) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)

        side = max(48, min(self.width() - 24, self.height() - 38))
        cx = self.width() / 2.0
        cy = (self.height() - 18) / 2.0 + 4
        rect = QRectF(cx - side / 2.0, cy - side / 2.0, side, side)

        # Background track (240 deg arc)
        track_pen = QPen(QColor(self.theme["border_subtle"]), 8, Qt.SolidLine, Qt.RoundCap)
        p.setPen(track_pen)
        p.drawArc(rect, 210 * 16, -240 * 16)

        # Active arc
        if self.value is not None and self.max_val > 0:
            ratio = max(0.0, min(1.0, self.value / self.max_val))
            arc_pen = QPen(QColor(self.theme[self.color_key]), 8, Qt.SolidLine, Qt.RoundCap)
            p.setPen(arc_pen)
            p.drawArc(rect, 210 * 16, int(-240 * 16 * ratio))

        # Center value
        p.setPen(QColor(self.theme["text"]))
        val_font = QFont("JetBrains Mono", 16, QFont.Bold)
        p.setFont(val_font)
        txt = "--" if self.value is None else (f"{int(round(self.value))}" if self.unit == "RPM" else f"{self.value:.0f}{self.unit}")
        p.drawText(QRectF(0, cy - 22, self.width(), 28), Qt.AlignCenter, txt)

        # Unit / subtext
        p.setPen(QColor(self.theme["text_muted"]))
        sub_font = QFont("Noto Sans", 9)
        p.setFont(sub_font)
        sub_line = self.subtext if self.subtext else (self.unit if self.unit == "RPM" else "")
        if sub_line:
            p.drawText(QRectF(0, cy + 6, self.width(), 18), Qt.AlignCenter, sub_line)

        # Bottom title
        title_font = QFont("Noto Sans", 10, QFont.DemiBold)
        p.setFont(title_font)
        p.setPen(QColor(self.theme["text"]))
        p.drawText(QRectF(0, self.height() - 24, self.width(), 20), Qt.AlignCenter, self.title)
        p.end()


class LiveChart(QWidget):
    """Rolling 60-sample multi-series telemetry chart painted natively with QPainter."""

    def __init__(self, title: str, unit: str, y_max: float, series: list[tuple[str, str]]) -> None:
        super().__init__()
        self.title = title
        self.unit = unit
        self.y_max = y_max
        self.series_meta = series  # [(name, theme_color_key), ...]
        self.history: dict[str, Deque[Optional[float]]] = {
            name: collections.deque([None] * 60, maxlen=60) for name, _ in series
        }
        self.theme: dict[str, str] = THEMES["dark"]
        self.setMinimumHeight(180)
        self.setSizePolicy(QSizePolicy.Expanding, QSizePolicy.Expanding)

    def set_theme(self, theme: dict[str, str]) -> None:
        self.theme = theme
        self.update()

    def push(self, values: dict[str, Optional[float]]) -> None:
        for name, _ in self.series_meta:
            self.history[name].append(values.get(name))
        self.update()

    def paintEvent(self, _event: Any) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)

        w, h = self.width(), self.height()
        pad_l, pad_r, pad_t, pad_b = 48, 16, 30, 24
        plot = QRectF(pad_l, pad_t, max(10, w - pad_l - pad_r), max(10, h - pad_t - pad_b))

        # Title + live legend
        p.setPen(QColor(self.theme["text"]))
        p.setFont(QFont("Noto Sans", 10, QFont.Bold))
        p.drawText(QRectF(pad_l, 4, 220, 20), Qt.AlignLeft | Qt.AlignVCenter, self.title)

        lx = w - pad_r
        p.setFont(QFont("JetBrains Mono", 9))
        for name, ckey in reversed(self.series_meta):
            latest = self.history[name][-1]
            lbl = f"{name}: --" if latest is None else f"{name}: {latest:.0f}{self.unit}"
            tw = p.fontMetrics().horizontalAdvance(lbl) + 18
            lx -= tw
            p.setPen(QColor(self.theme[ckey]))
            p.drawText(QRectF(lx, 4, tw, 20), Qt.AlignRight | Qt.AlignVCenter, lbl)

        # Horizontal guides (0%, 50%, 100%)
        p.setFont(QFont("JetBrains Mono", 8))
        for frac in (0.0, 0.5, 1.0):
            y = plot.bottom() - frac * plot.height()
            p.setPen(QPen(QColor(self.theme["border_subtle"]), 1, Qt.DashLine))
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y))
            p.setPen(QColor(self.theme["text_muted"]))
            p.drawText(QRectF(2, y - 8, pad_l - 8, 16), Qt.AlignRight | Qt.AlignVCenter, f"{int(self.y_max * frac)}")

        # Plot frame
        p.setPen(QPen(QColor(self.theme["border_subtle"]), 1))
        p.drawRect(plot)

        # Series lines
        for name, ckey in self.series_meta:
            pts = list(self.history[name])
            path = QPainterPath()
            started = False
            for idx, val in enumerate(pts):
                if val is None:
                    started = False
                    continue
                x = plot.left() + (idx / max(1, len(pts) - 1)) * plot.width()
                clamped = max(0.0, min(self.y_max, val))
                y = plot.bottom() - (clamped / self.y_max) * plot.height()
                if not started:
                    path.moveTo(x, y)
                    started = True
                else:
                    path.lineTo(x, y)
            p.setPen(QPen(QColor(self.theme[ckey]), 2.2))
            p.drawPath(path)

        p.end()


class FanCurveCanvas(QWidget):
    """Visual CPU/GPU temperature-vs-fan-% curve canvas with live temperature markers."""

    def __init__(self) -> None:
        super().__init__()
        self.setMinimumHeight(185)
        self.theme = THEMES["dark"]
        self.cpu_points: list[list[int]] = [[45, 25], [55, 35], [65, 50], [75, 70], [85, 90], [92, 100]]
        self.gpu_points: list[list[int]] = [[45, 20], [55, 35], [65, 55], [75, 75], [82, 95], [88, 100]]
        self.live_cpu_t: Optional[float] = None
        self.live_gpu_t: Optional[float] = None

    def set_theme(self, theme: dict[str, str]) -> None:
        self.theme = theme
        self.update()

    def set_curves(self, cpu_pts: list[list[int]], gpu_pts: list[list[int]]) -> None:
        self.cpu_points = sorted([[int(a), int(b)] for a, b in cpu_pts], key=lambda x: x[0])
        self.gpu_points = sorted([[int(a), int(b)] for a, b in gpu_pts], key=lambda x: x[0])
        self.update()

    def set_live_temps(self, cpu_t: Optional[float], gpu_t: Optional[float]) -> None:
        self.live_cpu_t = cpu_t
        self.live_gpu_t = gpu_t
        self.update()

    def paintEvent(self, _ev: Any) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)

        rect = self.rect()
        plot = QRectF(42, 26, max(120, rect.width() - 56), max(80, rect.height() - 50))

        # Legend header
        f_title = QFont("Inter", 9)
        f_title.setBold(True)
        p.setFont(f_title)
        p.setPen(QColor(self.theme["text"]))
        p.drawText(int(plot.left()), 16, "Sıcaklık (°C) -> Hedef Fan (%)")

        lx = plot.right() - 125
        for label, ckey in (("CPU", "chart_cpu"), ("GPU", "chart_gpu")):
            p.setPen(QPen(QColor(self.theme[ckey]), 3))
            p.drawLine(int(lx), 12, int(lx + 14), 12)
            p.setPen(QColor(self.theme["text_muted"]))
            p.drawText(int(lx + 19), 16, label)
            lx += 62

        # Grid
        f_axis = QFont("Inter", 8)
        p.setFont(f_axis)
        grid_pen = QPen(QColor(self.theme["border_subtle"]), 1)
        for pct in (0, 25, 50, 75, 100):
            y = plot.bottom() - (pct / 100.0) * plot.height()
            p.setPen(grid_pen)
            p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y))
            p.setPen(QColor(self.theme["text_muted"]))
            p.drawText(QRectF(2, y - 8, 36, 16), Qt.AlignRight | Qt.AlignVCenter, f"{pct}%")

        t_min, t_max = 30.0, 100.0
        for tc in (30, 45, 60, 75, 90, 100):
            x = plot.left() + ((tc - t_min) / (t_max - t_min)) * plot.width()
            p.setPen(grid_pen)
            p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()))
            p.setPen(QColor(self.theme["text_muted"]))
            p.drawText(QRectF(x - 16, plot.bottom() + 4, 32, 16), Qt.AlignCenter, f"{tc}°")

        def _xy(temp_c: float, pct: float) -> QPointF:
            tx = max(t_min, min(t_max, temp_c))
            ty = max(0.0, min(100.0, pct))
            return QPointF(
                plot.left() + ((tx - t_min) / (t_max - t_min)) * plot.width(),
                plot.bottom() - (ty / 100.0) * plot.height(),
            )

        # Live temperature vertical markers
        for live_t, ckey in ((self.live_cpu_t, "chart_cpu"), (self.live_gpu_t, "chart_gpu")):
            if live_t is not None and live_t > 0:
                pt = _xy(live_t, 0)
                pen = QPen(QColor(self.theme[ckey]), 1.2, Qt.DashLine)
                p.setPen(pen)
                p.drawLine(QPointF(pt.x(), plot.top()), QPointF(pt.x(), plot.bottom()))

        # Curve polylines + point dots
        for pts, ckey in ((self.cpu_points, "chart_cpu"), (self.gpu_points, "chart_gpu")):
            if not pts:
                continue
            path = QPainterPath()
            col = QColor(self.theme[ckey])
            for idx, (tc, pct) in enumerate(pts):
                qpt = _xy(float(tc), float(pct))
                if idx == 0:
                    path.moveTo(qpt)
                else:
                    path.lineTo(qpt)
            p.setPen(QPen(col, 2.4))
            p.drawPath(path)
            p.setBrush(col)
            p.setPen(QPen(QColor(self.theme["surface"]), 1.5))
            for tc, pct in pts:
                p.drawEllipse(_xy(float(tc), float(pct)), 4.0, 4.0)

        p.end()


def ipc_call(payload: dict[str, Any], sock_path: Path = DEFAULT_SOCKET) -> Optional[dict[str, Any]]:
    if not sock_path.exists():
        return None
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(2.5)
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


class NitroSenseWindow(QMainWindow):
    def __init__(self) -> None:
        super().__init__()
        self.setWindowTitle("NitroSense Linux")
        self.resize(1040, 680)
        self.setMinimumSize(820, 560)

        self.hw = NitroSenseBackend()
        self.cfg = load_config(DEFAULT_CONFIG)
        self.theme_name = "dark"
        self.monitoring_paused = False
        self.selected_kb_color = QColor("#FF001E")
        self._syncing_ui = False
        self._first_load_done = False
        self._config_loaded = False
        self._force_quit = False
        self._fan_curve_dirty = False
        self._gpu_dirty = False
        self._gpu_power_writable = False
        self._eq_dirty = False
        self.tray_icon: Optional[QSystemTrayIcon] = None
        self._gui_prefs = self._load_gui_prefs()

        self._app_icon = load_app_icon()
        if not self._app_icon.isNull():
            self.setWindowIcon(self._app_icon)

        self._build_ui()
        self._setup_tray()
        self._apply_theme("dark")
        self._bind_shortcuts()

        self.timer = QTimer(self)
        self.timer.setInterval(1200)
        self.timer.timeout.connect(self.refresh_state)
        self.timer.start()
        QTimer.singleShot(50, self.refresh_state)

    @staticmethod
    def _load_gui_prefs() -> dict[str, Any]:
        prefs: dict[str, Any] = {"close_to_tray": True}
        if USER_GUI_STATE.exists():
            try:
                loaded = json.loads(USER_GUI_STATE.read_text(encoding="utf-8"))
                if isinstance(loaded, dict):
                    prefs.update(loaded)
            except Exception:
                pass
        return prefs

    def _save_gui_prefs(self) -> None:
        try:
            USER_GUI_STATE.parent.mkdir(parents=True, exist_ok=True)
            USER_GUI_STATE.write_text(json.dumps(self._gui_prefs, indent=2), encoding="utf-8")
        except Exception:
            pass

    def _setup_tray(self) -> None:
        if not QSystemTrayIcon.isSystemTrayAvailable():
            return
        tray = QSystemTrayIcon(self._app_icon, self)
        tray.setToolTip("NitroSense Linux")

        menu = QMenu(self)
        act_toggle = QAction("Göster / Gizle", self)
        act_toggle.triggered.connect(self._toggle_window_visibility)
        menu.addAction(act_toggle)
        menu.addSeparator()

        prof_menu = menu.addMenu("Profil")
        for key, label in (("eco", "Eko"), ("quiet", "Sessiz"), ("balanced", "Dengeli"), ("performance", "Performans")):
            act = QAction(label, self)
            act.triggered.connect(lambda _c=False, k=key: self.on_select_profile(k))
            prof_menu.addAction(act)

        fan_menu = menu.addMenu("Fan")
        act_fa = QAction("Otomatik", self)
        act_fa.triggered.connect(lambda: self.on_fan_mode("auto"))
        fan_menu.addAction(act_fa)
        act_fm = QAction("Maksimum", self)
        act_fm.triggered.connect(lambda: self.on_fan_mode("max"))
        fan_menu.addAction(act_fm)

        dts_menu = menu.addMenu("Ses (DTS:X)")
        for key, label in (
            ("off", "Kapalı (Ham)"),
            ("music", "Müzik"),
            ("movie", "Film"),
            ("voice", "Ses"),
            ("shooter", "Oyun: Nişancı"),
            ("rpg", "Oyun: RPG"),
            ("headphone", "Kulaklık / Harici"),
        ):
            act = QAction(label, self)
            act.triggered.connect(lambda _c=False, k=key: self.on_select_dts_mode(k))
            dts_menu.addAction(act)

        menu.addSeparator()
        act_quit = QAction("Çıkış", self)
        act_quit.triggered.connect(self.quit_application)
        menu.addAction(act_quit)

        tray.setContextMenu(menu)
        tray.activated.connect(self._on_tray_activated)
        tray.show()
        self.tray_icon = tray

    def _toggle_window_visibility(self) -> None:
        if self.isVisible() and not self.isMinimized():
            self.hide()
        else:
            self.showNormal()
            self.raise_()
            self.activateWindow()
            self.refresh_state()

    def _on_tray_activated(self, reason: QSystemTrayIcon.ActivationReason) -> None:
        if reason in (QSystemTrayIcon.Trigger, QSystemTrayIcon.DoubleClick):
            self._toggle_window_visibility()

    def quit_application(self) -> None:
        self._force_quit = True
        if self.tray_icon is not None:
            self.tray_icon.hide()
        QApplication.quit()

    def closeEvent(self, event: QCloseEvent) -> None:
        if (
            not self._force_quit
            and self.tray_icon is not None
            and self.tray_icon.isVisible()
            and getattr(self, "chk_close_to_tray", None) is not None
            and self.chk_close_to_tray.isChecked()
        ):
            event.ignore()
            self.hide()
            return
        if self.tray_icon is not None:
            self.tray_icon.hide()
        super().closeEvent(event)
        QApplication.quit()

    def _bind_shortcuts(self) -> None:
        QShortcut(QKeySequence("Ctrl+Q"), self, activated=self.quit_application)
        QShortcut(QKeySequence("Ctrl+R"), self, activated=self.refresh_state)
        QShortcut(QKeySequence("Ctrl+T"), self, activated=self.toggle_theme)

    def _build_ui(self) -> None:
        root = QWidget()
        self.setCentralWidget(root)
        outer = QHBoxLayout(root)
        outer.setContentsMargins(0, 0, 0, 0)
        outer.setSpacing(0)

        # Sidebar navigation (matches real working NitroSense 5.2.84 sections)
        sidebar = QFrame()
        sidebar.setObjectName("Sidebar")
        sidebar.setFixedWidth(210)
        sb_layout = QVBoxLayout(sidebar)
        sb_layout.setContentsMargins(14, 18, 14, 14)
        sb_layout.setSpacing(6)

        brand = QLabel("NITROSENSE")
        brand.setObjectName("BrandTitle")
        sb_layout.addWidget(brand)

        self.model_lbl = QLabel("Donanım okunuyor...")
        self.model_lbl.setObjectName("Muted")
        self.model_lbl.setWordWrap(True)
        sb_layout.addWidget(self.model_lbl)
        sb_layout.addSpacing(12)

        self.nav_group = QButtonGroup(self)
        self.nav_group.setExclusive(True)
        self.nav_buttons: list[QPushButton] = []
        nav_items = [
            ("Ana Sayfa", 0),
            ("Fan Kontrolü", 1),
            ("İzleme", 2),
            ("Ses (DTS:X)", 3),
            ("Sistem ve Pil", 4),
        ]
        for label, idx in nav_items:
            btn = QPushButton(label)
            btn.setProperty("nav", True)
            btn.setCheckable(True)
            btn.setCursor(Qt.PointingHandCursor)
            btn.clicked.connect(lambda _checked=False, i=idx: self.pages.setCurrentIndex(i))
            self.nav_group.addButton(btn, idx)
            self.nav_buttons.append(btn)
            sb_layout.addWidget(btn)
        self.nav_buttons[0].setChecked(True)

        sb_layout.addStretch(1)

        self.backend_lbl = QLabel("Sürücü: ...")
        self.backend_lbl.setObjectName("Muted")
        self.backend_lbl.setWordWrap(True)
        sb_layout.addWidget(self.backend_lbl)

        self.theme_btn = QPushButton("Açık Tema")
        self.theme_btn.setCursor(Qt.PointingHandCursor)
        self.theme_btn.clicked.connect(self.toggle_theme)
        sb_layout.addWidget(self.theme_btn)

        outer.addWidget(sidebar)

        # Main right pane: status banner + stacked pages
        right_wrap = QWidget()
        right_layout = QVBoxLayout(right_wrap)
        right_layout.setContentsMargins(20, 16, 20, 16)
        right_layout.setSpacing(12)

        # Top feedback / error / loading banner (R-27 UI states)
        self.banner_frame = QFrame()
        self.banner_frame.setObjectName("BannerInfo")
        b_lay = QHBoxLayout(self.banner_frame)
        b_lay.setContentsMargins(12, 8, 12, 8)
        self.banner_lbl = QLabel("Sensörler ve WMI durumu yükleniyor...")
        self.banner_lbl.setWordWrap(True)
        b_lay.addWidget(self.banner_lbl, 1)
        self.banner_dismiss_btn = QPushButton("Kapat")
        self.banner_dismiss_btn.setCursor(Qt.PointingHandCursor)
        self.banner_dismiss_btn.clicked.connect(self.banner_frame.hide)
        b_lay.addWidget(self.banner_dismiss_btn)
        right_layout.addWidget(self.banner_frame)

        self.pages = QStackedWidget()
        self.pages.addWidget(self._build_home_page())
        self.pages.addWidget(self._build_fan_page())
        self.pages.addWidget(self._build_monitor_page())
        self.pages.addWidget(self._build_audio_page())
        self.pages.addWidget(self._build_system_page())
        right_layout.addWidget(self.pages, 1)

        outer.addWidget(right_wrap, 1)

    def _card(self) -> tuple[QFrame, QVBoxLayout]:
        f = QFrame()
        f.setObjectName("Card")
        lay = QVBoxLayout(f)
        lay.setContentsMargins(16, 14, 16, 14)
        lay.setSpacing(10)
        return f, lay

    def _build_home_page(self) -> QWidget:
        page = QWidget()
        lay = QVBoxLayout(page)
        lay.setContentsMargins(0, 0, 0, 0)
        lay.setSpacing(14)

        # Header strip: AC / Battery + Active Profile
        top_card, top_lay = self._card()
        top_row = QHBoxLayout()
        self.power_summary_lbl = QLabel("Güç: okunuyor...")
        self.power_summary_lbl.setObjectName("SectionTitle")
        top_row.addWidget(self.power_summary_lbl, 1)

        self.refresh_btn = QPushButton("Yenile")
        self.refresh_btn.setCursor(Qt.PointingHandCursor)
        self.refresh_btn.clicked.connect(self.refresh_state)
        top_row.addWidget(self.refresh_btn)
        top_lay.addLayout(top_row)

        self.ac_hint_lbl = QLabel("")
        self.ac_hint_lbl.setObjectName("Muted")
        top_lay.addWidget(self.ac_hint_lbl)
        lay.addWidget(top_card)

        # Asymmetric two-column body: Left = Operating Modes, Right = Gauges + dGPU
        body = QHBoxLayout()
        body.setSpacing(14)

        # Left column: Operating modes
        mode_card, mode_lay = self._card()
        m_title = QLabel("Sistem Kullanım Modu")
        m_title.setObjectName("SectionTitle")
        mode_lay.addWidget(m_title)

        m_desc = QLabel("Donanımın desteklediği WMI profilleri")
        m_desc.setObjectName("Muted")
        mode_lay.addWidget(m_desc)

        self.mode_group = QButtonGroup(self)
        self.mode_group.setExclusive(True)
        self.mode_buttons: dict[str, QPushButton] = {}
        for key in ("eco", "quiet", "balanced", "performance", "turbo"):
            tr_name, tr_hint = PROFILE_LABELS[key]
            btn = QPushButton(f"{tr_name}\n{tr_hint}")
            btn.setProperty("modeCard", True)
            btn.setCheckable(True)
            btn.setCursor(Qt.PointingHandCursor)
            btn.clicked.connect(lambda _c=False, k=key: self.on_select_profile(k))
            self.mode_group.addButton(btn)
            self.mode_buttons[key] = btn
            mode_lay.addWidget(btn)
        mode_lay.addStretch(1)
        body.addWidget(mode_card, 5)

        # Right column: Live Gauges + dGPU summary
        right_col = QVBoxLayout()
        right_col.setSpacing(14)

        gauge_card, gauge_lay = self._card()
        g_title = QLabel("Anlık Sıcaklık ve Fan")
        g_title.setObjectName("SectionTitle")
        gauge_lay.addWidget(g_title)

        grid = QGridLayout()
        grid.setSpacing(8)
        self.g_cpu_temp = TelemetryGauge("CPU", "°C", 105.0, "chart_cpu")
        self.g_gpu_temp = TelemetryGauge("GPU", "°C", 100.0, "chart_gpu")
        self.g_sys_temp = TelemetryGauge("Sistem", "°C", 90.0, "chart_sys")
        self.g_cpu_fan = TelemetryGauge("CPU Fan", "RPM", 7500.0, "chart_cpu")
        self.g_gpu_fan = TelemetryGauge("GPU Fan", "RPM", 7500.0, "chart_gpu")

        grid.addWidget(self.g_cpu_temp, 0, 0)
        grid.addWidget(self.g_gpu_temp, 0, 1)
        grid.addWidget(self.g_sys_temp, 0, 2)
        grid.addWidget(self.g_cpu_fan, 1, 0)
        grid.addWidget(self.g_gpu_fan, 1, 1)

        self.gauges = [self.g_cpu_temp, self.g_gpu_temp, self.g_sys_temp, self.g_cpu_fan, self.g_gpu_fan]
        gauge_lay.addLayout(grid)
        right_col.addWidget(gauge_card)

        gpu_card, gpu_lay = self._card()
        gpu_title = QLabel("Ayrık Grafik Birimi (dGPU)")
        gpu_title.setObjectName("SectionTitle")
        gpu_lay.addWidget(gpu_title)
        self.home_gpu_lbl = QLabel("dGPU verisi bekleniyor...")
        self.home_gpu_lbl.setWordWrap(True)
        gpu_lay.addWidget(self.home_gpu_lbl)
        right_col.addWidget(gpu_card)

        body.addLayout(right_col, 7)
        lay.addLayout(body, 1)
        return page

    def _build_fan_page(self) -> QWidget:
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        container = QWidget()
        lay = QVBoxLayout(container)
        lay.setContentsMargins(0, 0, 4, 0)
        lay.setSpacing(14)

        mode_card, mode_lay = self._card()
        title = QLabel("Fan Kontrolü")
        title.setObjectName("SectionTitle")
        mode_lay.addWidget(title)

        self.fan_status_lbl = QLabel("Mevcut mod: okunuyor...")
        self.fan_status_lbl.setObjectName("Muted")
        mode_lay.addWidget(self.fan_status_lbl)

        btn_row = QHBoxLayout()
        self.btn_fan_auto = QPushButton("Oto")
        self.btn_fan_max = QPushButton("Maks")
        self.btn_fan_custom = QPushButton("Özel")
        for b, mode in ((self.btn_fan_auto, "auto"), (self.btn_fan_max, "max"), (self.btn_fan_custom, "custom")):
            b.setCheckable(True)
            b.setCursor(Qt.PointingHandCursor)
            b.clicked.connect(lambda _c=False, m=mode: self.on_fan_mode(m))
            btn_row.addWidget(b)
        mode_lay.addLayout(btn_row)
        lay.addWidget(mode_card)

        # Custom sliders card
        custom_card, c_lay = self._card()
        c_title = QLabel("Sabit Özel Fan Hızı (%0 - %100)")
        c_title.setObjectName("SectionTitle")
        c_lay.addWidget(c_title)

        c_note = QLabel("0 değeri ilgili fanı otomatik kontrole bırakır. Klavye ile ok tuşlarını veya sayı kutularını kullanabilirsiniz.")
        c_note.setObjectName("Muted")
        c_note.setWordWrap(True)
        c_lay.addWidget(c_note)

        # CPU slider row
        cpu_row = QHBoxLayout()
        cpu_lbl = QLabel("CPU Fan (%)")
        cpu_lbl.setFixedWidth(110)
        self.cpu_slider = QSlider(Qt.Horizontal)
        self.cpu_slider.setRange(0, 100)
        self.cpu_slider.setCursor(Qt.PointingHandCursor)
        self.cpu_spin = QSpinBox()
        self.cpu_spin.setRange(0, 100)
        self.cpu_spin.setSuffix("%")
        self.cpu_rpm_lbl = QLabel("-- RPM")
        self.cpu_rpm_lbl.setFixedWidth(95)
        self.cpu_slider.valueChanged.connect(self.cpu_spin.setValue)
        self.cpu_spin.valueChanged.connect(self.cpu_slider.setValue)
        cpu_row.addWidget(cpu_lbl)
        cpu_row.addWidget(self.cpu_slider, 1)
        cpu_row.addWidget(self.cpu_spin)
        cpu_row.addWidget(self.cpu_rpm_lbl)
        c_lay.addLayout(cpu_row)

        # GPU slider row
        gpu_row = QHBoxLayout()
        gpu_lbl = QLabel("GPU Fan (%)")
        gpu_lbl.setFixedWidth(110)
        self.gpu_slider = QSlider(Qt.Horizontal)
        self.gpu_slider.setRange(0, 100)
        self.gpu_slider.setCursor(Qt.PointingHandCursor)
        self.gpu_spin = QSpinBox()
        self.gpu_spin.setRange(0, 100)
        self.gpu_spin.setSuffix("%")
        self.gpu_rpm_lbl = QLabel("-- RPM")
        self.gpu_rpm_lbl.setFixedWidth(95)
        self.gpu_slider.valueChanged.connect(self.gpu_spin.setValue)
        self.gpu_spin.valueChanged.connect(self.gpu_slider.setValue)
        gpu_row.addWidget(gpu_lbl)
        gpu_row.addWidget(self.gpu_slider, 1)
        gpu_row.addWidget(self.gpu_spin)
        gpu_row.addWidget(self.gpu_rpm_lbl)
        c_lay.addLayout(gpu_row)

        apply_row = QHBoxLayout()
        apply_row.addStretch(1)
        self.btn_apply_custom_fan = QPushButton("Özel Hızları Uygula")
        self.btn_apply_custom_fan.setProperty("primary", True)
        self.btn_apply_custom_fan.setCursor(Qt.PointingHandCursor)
        self.btn_apply_custom_fan.clicked.connect(self.on_apply_custom_fan)
        apply_row.addWidget(self.btn_apply_custom_fan)
        c_lay.addLayout(apply_row)
        lay.addWidget(custom_card)

        # Graphical temperature-based fan curve editor card
        curve_card, fc_lay = self._card()
        fc_head = QHBoxLayout()
        fc_title = QLabel("Sıcaklığa Göre Fan Eğrisi (nitrosensed)")
        fc_title.setObjectName("SectionTitle")
        fc_head.addWidget(fc_title, 1)

        self.chk_fan_curve = QCheckBox("Otomatik Fan Eğrisini Etkinleştir")
        self.chk_fan_curve.setCursor(Qt.PointingHandCursor)
        self.chk_fan_curve.toggled.connect(self.on_fan_curve_toggled)
        fc_head.addWidget(self.chk_fan_curve)
        fc_lay.addLayout(fc_head)

        self.fan_curve_canvas = FanCurveCanvas()
        fc_lay.addWidget(self.fan_curve_canvas)

        fc_grid = QGridLayout()
        fc_grid.setSpacing(6)
        fc_grid.addWidget(QLabel("Nokta"), 0, 0)
        fc_grid.addWidget(QLabel("CPU °C"), 1, 0)
        fc_grid.addWidget(QLabel("CPU %"), 2, 0)
        fc_grid.addWidget(QLabel("GPU °C"), 3, 0)
        fc_grid.addWidget(QLabel("GPU %"), 4, 0)

        self.curve_cpu_spins: list[tuple[QSpinBox, QSpinBox]] = []
        self.curve_gpu_spins: list[tuple[QSpinBox, QSpinBox]] = []
        default_cpu = [[45, 25], [55, 35], [65, 50], [75, 70], [85, 90], [92, 100]]
        default_gpu = [[45, 20], [55, 35], [65, 55], [75, 75], [82, 95], [88, 100]]
        for idx in range(6):
            hdr = QLabel(f"#{idx + 1}")
            hdr.setObjectName("Muted")
            hdr.setAlignment(Qt.AlignCenter)
            fc_grid.addWidget(hdr, 0, idx + 1)

            ct = QSpinBox()
            ct.setRange(30, 100)
            ct.setSuffix("°")
            ct.setValue(default_cpu[idx][0])
            cp = QSpinBox()
            cp.setRange(20, 100)
            cp.setSuffix("%")
            cp.setValue(default_cpu[idx][1])

            gt = QSpinBox()
            gt.setRange(30, 100)
            gt.setSuffix("°")
            gt.setValue(default_gpu[idx][0])
            gp = QSpinBox()
            gp.setRange(20, 100)
            gp.setSuffix("%")
            gp.setValue(default_gpu[idx][1])

            for sp in (ct, cp, gt, gp):
                sp.valueChanged.connect(self._on_fan_curve_edited)

            fc_grid.addWidget(ct, 1, idx + 1)
            fc_grid.addWidget(cp, 2, idx + 1)
            fc_grid.addWidget(gt, 3, idx + 1)
            fc_grid.addWidget(gp, 4, idx + 1)
            self.curve_cpu_spins.append((ct, cp))
            self.curve_gpu_spins.append((gt, gp))

        fc_lay.addLayout(fc_grid)

        fc_foot = QHBoxLayout()
        fc_foot.addWidget(QLabel("Histerezis (°C):"))
        self.spin_curve_hyst = QSpinBox()
        self.spin_curve_hyst.setRange(1, 15)
        self.spin_curve_hyst.setValue(3)
        self.spin_curve_hyst.setSuffix("°C")
        self.spin_curve_hyst.valueChanged.connect(self._on_fan_curve_edited)
        fc_foot.addWidget(self.spin_curve_hyst)
        fc_foot.addStretch(1)

        self.btn_save_fan_curve = QPushButton("Eğriyi Kaydet ve Uygula")
        self.btn_save_fan_curve.setProperty("primary", True)
        self.btn_save_fan_curve.setCursor(Qt.PointingHandCursor)
        self.btn_save_fan_curve.clicked.connect(self.on_save_fan_curve)
        fc_foot.addWidget(self.btn_save_fan_curve)
        fc_lay.addLayout(fc_foot)
        lay.addWidget(curve_card)

        lay.addStretch(1)
        scroll.setWidget(container)
        return scroll

    def _build_monitor_page(self) -> QWidget:
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        container = QWidget()
        lay = QVBoxLayout(container)
        lay.setContentsMargins(0, 0, 4, 0)
        lay.setSpacing(12)

        top_bar = QHBoxLayout()
        t_lbl = QLabel("Canlı Donanım İzleme (Son 60 Örnek)")
        t_lbl.setObjectName("SectionTitle")
        top_bar.addWidget(t_lbl, 1)

        self.pause_btn = QPushButton("Grafiği Duraklat")
        self.pause_btn.setCursor(Qt.PointingHandCursor)
        self.pause_btn.clicked.connect(self.on_toggle_pause)
        top_bar.addWidget(self.pause_btn)
        lay.addLayout(top_bar)

        t_card, t_lay = self._card()
        self.temp_chart = LiveChart(
            "Sıcaklıklar (°C)",
            "°C",
            105.0,
            [("CPU", "chart_cpu"), ("GPU", "chart_gpu"), ("Sistem", "chart_sys")],
        )
        self.temp_chart.setMinimumHeight(165)
        t_lay.addWidget(self.temp_chart)
        lay.addWidget(t_card)

        f_card, f_lay = self._card()
        self.fan_chart = LiveChart(
            "Fan Devri (RPM)",
            " RPM",
            7500.0,
            [("CPU Fan", "chart_cpu"), ("GPU Fan", "chart_gpu")],
        )
        self.fan_chart.setMinimumHeight(165)
        f_lay.addWidget(self.fan_chart)
        lay.addWidget(f_card)

        # RTX 4050 NVML GPU Power Limit & Clock Control card
        oc_card, oc_lay = self._card()
        oc_head = QHBoxLayout()
        oc_title = QLabel("NVIDIA GPU Kontrolü (NVML Güç Limiti ve Saat Offseti)")
        oc_title.setObjectName("SectionTitle")
        oc_head.addWidget(oc_title, 1)

        self.btn_oc_apply = QPushButton("Nitro INI OC")
        self.btn_oc_apply.setCursor(Qt.PointingHandCursor)
        self.btn_oc_apply.clicked.connect(self.on_gpu_oc_apply)
        oc_head.addWidget(self.btn_oc_apply)

        self.btn_oc_reset = QPushButton("Varsayılana Sıfırla")
        self.btn_oc_reset.setCursor(Qt.PointingHandCursor)
        self.btn_oc_reset.clicked.connect(self.on_gpu_oc_reset)
        oc_head.addWidget(self.btn_oc_reset)
        oc_lay.addLayout(oc_head)

        self.oc_info_lbl = QLabel("GPU NVML bilgisi okunuyor...")
        self.oc_info_lbl.setObjectName("Muted")
        self.oc_info_lbl.setWordWrap(True)
        oc_lay.addWidget(self.oc_info_lbl)

        self.chk_gpu_oc_sync = QCheckBox("Profil değişiminde Nitro ANV15-41.ini OC tablosunu otomatik uygula")
        self.chk_gpu_oc_sync.setCursor(Qt.PointingHandCursor)
        self.chk_gpu_oc_sync.toggled.connect(self.on_gpu_oc_sync_toggled)
        oc_lay.addWidget(self.chk_gpu_oc_sync)

        pwr_row = QHBoxLayout()
        self.lbl_gpu_power = QLabel("GPU Güç Limiti (W)")
        self.lbl_gpu_power.setFixedWidth(145)
        self.sld_gpu_power = QSlider(Qt.Horizontal)
        self.sld_gpu_power.setRange(25, 75)
        self.sld_gpu_power.setValue(60)
        self.sld_gpu_power.setCursor(Qt.PointingHandCursor)
        self.spin_gpu_power = QSpinBox()
        self.spin_gpu_power.setRange(25, 75)
        self.spin_gpu_power.setValue(60)
        self.spin_gpu_power.setSuffix(" W")
        self.sld_gpu_power.valueChanged.connect(self._on_gpu_power_slider_changed)
        self.spin_gpu_power.valueChanged.connect(self._on_gpu_power_spin_changed)
        pwr_row.addWidget(self.lbl_gpu_power)
        pwr_row.addWidget(self.sld_gpu_power, 1)
        pwr_row.addWidget(self.spin_gpu_power)
        oc_lay.addLayout(pwr_row)

        clk_row = QHBoxLayout()
        clk_row.addWidget(QLabel("Çekirdek Offset:"))
        self.spin_gpu_core = QSpinBox()
        self.spin_gpu_core.setRange(-200, 250)
        self.spin_gpu_core.setSingleStep(10)
        self.spin_gpu_core.setSuffix(" MHz")
        self.spin_gpu_core.valueChanged.connect(self._mark_gpu_dirty)
        clk_row.addWidget(self.spin_gpu_core)

        clk_row.addSpacing(12)
        clk_row.addWidget(QLabel("Bellek Offset:"))
        self.spin_gpu_mem = QSpinBox()
        self.spin_gpu_mem.setRange(-500, 600)
        self.spin_gpu_mem.setSingleStep(25)
        self.spin_gpu_mem.setSuffix(" MHz")
        self.spin_gpu_mem.valueChanged.connect(self._mark_gpu_dirty)
        clk_row.addWidget(self.spin_gpu_mem)

        clk_row.addStretch(1)
        self.btn_gpu_apply = QPushButton("GPU Ayarlarını Uygula")
        self.btn_gpu_apply.setProperty("primary", True)
        self.btn_gpu_apply.setCursor(Qt.PointingHandCursor)
        self.btn_gpu_apply.clicked.connect(self.on_gpu_control_apply)
        clk_row.addWidget(self.btn_gpu_apply)
        oc_lay.addLayout(clk_row)
        lay.addWidget(oc_card)

        lay.addStretch(1)
        scroll.setWidget(container)
        return scroll

    def _build_audio_page(self) -> QWidget:
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        container = QWidget()
        lay = QVBoxLayout(container)
        lay.setContentsMargins(0, 0, 4, 0)
        lay.setSpacing(14)

        head_card, head_lay = self._card()
        h_title = QLabel("DTS:X Ultra Hoparlör Ses İşleme (Acer 1025:1758)")
        h_title.setObjectName("SectionTitle")
        head_lay.addWidget(h_title)

        self.dts_status_lbl = QLabel("DTS durumu okunuyor...")
        self.dts_status_lbl.setObjectName("Muted")
        self.dts_status_lbl.setWordWrap(True)
        head_lay.addWidget(self.dts_status_lbl)

        opts_row = QHBoxLayout()
        self.chk_dts_bass = QCheckBox("TBHDX Bas Güçlendirme")
        self.chk_dts_bass.setCursor(Qt.PointingHandCursor)
        self.chk_dts_bass.toggled.connect(self.on_dts_option_changed)
        opts_row.addWidget(self.chk_dts_bass)

        self.chk_dts_dialog = QCheckBox("Diyalog Netliği (Dialog Enhancement)")
        self.chk_dts_dialog.setCursor(Qt.PointingHandCursor)
        self.chk_dts_dialog.toggled.connect(self.on_dts_option_changed)
        opts_row.addWidget(self.chk_dts_dialog)
        opts_row.addStretch(1)
        head_lay.addLayout(opts_row)
        lay.addWidget(head_card)

        modes_card, modes_lay = self._card()
        m_title = QLabel("Ses Profilleri (PipeWire filter-chain)")
        m_title.setObjectName("SectionTitle")
        modes_lay.addWidget(m_title)

        m_note = QLabel(
            "XPERI DTS APO4x (1.14.18.0) paketinden çıkarılan 44.1/48 kHz Realtek ALC245 "
            "biquad hoparlör kalibrasyon profilleri. Kulaklık veya HDMI takıldığında sistem otomatik geçer."
        )
        m_note.setObjectName("Muted")
        m_note.setWordWrap(True)
        modes_lay.addWidget(m_note)

        self.dts_mode_group = QButtonGroup(self)
        self.dts_mode_group.setExclusive(True)
        self.dts_mode_buttons: dict[str, QPushButton] = {}
        dts_grid = QGridLayout()
        dts_grid.setSpacing(10)
        dts_entries = [
            ("off", "Kapalı (Ham Ses)", "DTS filtresini devre dışı bırakır"),
            ("music", "Müzik", "Dengeli bas ve temiz tizler (9 biquad)"),
            ("movie", "Film", "Sinematik alt orta dolgunluk ve diyalog (10 biquad)"),
            ("voice", "Ses", "Konuşma ve toplantı için vokal odaklı (10 biquad)"),
            ("strategy", "Oyun: Strateji", "Dengeli sahne ve net uyarı sesleri (7 biquad)"),
            ("rpg", "Oyun: RPG", "Geniş atmosfer ve orkestral gövde (8 biquad)"),
            ("shooter", "Oyun: Nişancı", "Ayak sesi ve tiz yön vurgusu (10 biquad)"),
            ("custom", "Özel", "Temel nötr hoparlör kalibrasyonu (9 biquad)"),
            ("headphone", "Kulaklık / Harici Çıkış", "Dahili hoparlör telafisi olmadan kulaklık, Bluetooth veya harici hoparlör + 10-bant EQ"),
        ]
        for idx, (key, title, desc) in enumerate(dts_entries):
            btn = QPushButton(f"{title}\n{desc}")
            btn.setProperty("modeCard", True)
            btn.setCheckable(True)
            btn.setCursor(Qt.PointingHandCursor)
            btn.clicked.connect(lambda _c=False, k=key: self.on_select_dts_mode(k))
            self.dts_mode_group.addButton(btn)
            self.dts_mode_buttons[key] = btn
            if key == "headphone":
                dts_grid.addWidget(btn, idx // 2, 0, 1, 2)
            else:
                dts_grid.addWidget(btn, idx // 2, idx % 2)
        modes_lay.addLayout(dts_grid)
        lay.addWidget(modes_card)

        # 10-Band Eagle-GEQ Graphic Equalizer card
        eq_card, eq_lay = self._card()
        eq_head = QHBoxLayout()
        eq_title = QLabel("10-Bant Grafik Ekolayzır (DTS Eagle-GEQ)")
        eq_title.setObjectName("SectionTitle")
        eq_head.addWidget(eq_title, 1)

        self.chk_dts_eq = QCheckBox("Ekolayzırı Etkinleştir")
        self.chk_dts_eq.setCursor(Qt.PointingHandCursor)
        self.chk_dts_eq.toggled.connect(self.on_dts_option_changed)
        eq_head.addWidget(self.chk_dts_eq)
        eq_lay.addLayout(eq_head)

        eq_cols = QHBoxLayout()
        eq_cols.setSpacing(6)
        self.eq_sliders: list[QSlider] = []
        self.eq_val_labels: list[QLabel] = []
        for idx, freq in enumerate(EAGLE_GEQ_FREQS):
            col = QVBoxLayout()
            col.setSpacing(4)
            col.setAlignment(Qt.AlignHCenter)

            val_lbl = QLabel("0 dB")
            val_lbl.setObjectName("Muted")
            val_lbl.setAlignment(Qt.AlignCenter)
            val_lbl.setFixedWidth(48)

            sld = QSlider(Qt.Vertical)
            sld.setRange(-12, 12)
            sld.setValue(0)
            sld.setTickPosition(QSlider.TicksBothSides)
            sld.setTickInterval(6)
            sld.setMinimumHeight(120)
            sld.setCursor(Qt.PointingHandCursor)
            sld.valueChanged.connect(lambda v, lbl=val_lbl: self._on_eq_slider_changed(v, lbl))

            f_txt = f"{freq // 1000}k" if freq >= 1000 else f"{freq}"
            freq_lbl = QLabel(f"{f_txt} Hz")
            freq_lbl.setObjectName("Muted")
            freq_lbl.setAlignment(Qt.AlignCenter)

            col.addWidget(val_lbl)
            col.addWidget(sld, 1, Qt.AlignHCenter)
            col.addWidget(freq_lbl)
            eq_cols.addLayout(col)
            self.eq_sliders.append(sld)
            self.eq_val_labels.append(val_lbl)
        eq_lay.addLayout(eq_cols)

        eq_foot = QHBoxLayout()
        eq_foot.addStretch(1)
        self.btn_eq_reset = QPushButton("Sıfırla (0 dB)")
        self.btn_eq_reset.setCursor(Qt.PointingHandCursor)
        self.btn_eq_reset.clicked.connect(self.on_dts_eq_reset)
        eq_foot.addWidget(self.btn_eq_reset)

        self.btn_eq_apply = QPushButton("Ekolayzırı Uygula")
        self.btn_eq_apply.setProperty("primary", True)
        self.btn_eq_apply.setCursor(Qt.PointingHandCursor)
        self.btn_eq_apply.clicked.connect(self.on_dts_eq_apply)
        eq_foot.addWidget(self.btn_eq_apply)
        eq_lay.addLayout(eq_foot)
        lay.addWidget(eq_card)

        lay.addStretch(1)
        scroll.setWidget(container)
        return scroll

    def _build_system_page(self) -> QWidget:
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        container = QWidget()
        lay = QVBoxLayout(container)
        lay.setContentsMargins(0, 0, 4, 0)
        lay.setSpacing(14)

        # Auto Game Mode card
        gm_card, gm_lay = self._card()
        gm_head = QHBoxLayout()
        gm_title = QLabel("Oyun Algılama Otomasyonu (Auto Game Mode)")
        gm_title.setObjectName("SectionTitle")
        gm_head.addWidget(gm_title, 1)

        self.lbl_game_mode_status = QLabel("Durum: Beklemede")
        self.lbl_game_mode_status.setObjectName("Muted")
        gm_head.addWidget(self.lbl_game_mode_status)
        gm_lay.addLayout(gm_head)

        self.chk_gm_enable = QCheckBox("Oyun başladığında otomatik Performans ve DTS oyun moduna geç")
        self.chk_gm_enable.setCursor(Qt.PointingHandCursor)
        gm_lay.addWidget(self.chk_gm_enable)

        self.chk_gm_gamemoded = QCheckBox("GameMode (gamemoded) etkinliğini otomatik algıla")
        self.chk_gm_gamemoded.setChecked(True)
        self.chk_gm_gamemoded.setCursor(Qt.PointingHandCursor)
        gm_lay.addWidget(self.chk_gm_gamemoded)

        gm_grid = QGridLayout()
        gm_grid.setSpacing(8)
        gm_grid.addWidget(QLabel("Oyun Profili"), 0, 0)
        self.cmb_gm_profile = QComboBox()
        self.cmb_gm_profile.addItems(["Performans", "Turbo", "Dengeli"])
        gm_grid.addWidget(self.cmb_gm_profile, 0, 1)

        gm_grid.addWidget(QLabel("Oyun Fan Modu"), 0, 2)
        self.cmb_gm_fan = QComboBox()
        self.cmb_gm_fan.addItems(["Otomatik", "Maksimum"])
        gm_grid.addWidget(self.cmb_gm_fan, 0, 3)

        gm_grid.addWidget(QLabel("Oyun DTS Modu"), 1, 0)
        self.cmb_gm_dts = QComboBox()
        self.cmb_gm_dts.addItems(["Değiştirme", "Oyun: Nişancı", "Oyun: RPG", "Oyun: Strateji", "Film", "Müzik"])
        gm_grid.addWidget(self.cmb_gm_dts, 1, 1)

        gm_grid.addWidget(QLabel("İzlenen Süreçler"), 2, 0)
        self.txt_gm_procs = QLineEdit()
        self.txt_gm_procs.setPlaceholderText("gamescope, wine64-preloader, cs2, dota2, cyberpunk2077")
        gm_grid.addWidget(self.txt_gm_procs, 2, 1, 1, 3)
        gm_lay.addLayout(gm_grid)

        gm_foot = QHBoxLayout()
        gm_foot.addStretch(1)
        self.btn_gm_save = QPushButton("Oyun Otomasyonunu Kaydet")
        self.btn_gm_save.setProperty("primary", True)
        self.btn_gm_save.setCursor(Qt.PointingHandCursor)
        self.btn_gm_save.clicked.connect(self.on_save_game_mode)
        gm_foot.addWidget(self.btn_gm_save)
        gm_lay.addLayout(gm_foot)
        lay.addWidget(gm_card)

        # Tray / Window behavior card
        ui_card, ui_lay = self._card()
        ui_title = QLabel("Masaüstü ve Sistem Tepsisi")
        ui_title.setObjectName("SectionTitle")
        ui_lay.addWidget(ui_title)

        self.chk_close_to_tray = QCheckBox("Pencere kapatıldığında sistem tepsisine küçült")
        self.chk_close_to_tray.setCursor(Qt.PointingHandCursor)
        self.chk_close_to_tray.setChecked(bool(self._gui_prefs.get("close_to_tray", True)))
        self.chk_close_to_tray.toggled.connect(self.on_toggle_close_to_tray)
        ui_lay.addWidget(self.chk_close_to_tray)
        lay.addWidget(ui_card)

        # Battery & Charge card
        bat_card, bat_lay = self._card()
        b_title = QLabel("Pil ve Şarj")
        b_title.setObjectName("SectionTitle")
        bat_lay.addWidget(b_title)

        self.chk_bat_limiter = QCheckBox("Optimize Pil Şarjı (%80 Sınırlayıcı)")
        self.chk_bat_limiter.setCursor(Qt.PointingHandCursor)
        self.chk_bat_limiter.toggled.connect(lambda v: self.on_toggle_feature("battery_limiter", v))
        bat_lay.addWidget(self.chk_bat_limiter)

        self.chk_bat_calib = QCheckBox("Pil Kalibrasyonu (adaptör bağlıyken çalıştırın)")
        self.chk_bat_calib.setCursor(Qt.PointingHandCursor)
        self.chk_bat_calib.toggled.connect(lambda v: self.on_toggle_feature("battery_calibration", v))
        bat_lay.addWidget(self.chk_bat_calib)

        usb_row = QHBoxLayout()
        usb_lbl = QLabel("Kapalıyken USB Şarj Kesme Eşiği")
        self.cmb_usb_charge = QComboBox()
        self.cmb_usb_charge.addItems(["Kapalı (0%)", "%10", "%20", "%30"])
        self.cmb_usb_charge.setCursor(Qt.PointingHandCursor)
        self.cmb_usb_charge.currentIndexChanged.connect(self.on_usb_charge_changed)
        usb_row.addWidget(usb_lbl, 1)
        usb_row.addWidget(self.cmb_usb_charge)
        bat_lay.addLayout(usb_row)
        lay.addWidget(bat_card)

        # Hardware toggles card
        hw_card, hw_lay = self._card()
        h_title = QLabel("Donanım Ayarları (NitroSense 5.2.84 WMI)")
        h_title.setObjectName("SectionTitle")
        hw_lay.addWidget(h_title)

        self.chk_bl_timeout = QCheckBox("30 saniye sonra klavye arka ışığı kapanır")
        self.chk_bl_timeout.setCursor(Qt.PointingHandCursor)
        self.chk_bl_timeout.toggled.connect(lambda v: self.on_toggle_feature("backlight_timeout", v))
        hw_lay.addWidget(self.chk_bl_timeout)

        self.chk_boot_sound = QCheckBox("Sistem Önyükleme Etkisi (Animasyon ve Ses)")
        self.chk_boot_sound.setCursor(Qt.PointingHandCursor)
        self.chk_boot_sound.toggled.connect(lambda v: self.on_toggle_feature("boot_animation_sound", v))
        hw_lay.addWidget(self.chk_boot_sound)

        self.chk_win_lock = QCheckBox("Windows ve Menü Tuşu Kilidi")
        self.chk_win_lock.setCursor(Qt.PointingHandCursor)
        self.chk_win_lock.toggled.connect(lambda v: self.on_toggle_feature("win_key_lock", v))
        hw_lay.addWidget(self.chk_win_lock)

        self.chk_lcd_od = QCheckBox("LCD Overdrive (Panel destekliyorsa)")
        self.chk_lcd_od.setCursor(Qt.PointingHandCursor)
        self.chk_lcd_od.toggled.connect(lambda v: self.on_toggle_feature("lcd_overdrive", v))
        hw_lay.addWidget(self.chk_lcd_od)

        mux_row = QHBoxLayout()
        self.lbl_gpu_mode = QLabel("Grafik Modu (MUX)")
        self.cmb_gpu_mode = QComboBox()
        self.cmb_gpu_mode.addItems(["Hibrit / Optimus (0)", "Yalnızca Ayrık GPU (1)"])
        self.cmb_gpu_mode.setCursor(Qt.PointingHandCursor)
        self.cmb_gpu_mode.currentIndexChanged.connect(self.on_gpu_mode_changed)
        mux_row.addWidget(self.lbl_gpu_mode, 1)
        mux_row.addWidget(self.cmb_gpu_mode)
        hw_lay.addLayout(mux_row)
        lay.addWidget(hw_card)

        # EC Keyboard backlight card
        kb_card, kb_lay = self._card()
        kb_title = QLabel("Klavye Arka Işığı (EC WMI)")
        kb_title.setObjectName("SectionTitle")
        kb_lay.addWidget(kb_title)

        kb_grid = QGridLayout()
        kb_grid.setSpacing(8)
        kb_grid.addWidget(QLabel("Efekt Modu"), 0, 0)
        self.cmb_kb_mode = QComboBox()
        self.cmb_kb_mode.addItems(["Sabit (0)", "Nefes (1)", "Neon (2)", "Dalga (3)", "Kayma (4)", "Yakınlaştırma (5)"])
        kb_grid.addWidget(self.cmb_kb_mode, 0, 1)

        kb_grid.addWidget(QLabel("Parlaklık (%)"), 1, 0)
        self.spin_kb_bright = QSpinBox()
        self.spin_kb_bright.setRange(0, 100)
        self.spin_kb_bright.setValue(100)
        kb_grid.addWidget(self.spin_kb_bright, 1, 1)

        kb_grid.addWidget(QLabel("Hız (0-9)"), 2, 0)
        self.spin_kb_speed = QSpinBox()
        self.spin_kb_speed.setRange(0, 9)
        self.spin_kb_speed.setValue(4)
        kb_grid.addWidget(self.spin_kb_speed, 2, 1)

        kb_grid.addWidget(QLabel("Renk"), 3, 0)
        color_row = QHBoxLayout()
        self.btn_kb_color = QPushButton("#FF001E Renk Seç")
        self.btn_kb_color.setCursor(Qt.PointingHandCursor)
        self.btn_kb_color.clicked.connect(self.on_pick_kb_color)
        color_row.addWidget(self.btn_kb_color)
        self.btn_kb_apply = QPushButton("Klavyeye Uygula")
        self.btn_kb_apply.setProperty("primary", True)
        self.btn_kb_apply.setCursor(Qt.PointingHandCursor)
        self.btn_kb_apply.clicked.connect(self.on_apply_kb)
        color_row.addWidget(self.btn_kb_apply)
        kb_grid.addLayout(color_row, 3, 1)
        kb_lay.addLayout(kb_grid)
        lay.addWidget(kb_card)

        lay.addStretch(1)
        scroll.setWidget(container)
        return scroll

    def _apply_theme(self, name: str) -> None:
        self.theme_name = name
        t = THEMES[name]
        self.setStyleSheet(build_stylesheet(t))
        self.theme_btn.setText("Açık Tema" if name == "dark" else "Koyu Tema")
        for g in self.gauges:
            g.set_theme(t)
        self.temp_chart.set_theme(t)
        self.fan_chart.set_theme(t)
        self.fan_curve_canvas.set_theme(t)

    def toggle_theme(self) -> None:
        self._apply_theme("light" if self.theme_name == "dark" else "dark")

    def show_banner(self, text: str, error: bool = False) -> None:
        self.banner_frame.setObjectName("BannerError" if error else "BannerInfo")
        self.banner_frame.style().unpolish(self.banner_frame)
        self.banner_frame.style().polish(self.banner_frame)
        self.banner_lbl.setText(text)
        self.banner_frame.show()

    def _exec_write(self, ipc_payload: dict[str, Any], direct_fn: Any) -> bool:
        resp = ipc_call(ipc_payload)
        if resp is not None:
            if resp.get("ok"):
                return True
            self.show_banner(f"İşlem reddedildi: {resp.get('error', 'bilinmeyen hata')}", error=True)
            return False
        try:
            direct_fn()
            return True
        except PermissionError:
            self.show_banner(
                "Yazma izni yok. nitrosensed servisini başlatın veya udev kuralıyla wheel grubuna yazma yetkisi verin.",
                error=True,
            )
            return False
        except OSError as exc:
            self.show_banner(f"Donanım hatası: {exc}", error=True)
            return False
        except Exception as exc:
            self.show_banner(f"Hata: {exc}", error=True)
            return False

    def refresh_state(self) -> None:
        resp = ipc_call({"cmd": "status", "include_gpu": True})
        if resp and resp.get("ok"):
            st = resp["data"]
        else:
            self.hw = NitroSenseBackend()
            if not self.hw.available():
                self.show_banner(
                    "NitroSense veya Acer WMI sürücüsü bulunamadı. Önce sudo ./install.sh ile nitrosense_wmi modülünü yükleyin.",
                    error=True,
                )
                return
            st = self.hw.full_status(include_gpu=True)

        if not self._first_load_done:
            self._first_load_done = True
            self.banner_frame.hide()

        self._syncing_ui = True
        try:
            dmi = st["dmi"]
            self.model_lbl.setText(f"{dmi['product']}\nBIOS {dmi['bios']}")
            self.backend_lbl.setText(f"Sürücü: {st['backend']}")

            pwr = st["power"]
            ac_txt = "Adaptör Bağlı" if pwr.get("ac_online") else "Pil Gücünde"
            bat_pct = pwr.get("battery_pct")
            bat_st = pwr.get("battery_status") or ""
            boost = pwr.get("battery_boost")
            boost_txt = f" | Battery Boost: {'Açık' if boost else 'Kapalı'}" if boost is not None else ""
            self.power_summary_lbl.setText(f"{ac_txt} | Pil: {bat_pct}% ({bat_st}){boost_txt}")
            if pwr.get("ac_online") is False:
                self.ac_hint_lbl.setText("Pil gücünde yalnızca Eko ve Dengeli profilleri kullanılabilir.")
            else:
                self.ac_hint_lbl.setText("AC adaptörü bağlı: tüm desteklenen profiller aktif.")

            # Profiles
            cur_prof = st["profile"]["current"]
            sup_profs = set(st["profile"]["supported"])
            for key, btn in self.mode_buttons.items():
                supported = (key in sup_profs) if sup_profs else True
                btn.setVisible(supported)
                if supported:
                    blocked_on_bat = (pwr.get("ac_online") is False) and key in ("quiet", "performance", "turbo")
                    btn.setEnabled(not blocked_on_bat)
                    btn.setChecked(key == cur_prof)

            # Sensors & gauges
            temps = st["sensors"].get("temps_c", {})
            fans = st["sensors"].get("fans_rpm", {})
            cpu_t = temps.get("CPU")
            gpu_t = temps.get("GPU")
            sys_t = temps.get("System")
            cpu_f = fans.get("CPU Fan")
            gpu_f = fans.get("GPU Fan")

            self.g_cpu_temp.set_reading(cpu_t)
            self.g_gpu_temp.set_reading(gpu_t)
            self.g_sys_temp.set_reading(sys_t)
            self.g_cpu_fan.set_reading(float(cpu_f) if cpu_f is not None else None, "RPM")
            self.g_gpu_fan.set_reading(float(gpu_f) if gpu_f is not None else None, "RPM")
            self.cpu_rpm_lbl.setText(f"{cpu_f} RPM" if cpu_f is not None else "-- RPM")
            self.gpu_rpm_lbl.setText(f"{gpu_f} RPM" if gpu_f is not None else "-- RPM")

            if not self.monitoring_paused:
                self.temp_chart.push({"CPU": cpu_t, "GPU": gpu_t, "Sistem": sys_t})
                self.fan_chart.push({
                    "CPU Fan": float(cpu_f) if cpu_f is not None else None,
                    "GPU Fan": float(gpu_f) if gpu_f is not None else None,
                })
            self.fan_curve_canvas.set_live_temps(cpu_t, gpu_t)

            if self.tray_icon is not None:
                c_str = f"{cpu_t:.0f}°C" if cpu_t is not None else "--"
                g_str = f"{gpu_t:.0f}°C" if gpu_t is not None else "--"
                p_lbl = PROFILE_LABELS.get(cur_prof or "", (cur_prof or "--", ""))[0]
                self.tray_icon.setToolTip(f"NitroSense | CPU {c_str} | GPU {g_str} | {p_lbl}")

            # Load daemon-persisted fan curve / game mode / GPU config once
            if not self._config_loaded:
                cfg_resp = ipc_call({"cmd": "get_config"})
                if cfg_resp and cfg_resp.get("ok") and isinstance(cfg_resp.get("config"), dict):
                    self.cfg = cfg_resp["config"]
                self._sync_daemon_config_widgets()
                self._config_loaded = True

            # Daemon live flags (fan curve, auto game mode)
            d_info = st.get("daemon") or {}
            if "fan_curve_enabled" in d_info and not self._fan_curve_dirty:
                self.chk_fan_curve.setChecked(bool(d_info["fan_curve_enabled"]))
            if d_info.get("game_mode_active"):
                self.lbl_game_mode_status.setText(f"Aktif Oyun Algılandı: {d_info.get('detected_game') or 'oyun'}")
            elif d_info.get("game_mode_enabled"):
                self.lbl_game_mode_status.setText("Durum: Oyun bekleniyor (etkin)")
            else:
                self.lbl_game_mode_status.setText("Durum: Kapalı")

            # Fan controls
            fan_st = st["fan"]
            fmode = fan_st.get("mode") or "auto"
            self.fan_status_lbl.setText(
                f"Mevcut mod: {fmode.upper()} (Hedef CPU: %{fan_st.get('cpu_pct')}, GPU: %{fan_st.get('gpu_pct')})"
            )
            self.btn_fan_auto.setChecked(fmode == "auto")
            self.btn_fan_max.setChecked(fmode == "max")
            self.btn_fan_custom.setChecked(fmode == "custom")

            # dGPU & OC info
            gpu = st.get("gpu") or {}
            if gpu.get("name"):
                parts = [gpu["name"]]
                if gpu.get("temp_c") is not None:
                    parts.append(f"{gpu['temp_c']}°C")
                if gpu.get("gpu_util_pct") is not None:
                    parts.append(f"Kullanım %{gpu['gpu_util_pct']}")
                if gpu.get("graphics_mhz") is not None:
                    parts.append(f"Çekirdek {gpu['graphics_mhz']} MHz")
                if gpu.get("memory_mhz") is not None:
                    parts.append(f"Bellek {gpu['memory_mhz']} MHz")
                if gpu.get("power_w") is not None:
                    parts.append(f"{gpu['power_w']} W")
                self.home_gpu_lbl.setText(" | ".join(parts))

                pci_id = gpu.get("pci_id") or detect_nvidia_pci_id() or ""
                oc_table = self.cfg.get("gpu_oc", {}).get("pci_profiles", {}).get(pci_id, {})
                cur_c = gpu.get("core_offset_mhz")
                cur_m = gpu.get("mem_offset_mhz")
                p_lim = gpu.get("power_limit_w")
                p_writable = bool(gpu.get("power_limit_writable", False))
                p_def = gpu.get("power_default_w")
                p_min = gpu.get("power_min_w")
                p_max = gpu.get("power_max_w")
                self._gpu_power_writable = p_writable
                pwr_note = (
                    f"{p_lim if p_lim is not None else '--'} W (Aralık {p_min or '--'}-{p_max or '--'} W)"
                    if p_writable
                    else f"{p_lim if p_lim is not None else '--'} W (EC / Dynamic Boost {p_max or '--'} W yönetiyor; manuel yazma VBIOS kilitli)"
                )
                oc_txt = (
                    f"PCI: {pci_id} | Güç Limiti: {pwr_note} | "
                    f"Offset: Çekirdek {cur_c if cur_c is not None else '--'} MHz, Bellek {cur_m if cur_m is not None else '--'} MHz"
                )
                if "performance" in oc_table:
                    p_oc = oc_table["performance"]
                    oc_txt += f" | INI: +{p_oc['core_mhz']} / +{p_oc['mem_mhz']} MHz"
                self.oc_info_lbl.setText(oc_txt)
                self.sld_gpu_power.setEnabled(p_writable)
                self.spin_gpu_power.setEnabled(p_writable)
                if p_min is not None and p_max is not None:
                    lo, hi = max(5, int(round(p_min))), max(10, int(round(p_max)))
                    if self.spin_gpu_power.minimum() != lo or self.spin_gpu_power.maximum() != hi:
                        self.spin_gpu_power.setRange(lo, hi)
                        self.sld_gpu_power.setRange(lo, hi)
                if not self._gpu_dirty:
                    if p_lim is not None:
                        self.spin_gpu_power.setValue(int(round(p_lim)))
                        self.sld_gpu_power.setValue(int(round(p_lim)))
                    if cur_c is not None:
                        self.spin_gpu_core.setValue(int(cur_c))
                    if cur_m is not None:
                        self.spin_gpu_mem.setValue(int(cur_m))
            else:
                self.home_gpu_lbl.setText("Ayrık NVIDIA GPU uyku modunda veya algılanmadı.")
                self.oc_info_lbl.setText("NVIDIA GPU aktif değil.")

            # Features
            feats = st.get("features", {})
            self._sync_checkbox(self.chk_bat_limiter, feats.get("battery_limiter"))
            self._sync_checkbox(self.chk_bat_calib, feats.get("battery_calibration"))
            self._sync_checkbox(self.chk_bl_timeout, feats.get("backlight_timeout"))
            self._sync_checkbox(self.chk_boot_sound, feats.get("boot_animation_sound"))
            self._sync_checkbox(self.chk_win_lock, feats.get("win_key_lock"))

            lcd_val = feats.get("lcd_overdrive")
            if lcd_val is None or lcd_val in ("255", "-1"):
                self.chk_lcd_od.setEnabled(False)
                self.chk_lcd_od.setText("LCD Overdrive (Bu panelde desteklenmiyor)")
            else:
                self.chk_lcd_od.setEnabled(True)
                self.chk_lcd_od.setChecked(lcd_val == "1")

            usb_val = feats.get("usb_charging")
            usb_map = {"0": 0, "10": 1, "20": 2, "30": 3}
            if usb_val in usb_map:
                self.cmb_usb_charge.setEnabled(True)
                self.cmb_usb_charge.setCurrentIndex(usb_map[usb_val])
            else:
                self.cmb_usb_charge.setEnabled(usb_val is not None)

            mux_sup = feats.get("dgpu_mux_supported") == "1"
            self.cmb_gpu_mode.setEnabled(mux_sup)
            if mux_sup and feats.get("gpu_mode") in ("0", "1"):
                self.cmb_gpu_mode.setCurrentIndex(int(feats["gpu_mode"]))
            elif not mux_sup:
                self.lbl_gpu_mode.setText("Grafik Modu (MUX desteklenmiyor)")

            is_native = st["backend"] == "nitrosense_wmi"
            self.btn_kb_apply.setEnabled(is_native)

            # DTS:X Ultra PipeWire status
            dts = get_dts_status()
            active_dts = dts.get("mode", "off")
            sink_txt = dts.get("target_sink") or "Otomatik"
            self.dts_status_lbl.setText(
                f"Aktif Mod: {active_dts.upper()} | PipeWire Servisi: "
                f"{'Çalışıyor' if dts.get('service_running') else 'Durduruldu'} | Hedef: {sink_txt}"
            )
            self.chk_dts_bass.setChecked(bool(dts.get("bass_boost", True)))
            self.chk_dts_dialog.setChecked(bool(dts.get("dialog", False)))
            self.chk_dts_eq.setChecked(bool(dts.get("eq_enabled", False)))
            eq_bands = dts.get("eq_bands") or [0.0] * len(self.eq_sliders)
            if not self._eq_dirty:
                for sld, val in zip(self.eq_sliders, eq_bands):
                    sld.setValue(int(round(float(val))))
            for k, b in self.dts_mode_buttons.items():
                b.setChecked(k == active_dts)
        finally:
            self._syncing_ui = False

    def _sync_daemon_config_widgets(self) -> None:
        fc = self.cfg.get("fan_curve", {})
        self.chk_fan_curve.setChecked(bool(fc.get("enabled", False)))
        self.spin_curve_hyst.setValue(int(fc.get("hysteresis_c", 3)))
        c_pts = fc.get("cpu_points") or []
        g_pts = fc.get("gpu_points") or []
        for idx, (ts, ps) in enumerate(self.curve_cpu_spins):
            if idx < len(c_pts):
                ts.setValue(int(c_pts[idx][0]))
                ps.setValue(int(c_pts[idx][1]))
        for idx, (ts, ps) in enumerate(self.curve_gpu_spins):
            if idx < len(g_pts):
                ts.setValue(int(g_pts[idx][0]))
                ps.setValue(int(g_pts[idx][1]))
        self._update_curve_preview()

        oc_cfg = self.cfg.get("gpu_oc", {})
        self.chk_gpu_oc_sync.setChecked(bool(oc_cfg.get("enabled", False) and oc_cfg.get("sync_with_profile", True)))

        gm = self.cfg.get("game_mode", {})
        self.chk_gm_enable.setChecked(bool(gm.get("enabled", False)))
        self.chk_gm_gamemoded.setChecked(bool(gm.get("detect_gamemode", True)))
        prof_map = {"performance": 0, "turbo": 1, "balanced": 2}
        self.cmb_gm_profile.setCurrentIndex(prof_map.get(str(gm.get("game_profile", "performance")), 0))
        self.cmb_gm_fan.setCurrentIndex(1 if gm.get("game_fan_mode") == "max" else 0)
        dts_map = {"": 0, "shooter": 1, "rpg": 2, "strategy": 3, "movie": 4, "music": 5}
        self.cmb_gm_dts.setCurrentIndex(dts_map.get(str(gm.get("game_dts_mode", "")), 0))
        procs = gm.get("watched_processes") or []
        self.txt_gm_procs.setText(", ".join(str(x) for x in procs))

    def _update_curve_preview(self) -> None:
        cpu_pts = [[ts.value(), ps.value()] for ts, ps in self.curve_cpu_spins]
        gpu_pts = [[ts.value(), ps.value()] for ts, ps in self.curve_gpu_spins]
        self.fan_curve_canvas.set_curves(cpu_pts, gpu_pts)

    def _on_fan_curve_edited(self) -> None:
        self._update_curve_preview()
        if not self._syncing_ui:
            self._fan_curve_dirty = True

    def on_fan_curve_toggled(self, _checked: bool) -> None:
        if self._syncing_ui:
            return
        self.on_save_fan_curve()

    def on_save_fan_curve(self) -> None:
        cpu_pts = [[ts.value(), ps.value()] for ts, ps in self.curve_cpu_spins]
        gpu_pts = [[ts.value(), ps.value()] for ts, ps in self.curve_gpu_spins]
        payload = {
            "cmd": "set_fan_curve",
            "enabled": self.chk_fan_curve.isChecked(),
            "hysteresis_c": self.spin_curve_hyst.value(),
            "cpu_points": cpu_pts,
            "gpu_points": gpu_pts,
        }
        resp = ipc_call(payload)
        if resp and resp.get("ok"):
            self._fan_curve_dirty = False
            st_txt = "etkinleştirildi" if payload["enabled"] else "devre dışı bırakıldı (fanlar Oto)"
            self.show_banner(f"Sıcaklığa göre fan eğrisi {st_txt}.", error=False)
            self.refresh_state()
        else:
            err = resp.get("error") if resp else "nitrosensed servisine ulaşılamadı"
            self.show_banner(f"Fan eğrisi kaydedilemedi: {err}", error=True)

    def on_save_game_mode(self) -> None:
        prof_vals = ["performance", "turbo", "balanced"]
        fan_vals = ["auto", "max"]
        dts_vals = ["", "shooter", "rpg", "strategy", "movie", "music"]
        procs = [p.strip() for p in self.txt_gm_procs.text().split(",") if p.strip()]
        payload = {
            "cmd": "set_game_mode",
            "enabled": self.chk_gm_enable.isChecked(),
            "detect_gamemode": self.chk_gm_gamemoded.isChecked(),
            "game_profile": prof_vals[self.cmb_gm_profile.currentIndex()],
            "game_fan_mode": fan_vals[self.cmb_gm_fan.currentIndex()],
            "game_dts_mode": dts_vals[self.cmb_gm_dts.currentIndex()],
            "watched_processes": procs,
        }
        resp = ipc_call(payload)
        if resp and resp.get("ok"):
            self.show_banner("Oyun Algılama Otomasyonu ayarları kaydedildi.", error=False)
            self.refresh_state()
        else:
            err = resp.get("error") if resp else "nitrosensed servisine ulaşılamadı"
            self.show_banner(f"Oyun otomasyonu kaydedilemedi: {err}", error=True)

    def on_toggle_close_to_tray(self, checked: bool) -> None:
        self._gui_prefs["close_to_tray"] = bool(checked)
        self._save_gui_prefs()

    def _on_eq_slider_changed(self, value: int, lbl: QLabel) -> None:
        lbl.setText(f"{value:+d} dB" if value else "0 dB")
        if not self._syncing_ui:
            self._eq_dirty = True

    def _on_gpu_power_slider_changed(self, value: int) -> None:
        if self.spin_gpu_power.value() != value:
            self.spin_gpu_power.setValue(value)
        if not self._syncing_ui:
            self._gpu_dirty = True

    def _on_gpu_power_spin_changed(self, value: int) -> None:
        if self.sld_gpu_power.value() != value:
            self.sld_gpu_power.setValue(value)
        if not self._syncing_ui:
            self._gpu_dirty = True

    def _mark_gpu_dirty(self) -> None:
        if not self._syncing_ui:
            self._gpu_dirty = True

    def on_gpu_oc_sync_toggled(self, checked: bool) -> None:
        if self._syncing_ui:
            return
        resp = ipc_call({"cmd": "set_gpu_control", "enabled": bool(checked), "sync_with_profile": bool(checked)})
        if resp and resp.get("ok"):
            txt = "etkinleştirildi" if checked else "kapatıldı"
            self.show_banner(f"Profil değişiminde otomatik GPU OC {txt}.", error=False)
        else:
            err = resp.get("error") if resp else "nitrosensed servisine ulaşılamadı"
            self.show_banner(f"GPU OC ayarı kaydedilemedi: {err}", error=True)

    def _current_eq_bands(self) -> list[float]:
        return [float(s.value()) for s in self.eq_sliders]

    def on_dts_eq_apply(self) -> None:
        cur = get_dts_status().get("mode", "off")
        target = cur if cur != "off" else "custom"
        ok, msg = set_dts_mode(
            target,
            bass_boost=self.chk_dts_bass.isChecked(),
            dialog=self.chk_dts_dialog.isChecked(),
            eq_enabled=True,
            eq_bands=self._current_eq_bands(),
        )
        if ok:
            self._eq_dirty = False
        self.show_banner(msg, error=not ok)
        self.refresh_state()

    def on_dts_eq_reset(self) -> None:
        self._syncing_ui = True
        try:
            for sld in self.eq_sliders:
                sld.setValue(0)
        finally:
            self._syncing_ui = False
        self._eq_dirty = False
        cur = get_dts_status().get("mode", "off")
        if cur != "off":
            ok, msg = set_dts_mode(
                cur,
                bass_boost=self.chk_dts_bass.isChecked(),
                dialog=self.chk_dts_dialog.isChecked(),
                eq_enabled=self.chk_dts_eq.isChecked(),
                eq_bands=[0.0] * len(self.eq_sliders),
            )
            self.show_banner(msg, error=not ok)
            self.refresh_state()
        else:
            set_dts_mode(
                "off",
                bass_boost=self.chk_dts_bass.isChecked(),
                dialog=self.chk_dts_dialog.isChecked(),
                eq_enabled=self.chk_dts_eq.isChecked(),
                eq_bands=[0.0] * len(self.eq_sliders),
            )
            self.show_banner("10-bant ekolayzır 0 dB olarak sıfırlandı.", error=False)

    def on_gpu_control_apply(self) -> None:
        payload: dict[str, Any] = {
            "cmd": "set_gpu_control",
            "enabled": self.chk_gpu_oc_sync.isChecked(),
            "sync_with_profile": self.chk_gpu_oc_sync.isChecked(),
            "core_mhz": self.spin_gpu_core.value(),
            "mem_mhz": self.spin_gpu_mem.value(),
        }
        if self._gpu_power_writable:
            payload["power_limit_w"] = float(self.spin_gpu_power.value())
        resp = ipc_call(payload)
        if resp is not None:
            if resp.get("ok"):
                self._gpu_dirty = False
            self.show_banner(resp.get("message") or resp.get("error", "Tamamlandı"), error=not resp.get("ok"))
            self.refresh_state()
            return
        self.show_banner("GPU saat offseti ve güç limiti için nitrosensed servisi çalışıyor olmalıdır.", error=True)

    @staticmethod
    def _sync_checkbox(chk: QCheckBox, val: Optional[str]) -> None:
        if val is None:
            chk.setEnabled(False)
        else:
            chk.setEnabled(True)
            chk.setChecked(val == "1")

    def on_select_dts_mode(self, mode: str) -> None:
        if self._syncing_ui:
            return
        bass = None if mode == "off" else self.chk_dts_bass.isChecked()
        dialog = None if mode == "off" else self.chk_dts_dialog.isChecked()
        # Use mode defaults when switching from off -> mode
        if get_dts_status().get("mode") == "off" and mode != "off":
            bass = None
            dialog = None
        ok, msg = set_dts_mode(
            mode,
            bass_boost=bass,
            dialog=dialog,
            eq_enabled=self.chk_dts_eq.isChecked(),
            eq_bands=self._current_eq_bands(),
        )
        self.show_banner(msg, error=not ok)
        self.refresh_state()

    def on_dts_option_changed(self, _checked: bool) -> None:
        if self._syncing_ui:
            return
        cur = get_dts_status().get("mode", "off")
        ok, msg = set_dts_mode(
            cur,
            bass_boost=self.chk_dts_bass.isChecked(),
            dialog=self.chk_dts_dialog.isChecked(),
            eq_enabled=self.chk_dts_eq.isChecked(),
            eq_bands=self._current_eq_bands(),
        )
        if cur != "off":
            self.show_banner(msg, error=not ok)
        self.refresh_state()

    def on_select_profile(self, key: str) -> None:
        if self._syncing_ui:
            return
        if self._exec_write({"cmd": "set_profile", "profile": key}, lambda: self.hw.set_profile(key)):
            self.show_banner(f"Çalışma modu '{PROFILE_LABELS[key][0]}' olarak ayarlandı.", error=False)
            self.refresh_state()

    def on_fan_mode(self, mode: str) -> None:
        if self._syncing_ui:
            return
        self._fan_curve_dirty = False
        if mode == "auto":
            if self._exec_write({"cmd": "set_fan", "mode": "auto"}, self.hw.set_fan_auto):
                self.show_banner("Fanlar Otomatik moda alındı.", error=False)
                self.refresh_state()
        elif mode == "max":
            if self._exec_write({"cmd": "set_fan", "mode": "max"}, self.hw.set_fan_max):
                self.show_banner("Fanlar Maksimum hıza alındı.", error=False)
                self.refresh_state()
        elif mode == "custom":
            self.on_apply_custom_fan()

    def on_apply_custom_fan(self) -> None:
        cpu = self.cpu_spin.value()
        gpu = self.gpu_spin.value()
        if self._exec_write(
            {"cmd": "set_fan", "mode": "custom", "cpu": cpu, "gpu": gpu},
            lambda: self.hw.set_fan_custom(cpu, gpu),
        ):
            self.show_banner(f"Özel fan hızları uygulandı: CPU %{cpu}, GPU %{gpu}.", error=False)
            self.refresh_state()

    def on_toggle_pause(self) -> None:
        self.monitoring_paused = not self.monitoring_paused
        self.pause_btn.setText("Grafiğe Devam Et" if self.monitoring_paused else "Grafiği Duraklat")

    def on_toggle_feature(self, attr: str, checked: bool) -> None:
        if self._syncing_ui:
            return
        val = "1" if checked else "0"
        if self._exec_write({"cmd": "set_feature", "attr": attr, "value": val}, lambda: self.hw.write_feature(attr, val)):
            self.show_banner(f"Ayar güncellendi: {attr} = {'Açık' if checked else 'Kapalı'}", error=False)
            self.refresh_state()

    def on_usb_charge_changed(self, idx: int) -> None:
        if self._syncing_ui:
            return
        val = str([0, 10, 20, 30][idx])
        if self._exec_write({"cmd": "set_feature", "attr": "usb_charging", "value": val}, lambda: self.hw.write_feature("usb_charging", val)):
            self.show_banner(f"USB şarj kesme eşiği %{val} olarak ayarlandı.", error=False)

    def on_gpu_mode_changed(self, idx: int) -> None:
        if self._syncing_ui:
            return
        val = str(idx)
        if self._exec_write({"cmd": "set_feature", "attr": "gpu_mode", "value": val}, lambda: self.hw.write_feature("gpu_mode", val)):
            self.show_banner("GPU MUX modu güncellendi (değişiklik yeniden başlatma gerektirebilir).", error=False)

    def on_pick_kb_color(self) -> None:
        col = QColorDialog.getColor(self.selected_kb_color, self, "Klavye Rengi Seç")
        if col.isValid():
            self.selected_kb_color = col
            self.btn_kb_color.setText(f"{col.name().upper()} Renk Seç")

    def on_apply_kb(self) -> None:
        mode = self.cmb_kb_mode.currentIndex()
        speed = self.spin_kb_speed.value()
        bright = self.spin_kb_bright.value()
        r, g, b = self.selected_kb_color.red(), self.selected_kb_color.green(), self.selected_kb_color.blue()
        if self._exec_write(
            {"cmd": "set_kb", "mode": mode, "speed": speed, "brightness": bright, "direction": 1, "r": r, "g": g, "b": b},
            lambda: self.hw.set_kb_backlight(mode, speed, bright, 1, r, g, b),
        ):
            self.show_banner("Klavye arka ışığı efekti gönderildi.", error=False)

    def on_gpu_oc_apply(self) -> None:
        resp = ipc_call({"cmd": "gpu_oc_apply"})
        if resp is not None:
            if resp.get("ok"):
                self._gpu_dirty = False
            self.show_banner(resp.get("message") or resp.get("error", "Tamamlandı"), error=not resp.get("ok"))
            self.refresh_state()
            return
        pci_id = detect_nvidia_pci_id() or ""
        table = self.cfg.get("gpu_oc", {}).get("pci_profiles", {}).get(pci_id, {})
        prof = (self.hw.get_profile() or "balanced").lower()
        key = "quiet" if prof == "eco" else ("performance" if prof == "turbo" else prof)
        entry = table.get(key, {"core_mhz": 0, "mem_mhz": 0})
        nvml = NvmlController()
        try:
            ok, msg = nvml.set_clock_offsets(int(entry["core_mhz"]), int(entry["mem_mhz"]))
            if ok:
                self._gpu_dirty = False
            self.show_banner(msg, error=not ok)
        finally:
            nvml.close()
        self.refresh_state()

    def on_gpu_oc_reset(self) -> None:
        resp = ipc_call({"cmd": "set_gpu_control", "reset": True})
        if resp is not None:
            if resp.get("ok"):
                self._gpu_dirty = False
            self.show_banner(resp.get("message") or resp.get("error", "Tamamlandı"), error=not resp.get("ok"))
            self.refresh_state()
            return
        nvml = NvmlController()
        try:
            ok, msg = nvml.set_clock_offsets(0, 0)
            if ok:
                self._gpu_dirty = False
            self.show_banner(msg, error=not ok)
        finally:
            nvml.close()
        self.refresh_state()


def _gui_socket_path() -> Path:
    runtime = os.environ.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}"
    return Path(runtime) / "nitrosense-gui.sock"


def _try_raise_existing_instance() -> bool:
    sock_path = _gui_socket_path()
    if not sock_path.exists():
        return False
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(1.0)
            s.connect(str(sock_path))
            s.sendall(b"raise")
            return True
    except OSError:
        try:
            sock_path.unlink()
        except OSError:
            pass
        return False


def main() -> int:
    if _try_raise_existing_instance():
        return 0

    app = QApplication(sys.argv)
    app.setApplicationName("NitroSense Linux")
    app.setDesktopFileName("nitrosense")
    app.setQuitOnLastWindowClosed(False)
    icon = load_app_icon()
    if not icon.isNull():
        app.setWindowIcon(icon)
    win = NitroSenseWindow()

    # Single-instance listener so pressing the Nitro key focuses the open window
    sock_path = _gui_socket_path()
    srv: Optional[socket.socket] = None
    notifier: Optional[QSocketNotifier] = None
    try:
        sock_path.parent.mkdir(parents=True, exist_ok=True)
        if sock_path.exists():
            sock_path.unlink()
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(str(sock_path))
        srv.listen(4)
        srv.setblocking(False)

        def _on_ipc() -> None:
            if srv is None:
                return
            try:
                conn, _ = srv.accept()
                with conn:
                    conn.recv(64)
            except OSError:
                return
            win.showNormal()
            win.raise_()
            win.activateWindow()
            win.refresh_state()

        notifier = QSocketNotifier(srv.fileno(), QSocketNotifier.Read, win)
        notifier.activated.connect(_on_ipc)
    except OSError:
        srv = None

    win.show()
    rc = app.exec()
    if notifier is not None:
        notifier.setEnabled(False)
    if srv is not None:
        srv.close()
        try:
            sock_path.unlink()
        except OSError:
            pass
    return rc


if __name__ == "__main__":
    sys.exit(main())
