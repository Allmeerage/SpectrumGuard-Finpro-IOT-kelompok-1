#include "config.h"

#include <Arduino.h>
#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include "esp_sleep.h"

#include "protocol.h"

// ============================================================================
// Persistent RTC Counter (Survives ESP32 Deep Sleep)
// ============================================================================
RTC_DATA_ATTR uint32_t rtcSequenceNum = 0;

// ============================================================================
// Hardware & FreeRTOS Objects
// ============================================================================
RF24 radio(PIN_NRF_CE, PIN_NRF_CSN);

struct WifiScanResult {
  int8_t  rssiDbm;
  uint8_t qualityPct;
  uint8_t channel;
  uint8_t nearbyApCount;
};

QueueHandle_t wifiResultQueue = nullptr;
TimerHandle_t cycleTimer      = nullptr;
TaskHandle_t  hWifiScanTask   = nullptr;
TaskHandle_t  hRfTxTask       = nullptr;

// ============================================================================
// Helper: Configure NRF24L01+ for Telemetry Transmit
// ============================================================================
void configureRadioForTx() {
  radio.stopListening();
  radio.setAutoAck(true);
  radio.setRetries(10, 15); // 2.75 ms delay x 15 retries (~41 ms burst)
  radio.setDataRate(RF24_1MBPS);
  radio.setPALevel(RF24_PA_LOW); // Raise to RF24_PA_HIGH if using external 3.3V regulator
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(RoomTelemetryPacket));
  radio.setChannel(NRF_TELEMETRY_CHANNEL);
  radio.openWritingPipe(NRF_TELEMETRY_PIPE);
}

// ============================================================================
// Helper: Passive 2.4 GHz RF Spectrum Sweep (RX-only testRPD)
// ============================================================================
void runPassiveRfSweep(uint8_t &outCongestionPct, uint8_t &outPeakCh, uint8_t &outPeakHitPct) {
  radio.stopListening();
  radio.setAutoAck(false);

  uint32_t totalHits    = 0;
  uint32_t totalSamples = 0;
  uint8_t  bestCh       = 0;
  uint8_t  bestHits     = 0;

  for (uint8_t ch = 0; ch <= 79; ++ch) {
    radio.setChannel(ch);
    uint8_t chHits = 0;

    for (uint8_t s = 0; s < SPECTRUM_SAMPLES_PER_CH; ++s) {
      radio.startListening();
      delayMicroseconds(200);
      if (radio.testRPD()) {
        chHits++;
      }
      radio.stopListening();
      totalSamples++;
    }

    totalHits += chHits;
    if (chHits > bestHits) {
      bestHits = chHits;
      bestCh   = ch;
    }
  }

  outCongestionPct = (totalSamples > 0) ? static_cast<uint8_t>((totalHits * 100UL) / totalSamples) : 0;
  outPeakCh        = bestCh;
  outPeakHitPct    = static_cast<uint8_t>((bestHits * 100UL) / SPECTRUM_SAMPLES_PER_CH);
}

// ============================================================================
// Modul 8: Enter Duty-Cycled Deep Sleep (Battery-Saver Mode)
// ============================================================================
void enterTimedDeepSleep() {
  Serial.printf("[PWR] Battery-saver mode active -> Deep Sleep for %ds...\n", DEEP_SLEEP_INTERVAL_SEC);
  Serial.flush();

  digitalWrite(PIN_STATUS_LED, LOW);
  radio.powerDown();
  WiFi.mode(WIFI_OFF);

  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(DEEP_SLEEP_INTERVAL_SEC) * 1000000ULL);
  esp_deep_sleep_start();
}

// ============================================================================
// Modul 5: FreeRTOS Software Timer Callback
// ============================================================================
void onCycleTimerExpired(TimerHandle_t xTimer) {
  (void)xTimer;
  if (hWifiScanTask != nullptr) {
    xTaskNotifyGive(hWifiScanTask);
  }
}

// ============================================================================
// Task 1 (Core 0): Passive Wi-Fi Room RSSI Scanner
// ============================================================================
void wifiRoomScanTask(void *pvParameters) {
  (void)pvParameters;

  // Trigger an immediate first scan right after boot
  xTaskNotifyGive(xTaskGetCurrentTaskHandle());

  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false);
    vTaskDelay(pdMS_TO_TICKS(50));

    int n = WiFi.scanNetworks(false, true);
    WifiScanResult res = { -100, 0, 0, 0 };

    if (n > 0) {
      res.nearbyApCount = static_cast<uint8_t>(min(n, 255));
      String targetSsid(TARGET_WIFI_SSID);
      bool foundTarget = false;
      int8_t bestAnyRssi = -100;
      uint8_t bestAnyCh  = 0;

      for (int i = 0; i < n; ++i) {
        int8_t rssi = static_cast<int8_t>(WiFi.RSSI(i));
        uint8_t ch  = static_cast<uint8_t>(WiFi.channel(i));

        if (rssi > bestAnyRssi) {
          bestAnyRssi = rssi;
          bestAnyCh   = ch;
        }

        if (targetSsid.length() > 0 && WiFi.SSID(i) == targetSsid) {
          if (!foundTarget || rssi > res.rssiDbm) {
            res.rssiDbm = rssi;
            res.channel = ch;
            foundTarget = true;
          }
        }
      }

      // If no specific SSID is configured, report the strongest visible AP
      if (targetSsid.length() == 0) {
        res.rssiDbm = bestAnyRssi;
        res.channel = bestAnyCh;
      }

      res.qualityPct = rssiToQualityPct(res.rssiDbm);
    }

    WiFi.scanDelete();
    // Power off Wi-Fi radio immediately so it does not bias our own NRF24 sweep
    WiFi.mode(WIFI_OFF);

    // Hand off Wi-Fi scan result to Core 1 via FreeRTOS Queue (Modul 3)
    xQueueOverwrite(wifiResultQueue, &res);
    if (hRfTxTask != nullptr) {
      xTaskNotifyGive(hRfTxTask);
    }
  }
}

// ============================================================================
// Task 2 (Core 1): NRF24 Passive RF Sweep & Telemetry TX to Gateway
// ============================================================================
void rfAndTxTask(void *pvParameters) {
  (void)pvParameters;

  SPI.begin(PIN_NRF_SCK, PIN_NRF_MISO, PIN_NRF_MOSI, PIN_NRF_CSN);
  bool radioOk = radio.begin(&SPI);
  if (radioOk) {
    Serial.println("[NRF24] Remote room radio initialized!");
  } else {
    Serial.println("[NRF24] ERROR: Radio not detected! Check 3.3V power & SPI wiring.");
  }

  for (;;) {
    // Wait for Core 0 to finish Wi-Fi scan
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    WifiScanResult wifiRes = { -100, 0, 0, 0 };
    xQueueReceive(wifiResultQueue, &wifiRes, pdMS_TO_TICKS(100));

    uint8_t congestionPct = 0;
    uint8_t peakCh        = 0;
    uint8_t peakHitPct    = 0;

    if (radioOk) {
      runPassiveRfSweep(congestionPct, peakCh, peakHitPct);
    }

    RoomTelemetryPacket pkt = {};
    pkt.magic            = PACKET_MAGIC;
    pkt.roomId           = REMOTE_ROOM_ID;
    pkt.scanMode         = SCAN_MODE_FULL_24GHZ;
    pkt.wifiRssiDbm      = wifiRes.rssiDbm;
    pkt.wifiQualityPct   = wifiRes.qualityPct;
    pkt.wifiChannel      = wifiRes.channel;
    pkt.nearbyApCount    = wifiRes.nearbyApCount;
    pkt.rfCongestionPct  = congestionPct;
    pkt.peakChannel      = peakCh;
    pkt.peakHitPct       = peakHitPct;
    pkt.interferenceFlag = (congestionPct >= ALERT_THRESHOLD_PCT || peakHitPct >= 85) ? 1 : 0;
    pkt.sequenceNum      = ++rtcSequenceNum;
    pkt.uptimeSec        = millis() / 1000;
    pkt.freeHeapKb       = static_cast<uint16_t>(esp_get_free_heap_size() / 1024);
    pkt.checksum         = computePacketChecksum(pkt);

    bool sent = false;
    if (radioOk) {
      configureRadioForTx();
      // Retry up to 3 times spaced 120 ms apart in case Gateway was mid-sweep
      for (int attempt = 0; attempt < 3 && !sent; ++attempt) {
        sent = radio.write(&pkt, sizeof(pkt));
        if (!sent) {
          vTaskDelay(pdMS_TO_TICKS(120));
        }
      }
    }

    Serial.printf("[ROOM %u] Seq #%lu | WiFi: %d dBm (%u%%, APs:%u) | RF: %u%% (Peak Ch %u) | TX: %s\n",
                  pkt.roomId,
                  static_cast<unsigned long>(pkt.sequenceNum),
                  pkt.wifiRssiDbm,
                  pkt.wifiQualityPct,
                  pkt.nearbyApCount,
                  pkt.rfCongestionPct,
                  pkt.peakChannel,
                  sent ? "ACK OK" : "NO ACK");

    if (sent) {
      digitalWrite(PIN_STATUS_LED, HIGH);
      vTaskDelay(pdMS_TO_TICKS(100));
      digitalWrite(PIN_STATUS_LED, LOW);
    }

    // Check Power-Saver Switch: LOW = enter Deep Sleep after each transmission
    if (digitalRead(PIN_POWERSAVE_SWITCH) == LOW) {
      enterTimedDeepSleep();
    }
  }
}

// ============================================================================
// Setup & Loop
// ============================================================================
void setup() {
  Serial.begin(115200);
  vTaskDelay(pdMS_TO_TICKS(200));

  pinMode(PIN_POWERSAVE_SWITCH, INPUT_PULLUP);
  pinMode(PIN_STATUS_LED, OUTPUT);
  digitalWrite(PIN_STATUS_LED, LOW);

  Serial.println("\n====================================================");
  Serial.printf("  SpectrumGuard IoT - Remote Sensor Node (Room %u)\n", REMOTE_ROOM_ID);
  Serial.println("====================================================");

  // Single-item mailbox queue (xQueueOverwrite) passing Wi-Fi result Core 0 -> Core 1
  wifiResultQueue = xQueueCreate(1, sizeof(WifiScanResult));

  // Periodic Software Timer for Continuous Live Mode
  cycleTimer = xTimerCreate("CycleTimer", pdMS_TO_TICKS(CONTINUOUS_INTERVAL_MS), pdTRUE, nullptr, onCycleTimerExpired);

  // Dual-Core Pinned FreeRTOS Tasks
  xTaskCreatePinnedToCore(wifiRoomScanTask, "WifiRoomScan", 4096, nullptr, 2, &hWifiScanTask, 0);
  xTaskCreatePinnedToCore(rfAndTxTask,      "RfAndTx",      4096, nullptr, 3, &hRfTxTask,     1);

  xTimerStart(cycleTimer, 0);
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}
