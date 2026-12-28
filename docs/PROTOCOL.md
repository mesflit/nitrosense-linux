# Acer NitroSense 5.2.84 WMI/EC Protocol Specification

> **Methodology Note:** All observations below were obtained through offline static analysis using standard Linux binaries (`llvm-objdump`, `unzip`, Python PE/.pdata/xref inspection) on `Nitro Sense_Acer_5.2.84_W11x64_A.zip` and live sysfs/DMI/WMI inspection on an `Acer Nitro ANV15-41` (BIOS `V1.51`, `Sportage_RBH`). REA MCP/CLI and Ghidra were not installed on the host, so these observations are **local static-tool findings**, not REA Evidence records.

## 1. Observed WMI GUIDs on Acer Nitro ANV15-41

| WMI MOF Class | GUID | Purpose |
|---|---|---|
| `AcerGamingFunction` | `7A4DDFE7-5B5D-40B4-8595-4408E0CC7F56` | Thermal profiles, fans, sensors, LEDs, keyboard backlight, LCD overdrive, Win-key lock, GPU MUX |
| `APGeAction` (`WMID_GUID3`) | `61EF69EA-865C-4BC3-A502-A0DEBA0CB531` | AC adapter status (`0x0A`), USB power-off charging (`0x04`), keyboard 30s backlight timeout (`0x88401`/`0x88402`) |
| `BatteryHealth` (`WMID_GUID5`) | `79772EC5-04B1-4BFD-843C-61E7F77B6CC9` | Battery 80% health limiter & calibration (Methods 20 & 21) |
| `APGeEvent` | `676AA15E-6A47-4D9F-A2CC-1E6D18D14026` | Hotkey, Mode/Turbo key, AC plug/unplug, Battery Boost, and calibration WMI notifications |

## 2. `AcerGamingFunction` Methods (`7A4DDFE7-5B5D-40B4-8595-4408E0CC7F56`)

Verified from `AcerHardwareService.exe` (`0x140023930..0x140025325`), `AcerAgentService.exe` (`0x14003ae50..0x14003e2c8`), and `AcerECKeyboardController.dll` (`0x180005e20..0x18000656e`):

| Method ID | MOF Name | Input | Output / Bit Layout | Binary Evidence |
|---:|---|---|---|---|
| `1` | `SetGamingProfile` | `u64` | LCD Overdrive: `on ? 0x0001000000000010 : 0x10`<br>Win-Key Lock: `on ? 0x01000002 : 0x02` | `AcerAgentService.exe` `0x14003dd20`, `0x14003e297` |
| `2` | `SetGamingLED` | `u8[]` / `u64` | Keyboard/Turbo LED on/off | `AcerECKeyboardController.dll` `0x180005ec6` |
| `3` | `GetGamingProfile` | `u32` (`0`) | Byte 0 = status (`0=OK`), Byte 3 (`>>24`) = Win-Key Lock, Byte 6 (`>>48`) = LCD Overdrive | `AcerHardwareService.exe` `0x1400111f8`, `AcerAgentService.exe` `0x14003c2e2`, `0x14003c768` |
| `4` | `GetGamingLED` | `u32` | Byte 0 = status, `out & 0x03` = Turbo LED state | `AcerHardwareService.exe` `0x14001671b` |
| `5` | `GetGamingSysInfo` | `u32` | `0x0000`: `(out >> 24) & 0xFFFF` supported sensors mask<br>`0x0002`: `((out >> 40) & 0xFF) == 1` Battery Boost<br>`(sensor_id << 8) \| 0x01`: `(out >> 8) & 0xFFFF` sensor value | `AcerHardwareService.exe` `0x140016a69`, `AcerAgentService.exe` `0x14003c80e..0x14003d078` |
| `6` / `7` | `SetGamingRgbKb` / `GetGamingRgbKb` | `u64` / `u32` | Per-zone RGB keyboard color | `AcerECKeyboardController.dll` `0x180006127` |
| `14` / `15` | `SetGamingFanBehavior` / `GetGamingFanBehavior` | `(mode << 16) \| mask` | `0x410009` Auto all, `0x820009` Max all, `0xC30009` Custom all, `0x10001`/`0x30001` CPU Auto/Custom, `0x400008`/`0xC00008` GPU Auto/Custom | `AcerAgentService.exe` `0x14002bfdd`, `0x14003d86a`, `0x14003ae61` |
| `16` / `17` | `SetGamingFanSpeed` / `GetGamingFanSpeed` | `(pct << 8) \| fan_id` | `fan_id`: `1` = CPU, `4` = GPU; `pct`: `0..100` | `AcerAgentService.exe` `0x14003d934..0x14003da3a`, `0x14003b2c9` |
| `20` / `21` | `SetGamingKBBacklight` / `GetGamingKBBacklight` | `u8[16]` | `[mode, speed, brightness, 0, direction, R, G, B, 0x03, 0x01, 0..0]` | `AcerECKeyboardController.dll` `0x1800064b5..0x18000653f` |
| `22` / `23` | `SetGamingMiscSetting` / `GetGamingMiscSetting` | `((val << 8) \| idx)` / `idx` | `0x02`: GPU Mode/MUX (Set uses `val+1`)<br>`0x06`: Boot Animation & Sound (`val & 3`)<br>`0x09`: dGPU MUX support<br>`0x0A`: Supported operation modes bitmask<br>`0x0B`: Active operation mode (`0=Quiet, 1=Balanced, 4=Performance, 5=Turbo, 6=Eco`) | `AcerHardwareService.exe` `0x14000cc6f`, `0x14000cdef`, `0x14000d006`, `0x1400113a0`; `AcerAgentService.exe` `0x14003c309`, `0x14003c359`, `0x14003dd50`, `0x14003dd80` |

### Sensor IDs for `GetGamingSysInfo((id << 8) | 0x01)`

| Sensor ID | Channel | Unit |
|---:|---|---|
| `0x01` | CPU Temperature | °C (`* 1000` in `hwmon`) |
| `0x02` | CPU Fan Speed | RPM |
| `0x03` | System Temperature | °C |
| `0x06` | GPU1 Fan Speed | RPM |
| `0x08` | SYS1 Fan Speed | RPM |
| `0x09` | GPU2 Fan Speed | RPM |
| `0x0A` | GPU1 Temperature | °C |

## 3. `APGeAction` Methods (`79772EC5-04B1-4BFD-843C-61E7F77B6CC9`)

| Method ID | MOF Name | Usage | Binary Evidence |
|---:|---|---|---|
| `2` | `GetFunction(0x0A)` | AC status: bit 8 (primary AC), bit 9 (dual AC) | `AcerHardwareService.exe` `0x1400168f2..0x1400169e2` |
| `2` / `1` | `GetFunction(0x88401)` / `SetFunction` | Keyboard 30s backlight timeout: `((out >> 40) & 0xFF) == 0x1E`; Set `0x1E0000088402` (on) / `0x88402` (off) | `AcerAgentService.exe` `0x14003c62b`, `0x14003e107` |
| `2` / `1` | `GetFunction(0x04)` / `SetFunction` | USB Power-Off Charging cutoff (`0%`, `10%`, `20%`, `30%`) | Verified against BIOS & `linuwu_sense` |
| `20` / `21` | `GetBatteryFunctionData` / `SetBatteryFunctionData` | Battery 80% health limiter (`mask=1`) and calibration (`mask=2`) | `AcerQAAgent.exe` `0x140322963`, `0x140323272` |

## 4. `Nitro ANV15-41.ini` GPU Overclock Profiles

Extracted directly from `AgentService/driver/x64/Nitro ANV15-41.ini`:

| PCI ID | Quiet (Core / Mem) | Balanced (Core / Mem) | Performance (Core / Mem) |
|---|---|---|---|
| `10de:28a0` (RTX 4060 Mobile) | +0 / +0 MHz | +0 / +0 MHz | +100 / +200 MHz |
| `10de:28a1` (RTX 4050 Mobile — this machine) | +0 / +0 MHz | +0 / +0 MHz | +100 / +200 MHz |
| `10de:25ac` (RTX 3050 Mobile) | +0 / +0 MHz | +0 / +0 MHz | +100 / +0 MHz |
| `10de:25ad` (RTX 3050 6GB Mobile) | +0 / +0 MHz | +0 / +0 MHz | +100 / +200 MHz |

## 5. XPERI DTS:X Ultra (`Acer10251758`) Speaker Calibration Binary Format

Extracted from `XPERI DTS_XPERI_1.14.18.0_W11x64.zip` (`Acer10251758`, matching Realtek ALC245 Subsystem ID `0x10251758`):
- `dts_apo4_oem_config_10251758.xml`: maps 7 `APO4-Internal Stereo` modes (`Music`, `Movie`, `Voice`, `Game1..3`, `Custom Audio`) to their 44.1 kHz / 48 kHz GPEQ blobs, TBHDX speaker size/bass level, Dialog Enhancement (`DE`), and MBHL boost (`+6.9..+7.0 dB`).
- `dts_gpeq_mode*_{44k,48k}_10251758.bin` (4720 bytes = 2 channels x 2360 bytes):
  - Header (`offset 0..7`): `u32 total_order` (`2 * N_biquads`), `u32 reserved`
  - Biquad stages (`offset 8 + 24*i`): `<Iiiiii` = `(shift, b0, b1, b2, -a1, -a2)` in fixed-point Q(32-shift) (typically `shift=2` -> Q30, `scale = 2^30`).
  - Converted directly to PipeWire built-in `bq_raw` dual-rate (`44100` / `48000`) filter-chain nodes in `audio/dts_profiles_10251758.json`.
- `DES Driver 1.0.0.3020` (`ADESv2Svc.exe`, `FUB.exe`): verified as Windows Store telemetry/registration helper (`ResponseToXSense`, UEFI `AcerDeviceEnablingServiceFlag`); no Linux hardware driver required.
