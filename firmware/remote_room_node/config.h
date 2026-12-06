#ifndef REMOTE_ROOM_CONFIG_H
#define REMOTE_ROOM_CONFIG_H

// ============================================================================
// Remote Room Sensor Node Configuration (Room 2)
// ============================================================================

// Room identifier reported to Gateway & Blynk (2 = Room 2, 3 = Room 3, etc.)
#define REMOTE_ROOM_ID            2

// Target Wi-Fi SSID whose strength you want to measure in this room.
// Leave as "" to automatically track the strongest visible 2.4 GHz AP.
#define TARGET_WIFI_SSID          "YourWiFiSSID"

// ============================================================================
// Hardware Pin Mapping (ESP32-WROOM-32 DevKit)
// ============================================================================

// NRF24L01+ on VSPI
#define PIN_NRF_SCK               18
#define PIN_NRF_MISO              19
#define PIN_NRF_MOSI              23
#define PIN_NRF_CSN               21
#define PIN_NRF_CE                22

// Power Mode Toggle Switch (INPUT_PULLUP):
//   HIGH (Open / unwired) = Continuous Live Mode (sends every 5s, ideal for demos)
//   LOW  (Closed to GND)  = Battery-Saver Mode (scan -> TX -> Deep Sleep 10s)
#define PIN_POWERSAVE_SWITCH      33

// Status LED (blinks on each successful telemetry transmission)
#define PIN_STATUS_LED            2   // Built-in ESP32 blue LED (or external LED)

// ============================================================================
// Scanning & Timing Parameters
// ============================================================================
#define SPECTRUM_SAMPLES_PER_CH   6
#define ALERT_THRESHOLD_PCT       45
#define CONTINUOUS_INTERVAL_MS    5000
#define DEEP_SLEEP_INTERVAL_SEC   10

#endif // REMOTE_ROOM_CONFIG_H
