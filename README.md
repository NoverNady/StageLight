# StageLight — Shadow Theater 3-Curtain RGB Lighting Controller

A production-ready wireless lighting controller for a 3-curtain shadow theater (**Right / Center / Left**), powered by **1× ESP32 Master** + **2× ESP8266 NodeMCU V3 Slaves**, with a 100% offline **Arabic (RTL)** interactive stage web dashboard, an onboard ESP32 timeline automation engine, and **Dual-Mode Wireless OTA Updates** (Cloud Pull + Local Offline Web OTA).

---

## Repository Structure

```text
/
├── README.md
├── ota/
│   └── manifest.json      # Example Cloud Pull OTA manifest (for GitHub Releases / HTTP(S))
├── tools/
│   └── build_ui.py        # Minifies + GZIP-compresses web/ into master/web_ui.h & syncs protocol.h
├── web/
│   ├── index.html         # Single-page Arabic (RTL) stage controller UI (zero CDN dependencies)
│   ├── styles.css         # High-contrast dark theater UI
│   └── app.js             # Live control, timeline editor, settings, Dual-Mode OTA & Mock Mode
├── shared/
│   └── protocol.h         # Single source of truth: FW_VERSION, 24-key NEC IR tables & UDP packets
├── master/
│   ├── master.ino         # ESP32 DevKit (38-pin) firmware (SoftAP + HTTP API + OTA + Web UI)
│   ├── ir_controller.h    # Non-blocking single-shot NEC IR sender (0 repeats, 55ms guard gap)
│   ├── udp_sync.h         # Master-to-Slave UDP fanout, heartbeat/version tracker & OTA status sync
│   ├── show_engine.h      # Onboard MM:SS timeline engine + ESP32 Preferences Flash persistence
│   ├── ota_manager.h      # Dual-Mode OTA engine (temporary AP+STA Cloud Pull + LittleFS Local OTA)
│   ├── protocol.h         # Auto-synced copy of shared/protocol.h (for direct Arduino IDE builds)
│   └── web_ui.h           # Auto-generated GZIP PROGMEM UI bundle
└── slave/
    ├── slave.ino          # NodeMCU V3 (ESP-12E) firmware (EEPROM SLAVE_ID + HTTP Pull OTA)
    └── protocol.h         # Auto-synced copy of shared/protocol.h (for direct Arduino IDE builds)
```

---

## Preview & Edit the Web UI Locally (Mock Mode)

Open `web/index.html` directly in your browser (or serve `web/` via any local server). When opened on `file://` or `localhost`, **Mock Mode** activates automatically:

- Simulates the ESP32 onboard timer, live curtain glow colors/modes, and `localStorage` persistence.
- Simulates both **Cloud Pull OTA** and **Local Offline `.bin` OTA** (including the Show-Running guard, `0xE9` magic byte validation, live progress bars, and version upgrades).
- Comes preloaded with a 7-cue Arabic demo show so you can test playback immediately.

### Rebuild `master/web_ui.h` After Any UI or Protocol Edit

Run this single command from the repository root (Python 3 stdlib only — no pip packages needed):

```bash
python3 tools/build_ui.py
```

This minifies and GZIP-compresses `web/` into `master/web_ui.h` (~29 KB in `PROGMEM`) and syncs `shared/protocol.h` into both `master/` and `slave/`.

---

## Hardware & Wiring Summary

| Unit | Board | Board ID | IR Emitter Pin | Driver Circuit |
| :--- | :--- | :---: | :--- | :--- |
| **Master** | ESP32 DevKit (38-Pin) | `1` | `GPIO 4` | 2N2222 NPN low-side switch → IR LED wrapped on floodlight receiver |
| **Slave 1** | NodeMCU V3 (ESP-12E) | `2` (EEPROM) | `D2` (`GPIO 4`) | 2N2222 NPN low-side switch → IR LED wrapped on floodlight receiver |
| **Slave 2** | NodeMCU V3 (ESP-12E) | `3` (EEPROM) | `D2` (`GPIO 4`) | 2N2222 NPN low-side switch → IR LED wrapped on floodlight receiver |

- **Wi-Fi SoftAP (Master):** SSID `StageLight` | Password `12345678` | IP `192.168.4.1` | Channel `1` (`WiFi.setSleep(false)`)
- **UDP Sync Port:** `4210`
  - Slaves send `HB:<id>:<version>` every `2000ms` (backward-compatible with plain `HB:<id>`; offline after `6000ms`).
  - Master sends `CMD:<seq>:<boardMask>:<keyIdx>` via fast unicast (fallback broadcast `192.168.4.255`); Slaves deduplicate by `seq`.
  - Master pushes `CFG:<boardId>:<familyIdx>` (`0` = `0xFF`, `1` = `0xF7`) on config change and on Slave reconnect.
  - OTA packets: `OTA:<seq>:<mask>:<url>` (deduplicated by `seq` on Slaves) and `OTAST:<id>:<state>:<detail>` (`DOWNLOADING`, `FLASHING`, `REBOOTING`, `ERROR`).
- **Flicker Fix:** Both Master and Slaves transmit strictly **one** clean 32-bit NEC frame (`sendNEC(code, 32, 0)`) using a non-blocking ring buffer with a `55ms` minimum guard gap.

---

## Flashing with Arduino IDE (1.8.x / 2.x — No LittleFS Plugin Needed)

### 1. Required Arduino Libraries

Install via **Sketch → Include Library → Manage Libraries…**:

1. **`IRremoteESP8266`** (by David Conran / Crankshaft) — required for **both** Master and Slaves
2. **`ArduinoJson`** (v6.x **or** v7.x, by Benoit Blanchon) — required for **Master** only

*(All other libraries — `WiFi`, `WebServer`, `WiFiClientSecure`, `HTTPClient`, `LittleFS`, `Update`, `Preferences`, `WiFiUdp`, `EEPROM`, `ESP8266WiFi`, `ESP8266HTTPClient` — are built into the ESP32 and ESP8266 board cores.)*

### 2. Flash the ESP32 Master (`master/master.ino`)

1. Open `master/master.ino` in Arduino IDE.
2. Recommended Board Settings:
   - **Board:** `ESP32 Dev Module`
   - **Upload Speed:** `921600` (or `115200` if unstable)
   - **CPU Frequency:** `240MHz (WiFi/BT)`
   - **Flash Frequency:** `80MHz`
   - **Flash Size:** `4MB (32Mb)`
   - **Partition Scheme:** `Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS)` *(required for OTA + LittleFS `/ota/slave.bin` staging)*
3. Select the ESP32 serial port and click **Upload**.

### 3. First-Time USB Flash of Both NodeMCU Slaves (`slave/slave.ino`)

1. Open `slave/slave.ino` in Arduino IDE.
2. Set `#define DEFAULT_SLAVE_ID` at the top of the file for the initial USB flash:
   - First NodeMCU: `#define DEFAULT_SLAVE_ID 2`
   - Second NodeMCU: `#define DEFAULT_SLAVE_ID 3`
   - On first boot, the board writes its ID into **EEPROM** (magic `0x534C` + XOR checksum). All future wireless OTA updates use **ONE unified `slave.bin`** and preserve each board's EEPROM ID automatically!
   - *(Tip: To reassign a board's EEPROM ID later over USB, open Serial Monitor at `115200` baud and send `SETID 2` or `SETID 3`.)*
3. Recommended Board Settings:
   - **Board:** `NodeMCU 1.0 (ESP-12E Module)`
   - **CPU Frequency:** `80 MHz` (or `160 MHz`)
   - **Flash Size:** `4MB (FS:none OTA:~1019KB)`
   - **Upload Speed:** `115200`
4. Upload to each NodeMCU board.

---

## Dual-Mode Wireless OTA Updates

Open **`http://192.168.4.1`** and switch to the **التحديثات (OTA)** tab.

### Safety Guards Built In
- **Show-Running Lock:** All OTA operations are blocked with HTTP `409` (`أوقف العرض التلقائي أولاً قبل التحديث`) while the Show Timeline is `RUNNING`.
- **Magic Byte Validation:** Both Master and Slaves validate that every firmware `.bin` starts with `0xE9` and has a valid size before flashing or staging.
- **Zero AP+STA Channel Conflict:** Master runs in pure `WIFI_AP` (Channel 1) during normal shows. Cloud checks/downloads switch to `WIFI_AP_STA` temporarily (15s timeout), download `slave.bin` into LittleFS `/ota/slave.bin`, and **immediately disconnect STA and restore pure `WIFI_AP` on Channel 1** before triggering Slaves to pull `/ota/slave.bin` locally.

### Exporting `.bin` Files in Arduino IDE
1. Bump `FW_VERSION` in `shared/protocol.h` and run `python3 tools/build_ui.py`.
2. In Arduino IDE, open `master/master.ino` → **Sketch → Export Compiled Binary** → rename the generated `.bin` to `master.bin`.
3. Open `slave/slave.ino` → **Sketch → Export Compiled Binary** → rename the generated `.bin` to `slave.bin` (this single file safely updates both Slave #2 and Slave #3 while preserving their EEPROM IDs!).

### Method A: Cloud Pull OTA (GitHub Releases / HTTP(S))
1. Upload `master.bin` and `slave.bin` to a GitHub Release (e.g., tag `v1.2.0`) and update `ota/manifest.json` with the version, Arabic release notes, and asset URLs.
2. In the **التحديثات (OTA)** tab, enter your internet Wi-Fi SSID/password (e.g., home router or phone hotspot) and your raw `manifest.json` URL, then tap **حفظ إعدادات السحابة**.
3. Tap **فحص التحديثات الآن**, then choose **تحديث الكل (السليفات أولاً ثم الماستر)**, **تحديث السليفات (2 و 3)**, or **تحديث الماستر (1)**.

### Method B: Local Offline Web OTA (Zero Internet Required)
1. Stay connected directly to the `StageLight` Wi-Fi AP (`http://192.168.4.1`).
2. Under **التحديث المحلي بدون إنترنت**:
   - **Slaves:** Pick target (`#2 & #3`, `#2`, or `#3`), select `slave.bin`, and tap **رفع وتحديث السليفات** (uploads to ESP32 LittleFS `/ota/slave.bin` and automatically triggers local HTTP pull).
   - **Master:** Select `master.bin` and tap **رفع وتحديث الماستر** (streams directly into ESP32 OTA flash and reboots automatically).

---

## REST API Reference (Master `192.168.4.1`)

| Endpoint | Method | Payload / Description |
| :--- | :---: | :--- |
| `/` | `GET` | Serves gzipped Web UI from `PROGMEM` |
| `/api/state` | `GET` | Live playback state, `elapsedMs`, `nextCueIdx`, board statuses/versions, mapping, and curtain states |
| `/api/cmd` | `POST` | `{ "mask": 1..7, "keyIdx": 0..23 }` — live command to stage slots (`bit0=Right, bit1=Center, bit2=Left`) |
| `/api/cues` | `GET` / `POST` | Read or replace/save up to 100 show cues in ESP32 Flash (`Preferences`) |
| `/api/show/start\|pause\|resume\|stop\|seek` | `POST` | Control onboard `MM:SS` show timeline engine |
| `/api/config` | `POST` | Update stage-slot mapping, per-board IR family (`FF`/`F7`), and `autoOnBeforeColor` |
| `/api/identify` | `POST` | `{ "boardId": 1..3 }` — non-blocking visual flash test on a physical board |
| `/api/ota/status` | `GET` | Board FW versions, live OTA states, saved cloud config (`hasPass`, never raw password), manifest info, staged `slave.bin` info, and active job progress |
| `/api/ota/config` | `POST` | `{ "staSsid", "staPass", "clearPass", "manifestUrl" }` — persists cloud OTA settings in `Preferences` |
| `/api/ota/cloud/check` | `POST` | Temporarily connects STA, fetches `manifest.json` (HTTP/HTTPS with redirects), and restores pure AP Ch 1 |
| `/api/ota/cloud/update` | `POST` | `{ "target": "slaves" \| "master" \| "all", "slaveMask": 6 }` — runs cloud OTA workflow |
| `/api/ota/slaves/trigger` | `POST` | `{ "mask": 2 \| 4 \| 6 }` — sends UDP `OTA:...` to pull staged `/ota/slave.bin` |
| `/api/ota/local/slave` | `POST` | Multipart `.bin` upload (`?mask=6&autoTrigger=1`) → LittleFS `/ota/slave.bin` |
| `/api/ota/local/master` | `POST` | Multipart `.bin` upload → direct ESP32 OTA flash + reboot |
| `/ota/slave.bin` | `GET` | Serves staged `/ota/slave.bin` from LittleFS to NodeMCU Slaves over local Wi-Fi |
