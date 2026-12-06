# SpectrumGuard IoT — Multi-Room 2.4 GHz RF Spectrum & Wi-Fi Strength Monitor

A passive, multi-room **2.4 GHz RF Congestion / Interference Detector & Wi-Fi Signal Strength Monitor** built with **ESP32**, **NRF24L01+**, **FreeRTOS**, **BLE**, **MQTT/HTTP**, and **Blynk 2.0**. Both nodes have their NRF24L01+ radios in **passive receive mode** (`testRPD()`) to detect congested 2.4 GHz channels or potential interference, while the ESP32's built-in Wi-Fi radio measures exact **Wi-Fi RSSI (dBm)** in each room. The NRF24L01+ measures raw 2.4 GHz RF energy/congestion (`testRPD()` >= -64 dBm) across 1 MHz channels, whereas the **ESP32's Wi-Fi radio** measures exact per-SSID **Wi-Fi RSSI (dBm)**. By transmitting Room 2's readings to Room 1 over NRF24L01+ (Channel 76 = 2.476 GHz, inside the legal 2.4 GHz ISM band), Room 2 can still report Wi-Fi signal strength even from **Wi-Fi dead zones** where a normal Wi-Fi/MQTT connection would drop.

---

```mermaid
flowchart LR
    subgraph R2["Room 2: Remote Sensor Node (ESP32 #2)"]
        W2["Core 0: Passive Wi-Fi Scan\n(Target SSID RSSI dBm)"] -->|FreeRTOS Queue| RF2["Core 1: NRF24L01+ #2\n(Passive 2.4GHz Sweep + TX)"]
        SW2["Toggle Switch\n(Live vs. Deep Sleep)"] --> RF2
    end

    RF2 ==>|"NRF24 Telemetry Packet\n(Ch 76, Auto-Ack, 24 bytes)"| RF1

    subgraph R1["Room 1: Gateway Node (ESP32 #1)"]
        RF1["Core 1: NRF24L01+ #1\n(Room 1 Sweep + Room 2 RX)"] -->|FreeRTOS Queue| NET["Core 0: Wi-Fi + Blynk +\nMQTT + HTTP + BLE"]
        IO1["Core 1: Switch, Mode Btn,\nLEDs & Buzzer"] <-->|Mutex| NET
    end

    NET --> BLYNK["Blynk 2.0 Mobile/Web Dashboard"]
    NET --> MQTT["MQTT Broker & Local HTTP /status"]
    NET --> BLE["Phone BLE App (nRF Connect)"]
```

---

## Course Module Coverage (9 / 10 Modules)

| Module | Topic | Implementation in This Project |
| :--- | :--- | :--- |
| **Modul 1** | Synchronous Multiprocessing (SMP) | Tasks explicitly pinned across **Core 0** (Wi-Fi/Blynk/MQTT/HTTP/BLE) and **Core 1** (NRF24L01+ RF scanning & GPIO I/O) via `xTaskCreatePinnedToCore()`. |
| **Modul 2** | Task Management | Multiple FreeRTOS tasks with distinct priorities, stack sizes, and `vTaskSuspend()` prior to entering Deep Sleep. |
| **Modul 3** | Memory Management & Queue | `telemetryQueue` (`xQueueCreate`, `xQueueSend`, `xQueueReceive`) on Gateway and `wifiResultQueue` (`xQueueOverwrite`) on Remote Node, plus live `esp_get_free_heap_size()` and `uxTaskGetStackHighWaterMark()` reporting. |
| **Modul 4** | Deadlock & Synchronization | `configMutex` and `stateMutex` (`xSemaphoreCreateMutex`) with bounded `pdMS_TO_TICKS(100)` timeouts and small critical sections to prevent race conditions and deadlocks. |
| **Modul 5** | Software Timer | FreeRTOS `xTimerCreate()` / `xTimerStart()` driving periodic RF sweeps (2s) and cloud/BLE publish cycles (5s) without blocking `delay()` loops. |
| **Modul 6** | Bluetooth & BLE | Built-in ESP32 **BLE GATT Server** (`SpectrumGuard-GW`) notifying live multi-room status and accepting remote config writes (`MODE:0..2`, `THR:10..90`, `SLEEP`). |
| **Modul 7** | MQTT, HTTP, & Wi-Fi | Live Wi-Fi RSSI monitoring (`WiFi.RSSI()` & `WiFi.scanNetworks()`), **MQTT** JSON publish/command subscribe (`PubSubClient`), and a local **HTTP** server (`/` HTML page + `/status` JSON API). |
| **Modul 8** | Power Management | **Gateway:** Physical switch or Blynk button powers down NRF24 + Wi-Fi and enters **Deep Sleep** with RTC GPIO EXT0 / Timer wake-up. **Remote Node:** Switch enables battery-saver duty-cycled **Timer Deep Sleep** (`RTC_DATA_ATTR` persists packet counter). |
| **Modul 9** | IoT Platform (Blynk) | Real-time **Blynk 2.0** dashboard (`V0`–`V9`) comparing Room 1 & Room 2 Wi-Fi RSSI, 2.4 GHz congestion, peak channel, alerts, scan mode, threshold, and remote sleep. |
| **Modul 10** | MESH *(Optional)* | Not required for 7/10; can be extended by adding a 3rd ESP32 using `RF24Network` or `PainlessMesh`. |

---

### Core Components (Required)
> **Important Buying Tip:** Buy the **NRF24L01+ Socket Adapter Modules (8-pin breakout with built-in AMS1117 3.3V regulator)**! NRF24L01+ PA/LNA modules draw brief 115 mA spikes that frequently brown out the ESP32's onboard 3.3V pin when wired directly.


| Qty | Component | Notes / Specs |
| :---: | :--- | :--- |
| **2** | **ESP32-WROOM-32 DevKit (30-pin or 38-pin)** | 1× Gateway Node (Room 1), 1× Remote Sensor Node (Room 2) |
| **2** | **NRF24L01+ 2.4 GHz Transceiver** | Either standard PCB antenna or **PA/LNA + SMA external antenna** (PA/LNA gives much better wall penetration between rooms) |
| **2** | **NRF24L01+ 3.3V Adapter Board (AMS1117)** | Strongly recommended! Powers NRF24 reliably from ESP32 `VIN / 5V` pin |
| **2** | **Electrolytic Capacitor (10µF – 100µF, >=10V)** | Solder/place across NRF24 `VCC` and `GND` if not using the adapter board (still good to have!) |
| **2** | **SPST Toggle Switch (2-pin or 3-pin)** | 1× Gateway Active/Deep-Sleep switch, 1× Remote Node Live/Battery-Saver switch |
| **1** | **Tactile Push Button (6×6mm)** | Optional local button on Gateway to cycle Scan Mode (Full / Wi-Fi / BLE) |
| **2** | **5mm LEDs (1× Green, 1× Red)** | Gateway normal vs. interference alert indicators |
| **2** | **220Ω or 330Ω Resistors** | Current-limiting resistors for the two LEDs |
| **1** | **5V / 3.3V Active Buzzer** | Audible interference alert on Gateway (optional) |
| **2** | **Breadboards (400-point or 830-point)** | 1 per node for clean assembly |
| **1 set** | **Jumper Wires (Male-Female & Male-Male)** | ~40 pcs total |
| **2** | **USB Cables (Micro-USB or USB-C matching your ESP32)** | Must be **data-capable** USB cables (not charge-only) |
| **1** | **USB Power Bank (any 5V power bank)** | Powers the Remote Room Node while testing in another room! |

---

## Wiring Guide

### Gateway Node (Room 1) & Remote Node (Room 2) — NRF24L01+ (VSPI)

Both nodes use the **exact same SPI pins** for the NRF24L01+:

| NRF24L01+ Pin | ESP32 GPIO | Notes |
| :---: | :---: | :--- |
| `VCC` | `5V / VIN` *(via adapter)* or `3.3V` *(direct)* | **Never** connect 5V directly to a bare NRF24L01+! Only use `5V` if using the 8-pin AMS1117 adapter board. |
| `GND` | `GND` | Common ground |
| `CE` | **GPIO 22** | Chip Enable |
| `CSN` | **GPIO 21** | SPI Chip Select |
| `SCK` | **GPIO 18** | VSPI Clock |
| `MOSI` | **GPIO 23** | VSPI MOSI |
| `MISO` | **GPIO 19** | VSPI MISO |
| `IRQ` | *(Not connected)* | Unused |

### Gateway Node (Room 1) — Peripherals

| Component | ESP32 GPIO | Other Side | Behavior |
| :--- | :---: | :---: | :--- |
| **Power / Sleep Toggle Switch** | **GPIO 33** | `GND` | Open (`HIGH`) = Active; Closed (`LOW`) = Deep Sleep (wakes when flipped back Open) |
| **Mode Cycle Button** *(optional)* | **GPIO 32** | `GND` | Press to cycle Full 2.4 GHz → Wi-Fi Only → BLE Only |
| **Green LED (Normal)** | **GPIO 25** | 220Ω → `GND` | ON when RF environment is normal |
| **Red LED (Alert)** | **GPIO 26** | 220Ω → `GND` | ON when interference/congestion exceeds threshold |
| **Active Buzzer** *(optional)* | **GPIO 27** | `GND` | Short alert beep when interference is detected |

### Remote Sensor Node (Room 2) — Peripherals

| Component | ESP32 GPIO | Other Side | Behavior |
| :--- | :---: | :---: | :--- |
| **Power-Saver Toggle Switch** | **GPIO 33** | `GND` | Open (`HIGH`) = Live mode (5s updates); Closed (`LOW`) = Deep Sleep 10s between scans |
| **Status LED** | **GPIO 2** | *(Onboard LED)* | Blinks briefly on each acknowledged packet sent to Gateway |

---

## Blynk 2.0 Setup (`V0` – `V9`)

In **Blynk.Console**, create a new Template (Hardware: **ESP32**, Connection: **WiFi**) and add these Datastreams:

| Virtual Pin | Name | Data Type | Min / Max | Suggested Widget |
| :---: | :--- | :---: | :---: | :--- |
| **V0** | Room 1 Wi-Fi RSSI | Integer | `-100` to `-20` | Gauge / Chart (Units: `dBm`) |
| **V1** | Room 1 RF Congestion | Integer | `0` to `100` | Gauge / Chart (Units: `%`) |
| **V2** | Room 2 Wi-Fi RSSI | Integer | `-100` to `-20` | Gauge / Chart (Units: `dBm`) |
| **V3** | Room 2 RF Congestion | Integer | `0` to `100` | Gauge / Chart (Units: `%`) |
| **V4** | Peak Busy Channel | Integer | `0` to `79` | Value Display |
| **V5** | Interference Status | String | — | Label (`NORMAL` / `INTERFERENCE DETECTED!`) |
| **V6** | Scan Band Mode | Integer | `0` to `2` | Segmented Switch (`0=Full`, `1=WiFi`, `2=BLE`) |
| **V7** | Alert Threshold | Integer | `10` to `90` | Slider (Default: `45`) |
| **V8** | System Diagnostics | String | — | Label (`R2:ON \| Heap:132KB`) |
| **V9** | Remote Deep Sleep | Integer | `0` to `1` | Push Button (`1` = Sleep for 60s) |

---

## Software Setup & Upload (Arduino IDE)

### 1. Install Board & Libraries

1. Install **esp32 by Espressif Systems** via Arduino IDE **Boards Manager**.
2. Install these 3 libraries via **Library Manager**:
   - **RF24** by TMRh20
   - **Blynk** by Volodymyr Shymanskyy
   - **PubSubClient** by Nick O'Leary

### 2. Configure Credentials

1. **Gateway Node:** Copy `firmware/gateway_node/secrets.example.h` → `firmware/gateway_node/secrets.h` and fill in your `BLYNK_TEMPLATE_ID`, `BLYNK_TEMPLATE_NAME`, `BLYNK_AUTH_TOKEN`, `WIFI_SSID`, and `WIFI_PASSWORD`.
2. **Remote Room Node:** Open `firmware/remote_room_node/config.h` and set `TARGET_WIFI_SSID` to the same Wi-Fi network name (or set `""` to auto-track the strongest nearby AP).

### 3. Critical Arduino IDE Board Settings

Because the Gateway runs **Wi-Fi + BLE + Blynk + MQTT + HTTP** together, select:
- **Board:** `ESP32 Dev Module`
- **Partition Scheme:** **`Huge APP (3MB No OTA / 1MB SPIFFS)`** *(required so Wi-Fi + BLE fits in flash!)*
- **Upload Speed:** `115200` or `921600`

### 4. Upload Both Sketches

1. Open `firmware/gateway_node/gateway_node.ino` → Upload to **ESP32 #1**.
2. Open `firmware/remote_room_node/remote_room_node.ino` → Upload to **ESP32 #2**.

---

## Live Demo Checklist (For Grading Presentation)

1. **Serial Monitor (115200 baud):** Shows boot wake-up cause, dual-core initialization, Room 2 NRF24 packet receipts, and `[MEM]` free heap / stack high-water mark logs (**Modules 1, 2, 3, 5**).
2. **Multi-Room Wi-Fi Test:** Carry **ESP32 #2** (powered by a power bank) into another room or hallway and watch `V2` (Room 2 Wi-Fi RSSI) drop in real time on **Blynk** while Room 1 stays strong (**Modul 9**).
3. **Local HTTP & MQTT:** Open `http://<gateway-ip>/` and `http://<gateway-ip>/status` in a browser, and subscribe to `spectrumguard/room/telemetry` in **MQTT Explorer** (`broker.hivemq.com`) (**Modul 7**).
4. **BLE Control:** Connect to **`SpectrumGuard-GW`** using the **nRF Connect** mobile app, enable Notifications on the Telemetry characteristic, and write `THR:30` or `MODE:1` to the Config characteristic (**Modul 6**).
5. **Power Management:** Flip the Gateway toggle switch to Standby (`LOW`) to show Deep Sleep power drop, then flip back (`HIGH`) to trigger instant EXT0 wake-up; flip the Remote Node switch (`LOW`) to show 10-second duty-cycled Timer Deep Sleep (**Modul 8**).

---

## Repository Structure

```text
SpectrumGuard-IoT/
├── README.md
├── .gitignore
├── common/
│   └── protocol.h                    # Reference copy of shared 24-byte NRF24 packet struct
└── firmware/
    ├── gateway_node/                 # Open gateway_node.ino in Arduino IDE
    │   ├── gateway_node.ino
    │   ├── config.h
    │   ├── protocol.h
    │   └── secrets.example.h         # Copy to secrets.h (gitignored)
    └── remote_room_node/             # Open remote_room_node.ino in Arduino IDE
        ├── remote_room_node.ino
        ├── config.h
        └── protocol.h
```