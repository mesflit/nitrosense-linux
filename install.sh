#!/usr/bin/env bash
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Run with sudo: sudo ./install.sh [--replace-linuwu]"
  exit 1
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPLACE_LINUWU=0
if [[ "${1:-}" == "--replace-linuwu" ]]; then
  REPLACE_LINUWU=1
fi

echo "[1/6] Building kernel module for $(uname -r)..."
make -C "$ROOT/kernel" KVER="$(uname -r)"

echo "[2/6] Installing kernel module nitrosense-wmi/5.2.84..."
if command -v dkms >/dev/null 2>&1; then
  DKMS_DIR="/usr/src/nitrosense-wmi-5.2.84"
  rm -rf "$DKMS_DIR"
  mkdir -p "$DKMS_DIR/kernel"
  cp "$ROOT/dkms.conf" "$DKMS_DIR/"
  cp "$ROOT/kernel/nitrosense_wmi.c" "$ROOT/kernel/Makefile" "$DKMS_DIR/kernel/"
  dkms remove nitrosense-wmi/5.2.84 --all 2>/dev/null || true
  dkms add -m nitrosense-wmi -v 5.2.84
  dkms build -m nitrosense-wmi -v 5.2.84
  dkms install -m nitrosense-wmi -v 5.2.84 --force
else
  echo "  Note: 'dkms' not found; installing module directly for $(uname -r)."
  echo "  (Tip: install 'dkms' via 'sudo pacman -S dkms' for automatic rebuilds on kernel updates.)"
  install -Dm644 "$ROOT/kernel/nitrosense_wmi.ko" "/lib/modules/$(uname -r)/extra/nitrosense_wmi.ko"
  depmod -a "$(uname -r)"
fi

echo "[3/6] Building native BamboUI C++20 desktop application (nitrosense-gui)..."
GUI_BUILT=0
if command -v cmake >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1; then
  GUI_BUILD_DIR="$ROOT/gui/build"
  CMAKE_GEN=""
  if command -v ninja >/dev/null 2>&1; then
    CMAKE_GEN="-G Ninja"
  fi
  CMAKE_EXTRA=()
  if [[ -n "${BAMBOO_SOURCE_DIR:-}" ]]; then
    CMAKE_EXTRA+=("-DBAMBOO_SOURCE_DIR=${BAMBOO_SOURCE_DIR}")
  fi
  if [[ -n "${BAMBOO_BUILD_DIR:-}" ]]; then
    CMAKE_EXTRA+=("-DBAMBOO_BUILD_DIR=${BAMBOO_BUILD_DIR}")
  fi
  if cmake -S "$ROOT/gui" -B "$GUI_BUILD_DIR" $CMAKE_GEN -DCMAKE_BUILD_TYPE=Release "${CMAKE_EXTRA[@]}" \
     && cmake --build "$GUI_BUILD_DIR" --target nitrosense-gui -j "$(nproc 2>/dev/null || echo 4)"; then
    GUI_BUILT=1
  else
    echo "  Warning: BamboUI C++ build failed; falling back to legacy PySide6 GUI wrapper."
  fi
else
  echo "  Note: cmake/g++ not found; installing legacy PySide6 GUI wrapper."
fi

echo "[4/6] Installing userspace daemon, CLI, GUI, config, and udev/systemd files..."
install -Dm755 "$ROOT/userspace/nitrosense_backend.py" /usr/local/lib/nitrosense/nitrosense_backend.py
install -Dm755 "$ROOT/userspace/nitrosense_dts.py" /usr/local/lib/nitrosense/nitrosense_dts.py
install -Dm755 "$ROOT/userspace/nitrosensed.py" /usr/local/lib/nitrosense/nitrosensed.py
install -Dm755 "$ROOT/userspace/nitrosensectl.py" /usr/local/lib/nitrosense/nitrosensectl.py
install -Dm755 "$ROOT/userspace/nitrosense_gui.py" /usr/local/lib/nitrosense/nitrosense_gui.py
install -Dm644 "$ROOT/audio/dts_profiles_10251758.json" /usr/local/share/nitrosense/dts_profiles_10251758.json

cat <<'WRAP' > /usr/local/bin/nitrosensed
#!/usr/bin/env bash
exec python3 /usr/local/lib/nitrosense/nitrosensed.py "$@"
WRAP
chmod 755 /usr/local/bin/nitrosensed

cat <<'WRAP' > /usr/local/bin/nitrosensectl
#!/usr/bin/env bash
exec python3 /usr/local/lib/nitrosense/nitrosensectl.py "$@"
WRAP
chmod 755 /usr/local/bin/nitrosensectl

if [[ "$GUI_BUILT" -eq 1 && -x "$ROOT/gui/build/nitrosense-gui" && -f "$ROOT/gui/build/libbamboo.so" ]]; then
  install -Dm755 "$ROOT/gui/build/nitrosense-gui" /usr/local/lib/nitrosense/nitrosense-gui
  install -Dm755 "$ROOT/gui/build/libbamboo.so" /usr/local/lib/nitrosense/libbamboo.so
  cat <<'WRAP' > /usr/local/bin/nitrosense-gui
#!/usr/bin/env bash
exec /usr/local/lib/nitrosense/nitrosense-gui "$@"
WRAP
else
  cat <<'WRAP' > /usr/local/bin/nitrosense-gui
#!/usr/bin/env bash
exec python3 /usr/local/lib/nitrosense/nitrosense_gui.py "$@"
WRAP
fi
chmod 755 /usr/local/bin/nitrosense-gui

install -Dm644 "$ROOT/desktop/nitrosense.desktop" /usr/share/applications/nitrosense.desktop
install -Dm644 "$ROOT/desktop/nitrosense.svg" /usr/share/icons/hicolor/scalable/apps/nitrosense.svg
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor 2>/dev/null || true
fi

if [[ ! -f /etc/nitrosense/config.json ]]; then
  install -Dm644 "$ROOT/config/anv15-41.json" /etc/nitrosense/config.json
fi
install -Dm644 "$ROOT/systemd/nitrosensed.service" /etc/systemd/system/nitrosensed.service
install -Dm644 "$ROOT/udev/99-nitrosense.rules" /etc/udev/rules.d/99-nitrosense.rules
install -Dm644 "$ROOT/udev/90-nitrosense-key.hwdb" /etc/udev/hwdb.d/90-nitrosense-key.hwdb
systemd-hwdb update
udevadm control --reload-rules
udevadm trigger --subsystem-match=input

if [[ "$REPLACE_LINUWU" -eq 1 ]]; then
  echo "[5/6] Configuring blacklist to replace linuwu_sense/acer_wmi..."
  install -Dm644 "$ROOT/modprobe/nitrosense-replace-acer.conf" /etc/modprobe.d/nitrosense-replace-acer.conf
  rmmod linuwu_sense 2>/dev/null || true
  rmmod acer_wmi 2>/dev/null || true
else
  echo "[5/6] Coexist mode (keeping existing linuwu_sense/acer_wmi; pass --replace-linuwu for exclusive hotkey ownership)..."
fi

echo "[6/6] Loading nitrosense_wmi and enabling nitrosensed..."
echo "nitrosense_wmi" > /etc/modules-load.d/nitrosense-wmi.conf
rmmod nitrosense_wmi 2>/dev/null || true
modprobe nitrosense_wmi
systemctl daemon-reload
systemctl enable nitrosensed.service
systemctl restart nitrosensed.service

echo "Done! Try: nitrosensectl status"
