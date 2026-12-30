# Acer NitroSense Linux Port (5.2.84 -> Linux Kernel + Daemon/CLI)

**Acer NitroSense 5.2.84** (`Nitro Sense_Acer_5.2.84_W11x64_A.zip`) paketinin `AcerHardwareService.exe`, `AcerAgentService.exe`, `AcerECKeyboardController.dll`, `AcerQAAgent.exe` ve `Nitro ANV15-41.ini` bileşenlerinden tersine mühendislik ile Linux'a portlanmış **WMI/EC çekirdek modülü + kullanıcı alanı servisi (`nitrosensed`) + CLI (`nitrosensectl`)** paketi.

İlk hedef donanım: **Acer Nitro ANV15-41** (BIOS `V1.51`, CachyOS Linux `7.3.9-1-cachyos` & `6.18-lts`), aynı zamanda tüm NitroSense v4/v5 WMI destekli Acer dizüstü bilgisayarlarla uyumludur.

## Neler Portlandı?

### 1. Kernel Modülü (`kernel/nitrosense_wmi.ko`)
- **Termal / Çalışma Profilleri:** Linux `platform-profile` (`/sys/class/platform-profile/`) + doğrudan `operation_mode` (`eco`, `quiet`, `balanced`, `performance`, `turbo`) ve `supported_profiles`.
- **Fan Kontrolü:** `fan_mode` (`auto` / `max` / `custom`) + `fan_speed` (`<cpu%>,<gpu%>`), canlı WMI okuma desteği (`GetGamingFanBehavior` & `GetGamingFanSpeed`).
- **Donanım Sensörleri (`hwmon`):** CPU, GPU, Sistem sıcaklıkları ve CPU/GPU/SYS fan RPM'leri (`GetGamingSysInfo`).
- **Pil ve Güç:** 80% Pil Sınırlayıcı (`battery_limiter`), Pil Kalibrasyonu (`battery_calibration`), USB Kapalıyken Şarj (`usb_charging`: 0/10/20/30%), AC durumu (`ac_status`), Battery Boost durumu (`battery_boost`).
- **NitroSense 5.2.84 Ek Özellikleri (`linuwu_sense`'te eksik/hatalı olanlar düzeltildi):**
  - `lcd_overdrive` (bitmask hatası düzeltildi: `(out >> 48) & 0xFF`)
  - `win_key_lock` (Windows/Menu tuşu kilidi: `SetGamingProfile` bit 24)
  - `boot_animation_sound` (açılış animasyonu/sesi: `MiscSetting 0x06`)
  - `dgpu_mux_supported` & `gpu_mode` (MUX / Discrete GPU kontrolü: `MiscSetting 0x09` / `0x02`)
  - `backlight_timeout` (klavye 30sn otomatik kapatma: `APGeAction 0x88401/0x88402`)
  - `kb_backlight_mode` (16-bayt EC klavye/RGB efekti: `SetGamingKBBacklight`)
- **WMI Olayları (`APGeEvent`):** NitroSense/Mode tuşu ile profil döngüsü, AC/Battery Boost bildirimleri (`allow_coexist=1` ile mevcut `linuwu_sense` yüklüyken dahi güvenli çalışma).
- **CachyOS Clang/LLVM + DKMS:** Kernel `.config` dosyasında `CONFIG_CC_IS_CLANG=y` algılayıp otomatik `LLVM=1` ile derler.

### 2. Yerel BamboUI (C++20 / WebGPU) Masaüstü Arayüzü, Daemon, CLI ve DTS:X Ses (`gui/`, `userspace/`, `audio/`)
- **`nitrosense-gui` (BamboUI / C++20 / Dawn WebGPU):** [BamboUI](https://bamboui.art/) üzerine sıfırdan yazılmış %100 GPU hızlandırmalı yerel C++20 masaüstü uygulaması (`gui/`). Doğrudan POSIX Unix socket (`/run/nitrosensed.sock`) JSON-RPC ve sysfs geri dönüş (fallback) desteğiyle düşük gecikmeli çalışır.
  - **5 Tam İşlevli Kontrol Modülü:**
    1. **Ana Sayfa:** Güç/AC/Pil/Battery Boost özeti, donanım destekli WMI çalışma profilleri, GPU hızlandırmalı `Canvas2D` dairesel sıcaklık/RPM göstergeleri ve canlı ayrık NVIDIA GPU telemetrisi.
    2. **Fan Kontrolü:** `Oto` / `Maks` / `Özel` mod geçişi, CPU ve GPU özel fan yüzdesi sürgüleri, canlı CPU/GPU sıcaklık işaretçili `Canvas2D` sıcaklık-fan eğrisi grafiği ve 6 noktalı histerezisli eğri editörü.
    3. **İzleme ve GPU:** Duraklat/Devam Et kontrollü 60 örneklik canlı sıcaklık ve fan RPM `Canvas2D` grafikleri, NVIDIA NVML güç limiti (VBIOS kilit algılamalı), çekirdek/bellek saat offseti ve `Nitro ANV15-41.ini` OC senkronizasyonu.
    4. **Ses (DTS:X):** PipeWire `filter-chain` durum çubuğu, TBHDX bas ve Diyalog Netliği anahtarları, 9 adet DTS:X profili (Kulaklık/Harici çıkış dahil) ve 10-Bant DTS Eagle-GEQ (32 Hz - 16 kHz) dikey sürgü bankası.
    5. **Sistem ve Pil:** Oyun Algılama Otomasyonu (`Auto Game Mode`: `gamemoded` ve süreç izleme), %80 pil sınırlayıcı, pil kalibrasyonu, USB şarj kesme eşiği, NitroSense 5.2.84 WMI donanım anahtarları ve yerleşik BamboUI HSV renk seçicili EC klavye arka ışığı kontrolü.
  - **Tema ve Erişilebilirlik:** WCAG AA kontrast doğrulamalı Koyu ve Açık tema desteği, tam klavye navigasyonu (`1`-`5` modül geçişi, `Tab`/`Shift+Tab` + `Enter`, `Ctrl+T` tema, `Ctrl+R` yenile, `Ctrl+Q` çıkış, `Escape` bildirim kapatma) ve fiziksel Nitro tuşu için tek-örnek (single-instance) pencere odaklama.
- **XPERI DTS:X Ultra PipeWire DSP (`audio/dts_profiles_10251758.json` & `nitrosense_dts.py`):** `XPERI DTS 1.14.18.0` paketinin `Acer10251758` klasöründen (`Realtek ALC245`, `1025:1758`) çıkarılan 7 adet 44.1/48 kHz Q30 biquad hoparlör kalibrasyon profili (`music`, `movie`, `voice`, `strategy`, `rpg`, `shooter`, `custom`), harici/kulaklık nötr profili (`headphone`), **10-Bant Grafik Ekolayzır (32 Hz - 16 kHz)**, TBHDX bas ve Diyalog Netliği desteği; harici LADSPA/LV2 eklentisi gerektirmeden doğrudan PipeWire yerleşik `bq_raw` ve `bq_peaking` motorlarıyla çalışır.
- **`nitrosensectl`:** Canlı durum panosu (`status`, `watch`), profil değiştirme, fan kontrolü, DTS ses ve 10-bant EQ yönetimi (`audio`), pil/USB/özellik ayarları, klavye aydınlatma ve `Nitro ANV15-41.ini` RTX 4050 OC profilleri (`Quiet: 0/0`, `Balanced: 0/0`, `Performance: +100/+200 MHz`).
- **`nitrosensed` (`systemd` servisi):** Başlangıçta ayarları geri yükler, AC/Pil geçişinde otomatik profil değiştirir, fiziksel **Nitro tuşuna (`E0 75` / `KEY_PROG1`)** basıldığında `nitrosense-gui` penceresini doğrudan açar veya öne getirir (tek örnek / single-instance), sıcaklığa göre yazılım fan eğrisi (`fan_curve`), NVML GPU güç limiti / OC senkronizasyonu (`gpu_oc`) ve **Oyun Algılama Otomasyonu (`game_mode`: `gamemoded` veya süreç listesi)** sunar.
- **Otomatik Backend Algılama:** `nitrosense_wmi` yüklüyse doğrudan onu kullanır; yüklenmediyse mevcut `linuwu_sense` üzerinden de çalışır.

## BamboUI Arayüzünü Bağımsız Derleme

Gereksinimler: CMake >= 3.22, Ninja, C++20 derleyici (GCC/Clang), GLFW 3, FreeType, HarfBuzz, ICU ve Vulkan sürücüsü (Dawn WebGPU otomatik indirilir).

```bash
cmake -S gui -B gui/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build gui/build --target nitrosense-gui -j "$(nproc)"
./gui/build/nitrosense-gui
```

Mevcut yerel bir BamboUI derlemesi varsa hızlı derleme için:
```bash
cmake -S gui -B gui/build -G Ninja \
  -DBAMBOO_SOURCE_DIR=/yol/bamboui \
  -DBAMBOO_BUILD_DIR=/yol/bamboui/build
cmake --build gui/build --target nitrosense-gui -j "$(nproc)"
```

## Kurulum

### Seçenek A: Mevcut `linuwu_sense` ile yan yana (güvenli test)
```bash
cd /home/mes/MesArch/nitrosense-linux
sudo ./install.sh
```

### Seçenek B: `linuwu_sense` / `acer_wmi` yerine tamamen geçiş (Hotkey/Mode tuşu sahipliği dahil)
```bash
cd /home/mes/MesArch/nitrosense-linux
sudo ./install.sh --replace-linuwu
```

## Kullanım Örnekleri

```bash
# Tüm sensör, fan, güç, GPU ve NitroSense durumunu göster
nitrosensectl status

# Canlı takip (1 saniye aralıkla)
nitrosensectl watch

# Termal profil değiştir (eco | quiet | balanced | performance | turbo)
nitrosensectl profile performance
nitrosensectl profile balanced

# Fan kontrolü
nitrosensectl fan auto
nitrosensectl fan max
nitrosensectl fan custom 60 70

# Pil %80 sınırlayıcı ve USB şarj
nitrosensectl battery limiter on
nitrosensectl battery usb-charging 30

# NitroSense 5.2.84 donanım özellikleri
nitrosensectl feature backlight-timeout on
nitrosensectl feature lcd-overdrive on
nitrosensectl feature boot-sound off
nitrosensectl feature win-key-lock on

# Nitro ANV15-41.ini RTX 4050 OC durumu / uygula / sıfırla (root gerekir)
nitrosensectl gpu-oc status
sudo nitrosensectl gpu-oc apply
sudo nitrosensectl gpu-oc reset

# XPERI DTS:X Ultra PipeWire ses profilleri ve 10-bant EQ
nitrosensectl audio status
nitrosensectl audio music
nitrosensectl audio headphone --eq on --bands 2,3,1,0,0,0,1,2,2,1
nitrosensectl audio off
```

## Protokol Belgesi
Tersine mühendislik ile çıkarılan tüm WMI GUID, Method ID ve bitmask detayları için bkz. [docs/PROTOCOL.md](docs/PROTOCOL.md).
