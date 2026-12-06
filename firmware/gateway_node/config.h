#ifndef GATEWAY_CONFIG_H
#define GATEWAY_CONFIG_H

// Load user credentials if secrets.h exists; otherwise fall back to template placeholders
#if __has_include("secrets.h")
  #include "secrets.h"
#else
  #include "secrets.example.h"
#endif

// ============================================================================
// Hardware Pin Mapping (ESP32-WROOM-32 DevKit)
// ============================================================================

// NRF24L01+ on VSPI
#define PIN_NRF_SCK         18
#define PIN_NRF_MISO        19
#define PIN_NRF_MOSI        23
#define PIN_NRF_CSN         21
#define PIN_NRF_CE          22

// Physical Toggle Switch (Active = HIGH / Open, Standby Sleep = LOW / Connected to GND)
// Defaulting Active to HIGH with INPUT_PULLUP ensures the board runs normally even
// before a physical switch is wired. GPIO 33 is an RTC GPIO (supports EXT0 wake-up).
#define PIN_POWER_SWITCH    33
#define ENABLE_SWITCH_SLEEP true

// Optional Push Button to cycle Scan Mode locally (Full / Wi-Fi / BLE)
#define PIN_MODE_BUTTON     32

// Status LEDs & Active Buzzer
#define PIN_LED_OK          25   // Green LED: normal RF environment
#define PIN_LED_ALERT       26   // Red LED: high interference / jamming suspected
#define PIN_BUZZER          27   // Active buzzer (optional)

// ============================================================================
// Scanning & Timing Parameters
// ============================================================================
#define GATEWAY_ROOM_ID           1
#define SPECTRUM_SAMPLES_PER_CH   6      // Number of RPD samples per channel per sweep
#define DEFAULT_ALERT_THRESHOLD   45     // % congestion to raise interference alert
#define SCAN_INTERVAL_MS          2000   // Software Timer: sweep Room 1 every 2s
#define PUBLISH_INTERVAL_MS       5000   // Software Timer: push to Blynk/MQTT/BLE every 5s
#define REMOTE_OFFLINE_TIMEOUT_MS 25000  // Mark Room 2 offline if no NRF packet in 25s
#define REMOTE_SLEEP_WAKE_SEC     60     // Fallback timer wake-up when put to sleep via Blynk

// ============================================================================
// BLE GATT UUIDs (Modul 6: Bluetooth & BLE)
// ============================================================================
#define BLE_DEVICE_NAME           "SpectrumGuard-GW"
#define BLE_SERVICE_UUID          "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define BLE_CHAR_TELEMETRY_UUID   "beb5483e-36e1-4688-b7f5-ea07361b26a8"
#define BLE_CHAR_CONFIG_UUID      "6e400002-b5a3-f393-e0a9-e50e24dcca9e"

// ============================================================================
// Blynk Virtual Pin Mapping (Modul 9: IoT Platform)
// ============================================================================
#define VPIN_R1_WIFI_RSSI         V0   // Room 1 Wi-Fi RSSI (dBm)
#define VPIN_R1_RF_CONGESTION     V1   // Room 1 2.4 GHz Congestion (%)
#define VPIN_R2_WIFI_RSSI         V2   // Room 2 Wi-Fi RSSI (dBm)
#define VPIN_R2_RF_CONGESTION     V3   // Room 2 2.4 GHz Congestion (%)
#define VPIN_PEAK_CHANNEL         V4   // Peak congested 2.4 GHz channel (0..79)
#define VPIN_ALERT_STATUS         V5   // Text alert status ("NORMAL" / "INTERFERENCE!")
#define VPIN_SCAN_MODE            V6   // Segmented switch: 0=Full, 1=WiFi, 2=BLE
#define VPIN_ALERT_THRESHOLD      V7   // Slider: 10..90 (%)
#define VPIN_SYSTEM_DIAG          V8   // Diagnostics: Room 2 online + Free Heap
#define VPIN_REMOTE_SLEEP         V9   // Button: Put Gateway into Deep Sleep

#endif // GATEWAY_CONFIG_H
