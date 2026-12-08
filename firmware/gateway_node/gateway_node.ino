#include "config.h"

#define BLYNK_PRINT Serial
#include <Arduino.h>
#include <SPI.h>
#include <RF24.h>
#include <WiFi.h>
#include <WebServer.h>
#include <PubSubClient.h>
#include <BlynkSimpleEsp32.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "driver/rtc_io.h"
#include "esp_sleep.h"

#include "protocol.h"

// ============================================================================
// Hardware & Protocol Objects
// ============================================================================
RF24 radio(PIN_NRF_CE, PIN_NRF_CSN);
WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);
WebServer httpServer(80);

// BLE Handles
BLEServer *pBleServer = nullptr;
BLECharacteristic *pTelemetryChar = nullptr;
BLECharacteristic *pConfigChar = nullptr;
volatile bool bleClientConnected = false;

// ============================================================================
// FreeRTOS Handles (Modules 1, 2, 3, 4, 5)
// ============================================================================
TaskHandle_t hRfScannerTask = nullptr;
TaskHandle_t hNetworkTask   = nullptr;
TaskHandle_t hHardwareTask  = nullptr;

QueueHandle_t telemetryQueue = nullptr;     // Modul 3: Core 1 -> Core 0 queue
SemaphoreHandle_t configMutex = nullptr;    // Modul 4: Protects RuntimeConfig
SemaphoreHandle_t stateMutex  = nullptr;    // Modul 4: Protects RoomSnapshot

TimerHandle_t scanTriggerTimer = nullptr;   // Modul 5: Periodic RF scan trigger
TimerHandle_t publishTimer     = nullptr;   // Modul 5: Periodic cloud/BLE publish

// ============================================================================
// Shared State Structures (Protected by Mutexes)
// ============================================================================
struct RuntimeConfig {
  uint8_t scanMode;
  uint8_t alertThresholdPct;
  bool    remoteSleepRequested;
  bool    scanningPaused;
  bool    blynkSyncPending;
};

RuntimeConfig gConfig = {
  SCAN_MODE_FULL_24GHZ,
  DEFAULT_ALERT_THRESHOLD,
  false,
  false,
  false
};

struct RoomSnapshot {
  RoomTelemetryPacket room1;
  RoomTelemetryPacket room2;
  bool     room1Valid;
  bool     room2Valid;
  uint32_t room2LastSeenMs;
};

RoomSnapshot gState = {};

// ============================================================================
// Helper: Safe Config & State Accessors (Modul 4: Bounded Mutex Locks)
// ============================================================================
RuntimeConfig getConfigSnapshot() {
  RuntimeConfig copy = gConfig;
  if (configMutex && xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    copy = gConfig;
    xSemaphoreGive(configMutex);
  }
  return copy;
}

void setScanMode(uint8_t mode, bool syncToBlynk = true) {
  if (mode > SCAN_MODE_BLE_ONLY) mode = SCAN_MODE_FULL_24GHZ;
  if (configMutex && xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    gConfig.scanMode = mode;
    if (syncToBlynk) gConfig.blynkSyncPending = true;
    xSemaphoreGive(configMutex);
  }
  Serial.printf("[CFG] Scan mode set to %u\n", mode);
}
void setAlertThreshold(uint8_t thr, bool syncToBlynk = true) {
  if (thr < 10) thr = 10;
  if (thr > 90) thr = 90;
  if (configMutex && xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    gConfig.alertThresholdPct = thr;
    if (syncToBlynk) gConfig.blynkSyncPending = true;
    xSemaphoreGive(configMutex);
  }
  Serial.printf("[CFG] Alert threshold set to %u%%\n", thr);
}

void requestRemoteSleep() {
  if (configMutex && xSemaphoreTake(configMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    gConfig.remoteSleepRequested = true;
    xSemaphoreGive(configMutex);
  }
}

RoomSnapshot getStateSnapshot() {
  RoomSnapshot copy = {};
  if (stateMutex && xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    copy = gState;
    xSemaphoreGive(stateMutex);
  }
  return copy;
}

// ============================================================================
// Modul 8: Power Management (Deep Sleep with RTC GPIO EXT0 Wake-up)
// ============================================================================
void enterGatewayDeepSleep(bool enableTimerFallback) {
  Serial.println("\n[PWR] Entering Deep Sleep mode...");
  Serial.flush();

  // Turn off indicator outputs
  digitalWrite(PIN_LED_OK, LOW);
  digitalWrite(PIN_LED_ALERT, LOW);
  digitalWrite(PIN_BUZZER, LOW);

  // Power down NRF24L01+ radio
  radio.stopListening();
  radio.powerDown();

  // Stop Wi-Fi cleanly at driver level (avoid touching lwIP sockets from Core 1)
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  // Configure Deep Sleep wake-up sources so it never immediately self-wakes
  rtc_gpio_pullup_en(static_cast<gpio_num_t>(PIN_POWER_SWITCH));
  rtc_gpio_pulldown_dis(static_cast<gpio_num_t>(PIN_POWER_SWITCH));

  if (enableTimerFallback) {
    // Triggered remotely while switch is HIGH -> wake via timer (or flipping switch LOW)
    esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(REMOTE_SLEEP_WAKE_SEC) * 1000000ULL);
    esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_POWER_SWITCH), 0);
    Serial.printf("[PWR] Wake-up: Wait %ds or toggle switch\n", REMOTE_SLEEP_WAKE_SEC);
  } else {
    // Triggered by physical switch set to LOW -> wake when switch is flipped back to HIGH
    esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(PIN_POWER_SWITCH), 1);
    Serial.println("[PWR] Wake-up: Flip physical power switch to ACTIVE (HIGH)");
  }
  Serial.flush();

  esp_deep_sleep_start();
}

// ============================================================================
// Modul 6: BLE GATT Callbacks (Compatible with Arduino-ESP32 v2.x & v3.x)
// ============================================================================
class GatewayBleServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) override {
    bleClientConnected = true;
    Serial.println("[BLE] Client connected");
  }
  void onDisconnect(BLEServer *pServer) override {
    bleClientConnected = false;
    Serial.println("[BLE] Client disconnected -> restarting advertising");
    pServer->getAdvertising()->start();
  }
};

class GatewayBleConfigCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *pCharacteristic) override {
    auto rawVal = pCharacteristic->getValue();
    String cmd(rawVal.c_str());
    cmd.trim();
    cmd.toUpperCase();
    Serial.printf("[BLE] Command received: %s\n", cmd.c_str());

    if (cmd.startsWith("MODE:")) {
      setScanMode(static_cast<uint8_t>(cmd.substring(5).toInt()));
    } else if (cmd.startsWith("THR:")) {
      setAlertThreshold(static_cast<uint8_t>(cmd.substring(4).toInt()));
    } else if (cmd == "SLEEP") {
      requestRemoteSleep();
    }
  }
};

void initBLE() {
  BLEDevice::init(BLE_DEVICE_NAME);
  pBleServer = BLEDevice::createServer();
  pBleServer->setCallbacks(new GatewayBleServerCallbacks());

  BLEService *pService = pBleServer->createService(BLE_SERVICE_UUID);

  pTelemetryChar = pService->createCharacteristic(
    BLE_CHAR_TELEMETRY_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  pTelemetryChar->addDescriptor(new BLE2902());
  pTelemetryChar->setValue("SpectrumGuard booting...");

  pConfigChar = pService->createCharacteristic(
    BLE_CHAR_CONFIG_UUID,
    BLECharacteristic::PROPERTY_WRITE
  );
  pConfigChar->setCallbacks(new GatewayBleConfigCallbacks());

  pService->start();
  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(BLE_SERVICE_UUID);
  pAdvertising->setScanResponse(true);
  pAdvertising->start();
  Serial.println("[BLE] GATT server started (" BLE_DEVICE_NAME ")");
}

// ============================================================================
// Modul 9: Blynk Virtual Pin Handlers
// ============================================================================
BLYNK_WRITE(VPIN_SCAN_MODE) {
  setScanMode(static_cast<uint8_t>(param.asInt()), false);
}
BLYNK_WRITE(VPIN_ALERT_THRESHOLD) {
  setAlertThreshold(static_cast<uint8_t>(param.asInt()), false);
}

BLYNK_WRITE(VPIN_REMOTE_SLEEP) {
  if (param.asInt() == 1) {
    Serial.println("[BLYNK] Remote Deep Sleep triggered via V9");
    Blynk.virtualWrite(VPIN_REMOTE_SLEEP, 0);
    requestRemoteSleep();
  }
}

// ============================================================================
// Modul 7: MQTT Callback & Local HTTP Endpoints
// ============================================================================
void mqttCallback(char *topic, byte *payload, unsigned int length) {
  String msg;
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; ++i) {
    msg += static_cast<char>(payload[i]);
  }
  msg.trim();
  msg.toUpperCase();
  Serial.printf("[MQTT] Rx [%s]: %s\n", topic, msg.c_str());

  if (msg.startsWith("MODE:")) {
    setScanMode(static_cast<uint8_t>(msg.substring(5).toInt()));
  } else if (msg.startsWith("THR:")) {
    setAlertThreshold(static_cast<uint8_t>(msg.substring(4).toInt()));
  } else if (msg == "SLEEP") {
    requestRemoteSleep();
  }
}

String buildJsonTelemetry(const RoomSnapshot &snap, const RuntimeConfig &cfg) {
  bool r2Online = snap.room2Valid && ((millis() - snap.room2LastSeenMs) < REMOTE_OFFLINE_TIMEOUT_MS);
  String json = "{";
  json += "\"scanMode\":" + String(cfg.scanMode) + ",";
  json += "\"thresholdPct\":" + String(cfg.alertThresholdPct) + ",";
  json += "\"freeHeapKb\":" + String(esp_get_free_heap_size() / 1024) + ",";
  json += "\"room1\":{";
  json += "\"rssiDbm\":" + String(snap.room1.wifiRssiDbm) + ",";
  json += "\"wifiQualityPct\":" + String(snap.room1.wifiQualityPct) + ",";
  json += "\"rfCongestionPct\":" + String(snap.room1.rfCongestionPct) + ",";
  json += "\"peakChannel\":" + String(snap.room1.peakChannel) + ",";
  json += "\"interference\":" + String(snap.room1.interferenceFlag ? "true" : "false");
  json += "},\"room2\":{";
  json += "\"online\":" + String(r2Online ? "true" : "false") + ",";
  json += "\"rssiDbm\":" + String(r2Online ? snap.room2.wifiRssiDbm : -100) + ",";
  json += "\"wifiQualityPct\":" + String(r2Online ? snap.room2.wifiQualityPct : 0) + ",";
  json += "\"rfCongestionPct\":" + String(r2Online ? snap.room2.rfCongestionPct : 0) + ",";
  json += "\"peakChannel\":" + String(r2Online ? snap.room2.peakChannel : 0) + ",";
  json += "\"interference\":" + String((r2Online && snap.room2.interferenceFlag) ? "true" : "false");
  json += "}}";
  return json;
}

void initHttpServer() {
  httpServer.on("/status", HTTP_GET, []() {
    RoomSnapshot snap = getStateSnapshot();
    RuntimeConfig cfg = getConfigSnapshot();
    httpServer.send(200, "application/json", buildJsonTelemetry(snap, cfg));
  });

  httpServer.on("/", HTTP_GET, []() {
    RoomSnapshot snap = getStateSnapshot();
    RuntimeConfig cfg = getConfigSnapshot();
    bool r2Online = snap.room2Valid && ((millis() - snap.room2LastSeenMs) < REMOTE_OFFLINE_TIMEOUT_MS);

    String html = "<!DOCTYPE html><html><head><meta http-equiv='refresh' content='5'>"
                  "<title>SpectrumGuard IoT</title>"
                  "<style>body{font-family:sans-serif;max-width:640px;margin:2rem auto;background:#0f172a;color:#e2e8f0;}"
                  ".card{background:#1e293b;padding:1rem;border-radius:10px;margin-bottom:1rem;}"
                  ".alert{color:#f87171;font-weight:bold;}.ok{color:#4ade80;font-weight:bold;}</style></head><body>"
                  "<h2>SpectrumGuard IoT - Multi-Room Monitor</h2>";
    html += "<div class='card'><h3>Room 1 (Gateway)</h3>"
            "<p>Wi-Fi RSSI: <b>" + String(snap.room1.wifiRssiDbm) + " dBm</b> (" + String(snap.room1.wifiQualityPct) + "%)</p>"
            "<p>2.4 GHz Congestion: <b>" + String(snap.room1.rfCongestionPct) + "%</b> (Peak Ch " + String(snap.room1.peakChannel) + ")</p>"
            "<p>Status: <span class='" + String(snap.room1.interferenceFlag ? "alert'>INTERFERENCE" : "ok'>NORMAL") + "</span></p></div>";
    html += "<div class='card'><h3>Room 2 (Remote Sensor) - " + String(r2Online ? "ONLINE" : "OFFLINE") + "</h3>";
    if (r2Online) {
      html += "<p>Wi-Fi RSSI: <b>" + String(snap.room2.wifiRssiDbm) + " dBm</b> (" + String(snap.room2.wifiQualityPct) + "%)</p>"
              "<p>2.4 GHz Congestion: <b>" + String(snap.room2.rfCongestionPct) + "%</b> (Peak Ch " + String(snap.room2.peakChannel) + ")</p>"
              "<p>Status: <span class='" + String(snap.room2.interferenceFlag ? "alert'>INTERFERENCE" : "ok'>NORMAL") + "</span></p>";
    } else {
      html += "<p>Waiting for NRF24L01+ telemetry packet on Ch " + String(NRF_TELEMETRY_CHANNEL) + "...</p>";
    }
    html += "</div><p>Scan Mode: " + String(cfg.scanMode) + " | Threshold: " + String(cfg.alertThresholdPct) +
            "% | Free Heap: " + String(esp_get_free_heap_size() / 1024) + " KB | <a href='/status' style='color:#38bdf8'>JSON API</a></p></body></html>";
    httpServer.send(200, "text/html", html);
  });

  httpServer.begin();
  Serial.println("[HTTP] Local server started on port 80 (/ and /status)");
}

// ============================================================================
// NRF24L01+ Radio Helpers (Passive Spectrum Scan + Telemetry RX Mode)
// ============================================================================
void configureRadioForTelemetryRx() {
  radio.stopListening();
  radio.flush_rx();
  radio.flush_tx();
  radio.setAutoAck(true);
  radio.setDataRate(RF24_1MBPS);
  radio.setPALevel(RF24_PA_LOW);
  radio.setCRCLength(RF24_CRC_16);
  radio.setPayloadSize(sizeof(RoomTelemetryPacket));
  radio.setChannel(NRF_TELEMETRY_CHANNEL);
  radio.openReadingPipe(1, NRF_TELEMETRY_PIPE);
  radio.startListening();
}

RoomTelemetryPacket performPassiveSpectrumScan(const RuntimeConfig &cfg, uint32_t seq) {
  RoomTelemetryPacket pkt = {};
  pkt.magic       = PACKET_MAGIC;
  pkt.roomId      = GATEWAY_ROOM_ID;
  pkt.scanMode    = cfg.scanMode;
  pkt.sequenceNum = seq;
  pkt.uptimeSec   = millis() / 1000;
  pkt.freeHeapKb  = static_cast<uint16_t>(esp_get_free_heap_size() / 1024);

  // Measure Room 1 Wi-Fi RSSI from ESP32's built-in Wi-Fi radio
  if (WiFi.status() == WL_CONNECTED) {
    pkt.wifiRssiDbm    = static_cast<int8_t>(WiFi.RSSI());
    pkt.wifiQualityPct = rssiToQualityPct(pkt.wifiRssiDbm);
    pkt.wifiChannel    = static_cast<uint8_t>(WiFi.channel());
  } else {
    pkt.wifiRssiDbm    = -100;
    pkt.wifiQualityPct = 0;
    pkt.wifiChannel    = 0;
  }

  // Determine channel range for passive RX sweep (strictly legal RX-only testRPD)
  uint8_t startCh = 0;
  uint8_t endCh   = 79;
  uint8_t stepCh  = 1;

  if (cfg.scanMode == SCAN_MODE_WIFI_ONLY) {
    startCh = 0;
    endCh   = 72; // 2400..2472 MHz (Wi-Fi Ch 1..13)
  } else if (cfg.scanMode == SCAN_MODE_BLE_ONLY) {
    startCh = 2;
    endCh   = 80;
    stepCh  = 2;  // BLE 2 MHz channel spacing
  }

  radio.stopListening();
  radio.setAutoAck(false);

  uint32_t totalHits    = 0;
  uint32_t totalSamples = 0;
  uint8_t  bestCh       = startCh;
  uint8_t  bestChHits   = 0;

  for (uint8_t ch = startCh; ch <= endCh; ch += stepCh) {
    radio.setChannel(ch);
    uint8_t chHits = 0;

    for (uint8_t s = 0; s < SPECTRUM_SAMPLES_PER_CH; ++s) {
      radio.startListening();
      delayMicroseconds(200); // PLL settle + RPD integration window
      if (radio.testRPD()) {
        chHits++;
      }
      radio.stopListening();
      totalSamples++;
    }

    totalHits += chHits;
    if (chHits > bestChHits) {
      bestChHits = chHits;
      bestCh     = ch;
    }
  }

  pkt.rfCongestionPct  = (totalSamples > 0) ? static_cast<uint8_t>((totalHits * 100UL) / totalSamples) : 0;
  pkt.peakChannel      = bestCh;
  pkt.peakHitPct       = static_cast<uint8_t>((bestChHits * 100UL) / SPECTRUM_SAMPLES_PER_CH);
  pkt.interferenceFlag = (pkt.rfCongestionPct >= cfg.alertThresholdPct || pkt.peakHitPct >= 85) ? 1 : 0;
  pkt.checksum         = computePacketChecksum(pkt);

  // Immediately restore RX listening mode for Room 2 packets
  configureRadioForTelemetryRx();
  return pkt;
}

// ============================================================================
// Modul 5: FreeRTOS Software Timer Callbacks
// ============================================================================
void onScanTimerExpired(TimerHandle_t xTimer) {
  (void)xTimer;
  if (hRfScannerTask != nullptr) {
    xTaskNotifyGive(hRfScannerTask);
  }
}

void onPublishTimerExpired(TimerHandle_t xTimer) {
  (void)xTimer;
  if (hNetworkTask != nullptr) {
    xTaskNotifyGive(hNetworkTask);
  }
}

// ============================================================================
// Task 1 (Core 1): RF Scanner & Room 2 NRF24 Telemetry Receiver
// ============================================================================
void rfScannerTask(void *pvParameters) {
  (void)pvParameters;
  uint32_t localSeq = 0;

  // Initialize SPI & NRF24L01+ on Core 1
  SPI.begin(PIN_NRF_SCK, PIN_NRF_MISO, PIN_NRF_MOSI, PIN_NRF_CSN);
  bool radioOk = radio.begin(&SPI);
  if (radioOk) {
    Serial.println("[NRF24] Gateway radio initialized successfully!");
    configureRadioForTelemetryRx();
  } else {
    Serial.println("[NRF24] WARNING: Radio not detected! Check 3.3V power & SPI wiring.");
  }

  for (;;) {
    // 1. Continuously check for incoming Room 2 packets while waiting for scan timer
    if (radioOk && radio.available()) {
      RoomTelemetryPacket rxPkt = {};
      radio.read(&rxPkt, sizeof(rxPkt));

      if (rxPkt.magic == PACKET_MAGIC && rxPkt.checksum == computePacketChecksum(rxPkt)) {
        // Send validated Room 2 telemetry to Core 0 via FreeRTOS Queue (Modul 3)
        xQueueSend(telemetryQueue, &rxPkt, pdMS_TO_TICKS(50));
        Serial.printf("[NRF24] Rx Room %u | WiFi: %d dBm | RF: %u%% (Peak Ch %u)\n",
                      rxPkt.roomId, rxPkt.wifiRssiDbm, rxPkt.rfCongestionPct, rxPkt.peakChannel);
      }
    }

    // 2. Check if the Software Timer triggered a Room 1 passive sweep (non-blocking)
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50)) > 0) {
      RuntimeConfig cfg = getConfigSnapshot();
      if (radioOk && !cfg.scanningPaused) {
        RoomTelemetryPacket r1Pkt = performPassiveSpectrumScan(cfg, ++localSeq);
        xQueueSend(telemetryQueue, &r1Pkt, pdMS_TO_TICKS(50));
      } else if (!radioOk) {
        // Fallback: still report Room 1 Wi-Fi RSSI even if NRF24 isn't wired yet
        RoomTelemetryPacket r1Pkt = {};
        r1Pkt.magic          = PACKET_MAGIC;
        r1Pkt.roomId         = GATEWAY_ROOM_ID;
        r1Pkt.scanMode       = cfg.scanMode;
        r1Pkt.wifiRssiDbm    = (WiFi.status() == WL_CONNECTED) ? static_cast<int8_t>(WiFi.RSSI()) : -100;
        r1Pkt.wifiQualityPct = rssiToQualityPct(r1Pkt.wifiRssiDbm);
        r1Pkt.sequenceNum    = ++localSeq;
        r1Pkt.uptimeSec      = millis() / 1000;
        r1Pkt.freeHeapKb     = static_cast<uint16_t>(esp_get_free_heap_size() / 1024);
        r1Pkt.checksum       = computePacketChecksum(r1Pkt);
        xQueueSend(telemetryQueue, &r1Pkt, pdMS_TO_TICKS(50));
      }
    }
  }
}

// ============================================================================
// Task 2 (Core 0): Network, Blynk, MQTT, HTTP & BLE Telemetry Publisher
// ============================================================================
void networkBlynkTask(void *pvParameters) {
  (void)pvParameters;

  // Connect to Wi-Fi (non-blocking loop)
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("[WIFI] Connecting to %s", WIFI_SSID);
  uint32_t startMs = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - startMs) < 12000) {
    vTaskDelay(pdMS_TO_TICKS(300));
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WIFI] Connected! IP: %s | RSSI: %d dBm\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else {
    Serial.println("\n[WIFI] Initial connect timed out; will keep retrying in background.");
  }

  // Configure Blynk (non-blocking), MQTT, HTTP, and BLE
  Blynk.config(BLYNK_AUTH_TOKEN);
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  initHttpServer();
  initBLE();

  uint32_t lastReconnectAttemptMs = 0;

  for (;;) {
    // 1. Drain incoming telemetry packets from FreeRTOS Queue (Modul 3)
    RoomTelemetryPacket pkt = {};
    while (xQueueReceive(telemetryQueue, &pkt, 0) == pdTRUE) {
      if (stateMutex && xSemaphoreTake(stateMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (pkt.roomId == GATEWAY_ROOM_ID) {
          gState.room1      = pkt;
          gState.room1Valid = true;
        } else {
          gState.room2           = pkt;
          gState.room2Valid      = true;
          gState.room2LastSeenMs = millis();
        }
        xSemaphoreGive(stateMutex);
      }
    }

    // 2. Service Wi-Fi, Blynk, MQTT, and HTTP server
    if (WiFi.status() == WL_CONNECTED) {
      httpServer.handleClient();
      if (Blynk.connected()) {
        Blynk.run();

        // Safely sync local button / BLE / MQTT config changes to Blynk from Core 0
        bool needSync = false;
        uint8_t syncMode = 0;
        uint8_t syncThr  = DEFAULT_ALERT_THRESHOLD;
        if (configMutex && xSemaphoreTake(configMutex, pdMS_TO_TICKS(20)) == pdTRUE) {
          if (gConfig.blynkSyncPending) {
            needSync = true;
            syncMode = gConfig.scanMode;
            syncThr  = gConfig.alertThresholdPct;
            gConfig.blynkSyncPending = false;
          }
          xSemaphoreGive(configMutex);
        }
        if (needSync) {
          Blynk.virtualWrite(VPIN_SCAN_MODE, syncMode);
          Blynk.virtualWrite(VPIN_ALERT_THRESHOLD, syncThr);
        }
      }
      if (mqttClient.connected()) {
        mqttClient.loop();
      }

      if ((millis() - lastReconnectAttemptMs) > 10000) {
        lastReconnectAttemptMs = millis();
        if (!Blynk.connected()) {
          Blynk.connect(1500);
        }
        if (!mqttClient.connected()) {
          if (mqttClient.connect(MQTT_CLIENT_ID)) {
            mqttClient.subscribe(MQTT_TOPIC_SUB);
            Serial.println("[MQTT] Connected & subscribed to " MQTT_TOPIC_SUB);
          }
        }
      }
    }

    // 3. Publish periodic updates when Software Timer fires (Modul 5)
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20)) > 0) {
      RoomSnapshot snap = getStateSnapshot();
      RuntimeConfig cfg = getConfigSnapshot();
      bool r2Online = snap.room2Valid && ((millis() - snap.room2LastSeenMs) < REMOTE_OFFLINE_TIMEOUT_MS);
      bool anyAlert = (snap.room1Valid && snap.room1.interferenceFlag) ||
                      (r2Online && snap.room2.interferenceFlag);

      // Determine overall busiest channel across both rooms
      uint8_t peakCh = snap.room1.peakChannel;
      if (r2Online && snap.room2.rfCongestionPct > snap.room1.rfCongestionPct) {
        peakCh = snap.room2.peakChannel;
      }

      // Push to Blynk (Modul 9)
      if (Blynk.connected()) {
        Blynk.virtualWrite(VPIN_R1_WIFI_RSSI,     snap.room1.wifiRssiDbm);
        Blynk.virtualWrite(VPIN_R1_RF_CONGESTION, snap.room1.rfCongestionPct);
        Blynk.virtualWrite(VPIN_R2_WIFI_RSSI,     r2Online ? snap.room2.wifiRssiDbm : -100);
        Blynk.virtualWrite(VPIN_R2_RF_CONGESTION, r2Online ? snap.room2.rfCongestionPct : 0);
        Blynk.virtualWrite(VPIN_PEAK_CHANNEL,     peakCh);
        Blynk.virtualWrite(VPIN_ALERT_STATUS,     anyAlert ? "INTERFERENCE DETECTED!" : "NORMAL");

        String diag = String(r2Online ? "R2:ON" : "R2:OFF") +
                      " | Heap:" + String(esp_get_free_heap_size() / 1024) + "KB";
        Blynk.virtualWrite(VPIN_SYSTEM_DIAG, diag);
      }

      // Publish to MQTT (Modul 7)
      if (mqttClient.connected()) {
        String json = buildJsonTelemetry(snap, cfg);
        mqttClient.publish(MQTT_TOPIC_PUB, json.c_str());
      }

      // Notify connected BLE client (Modul 6)
      if (pTelemetryChar != nullptr) {
        char bleBuf[96];
        snprintf(bleBuf, sizeof(bleBuf), "R1:%ddBm RF:%u%% | R2:%s RF:%u%% | %s",
                 snap.room1.wifiRssiDbm,
                 snap.room1.rfCongestionPct,
                 r2Online ? (String(snap.room2.wifiRssiDbm) + "dBm").c_str() : "OFF",
                 r2Online ? snap.room2.rfCongestionPct : 0,
                 anyAlert ? "ALERT" : "OK");
        pTelemetryChar->setValue(reinterpret_cast<uint8_t *>(bleBuf), strlen(bleBuf));
        if (bleClientConnected) {
          pTelemetryChar->notify();
        }
      }

      // Memory Management & Task Stack diagnostics (Modul 3)
      Serial.printf("[MEM] Free Heap: %u KB | Min Free Heap: %u KB | NetStack HWM: %u B\n",
                    esp_get_free_heap_size() / 1024,
                    esp_get_minimum_free_heap_size() / 1024,
                    uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ============================================================================
// Task 3 (Core 1): Physical Switch, Mode Button, LEDs & Buzzer (Modul 2 & 8)
// ============================================================================
void alertHardwareTask(void *pvParameters) {
  (void)pvParameters;

  pinMode(PIN_POWER_SWITCH, INPUT_PULLUP);
  pinMode(PIN_MODE_BUTTON,  INPUT_PULLUP);
  pinMode(PIN_LED_OK,       OUTPUT);
  pinMode(PIN_LED_ALERT,    OUTPUT);
  pinMode(PIN_BUZZER,       OUTPUT);

  int lastModeBtnState = HIGH;
  uint32_t lastDebounceMs = 0;

  for (;;) {
    RuntimeConfig cfg = getConfigSnapshot();
    RoomSnapshot snap = getStateSnapshot();

    // 1. Check physical standby toggle switch (LOW = Standby -> Deep Sleep)
    if (ENABLE_SWITCH_SLEEP && digitalRead(PIN_POWER_SWITCH) == LOW) {
      vTaskDelay(pdMS_TO_TICKS(150)); // Debounce switch
      if (digitalRead(PIN_POWER_SWITCH) == LOW) {
        if (hRfScannerTask) vTaskSuspend(hRfScannerTask);
        enterGatewayDeepSleep(false);
      }
    }

    // 2. Check remote sleep trigger from Blynk / BLE / MQTT
    if (cfg.remoteSleepRequested) {
      if (hRfScannerTask) vTaskSuspend(hRfScannerTask);
      enterGatewayDeepSleep(true);
    }

    // 3. Optional local push button to cycle scan band (Full -> Wi-Fi -> BLE)
    int modeBtnState = digitalRead(PIN_MODE_BUTTON);
    if (modeBtnState == LOW && lastModeBtnState == HIGH && (millis() - lastDebounceMs) > 250) {
      lastDebounceMs = millis();
      uint8_t nextMode = (cfg.scanMode + 1) % 3;
      setScanMode(nextMode, true);
    }
    lastModeBtnState = modeBtnState;
    
    // 4. Drive status LEDs & buzzer based on live interference state
    bool r2Online = snap.room2Valid && ((millis() - snap.room2LastSeenMs) < REMOTE_OFFLINE_TIMEOUT_MS);
    bool anyAlert = (snap.room1Valid && snap.room1.interferenceFlag) ||
                    (r2Online && snap.room2.interferenceFlag);

    if (anyAlert) {
      digitalWrite(PIN_LED_OK, LOW);
      digitalWrite(PIN_LED_ALERT, HIGH);
      // Short beep pulse to avoid continuous noise
      digitalWrite(PIN_BUZZER, HIGH);
      vTaskDelay(pdMS_TO_TICKS(100));
      digitalWrite(PIN_BUZZER, LOW);
      vTaskDelay(pdMS_TO_TICKS(400));
    } else {
      digitalWrite(PIN_LED_OK, HIGH);
      digitalWrite(PIN_LED_ALERT, LOW);
      digitalWrite(PIN_BUZZER, LOW);
      vTaskDelay(pdMS_TO_TICKS(150));
    }
  }
}

// ============================================================================
// Setup & Loop
// ============================================================================
void setup() {
  Serial.begin(115200);
  vTaskDelay(pdMS_TO_TICKS(300));

  Serial.println("\n====================================================");
  Serial.println("  SpectrumGuard IoT - Gateway Node (Room 1) Booting");
  Serial.println("====================================================");

  // Report Deep Sleep wake-up cause (Modul 8)
  esp_sleep_wakeup_cause_t wakeupReason = esp_sleep_get_wakeup_cause();
  if (wakeupReason == ESP_SLEEP_WAKEUP_EXT0) {
    Serial.println("[PWR] Woke up from Deep Sleep via Power Switch (EXT0)");
  } else if (wakeupReason == ESP_SLEEP_WAKEUP_TIMER) {
    Serial.println("[PWR] Woke up from Deep Sleep via Timer");
  }

  // Create FreeRTOS Queue & Mutexes (Modules 3 & 4)
  telemetryQueue = xQueueCreate(10, sizeof(RoomTelemetryPacket));
  configMutex    = xSemaphoreCreateMutex();
  stateMutex     = xSemaphoreCreateMutex();

  // Create FreeRTOS Software Timers (Modul 5)
  scanTriggerTimer = xTimerCreate("ScanTimer", pdMS_TO_TICKS(SCAN_INTERVAL_MS), pdTRUE, nullptr, onScanTimerExpired);
  publishTimer     = xTimerCreate("PubTimer",  pdMS_TO_TICKS(PUBLISH_INTERVAL_MS), pdTRUE, nullptr, onPublishTimerExpired);

  // Spawn Dual-Core Pinned FreeRTOS Tasks (Modules 1 & 2)
  xTaskCreatePinnedToCore(
    networkBlynkTask,
    "NetworkBlynk",
    8192,            // Larger stack for Wi-Fi + Blynk + MQTT + HTTP + BLE
    nullptr,
    2,               // Medium priority
    &hNetworkTask,
    0                // Core 0 (Protocol CPU)
  );

  xTaskCreatePinnedToCore(
    rfScannerTask,
    "RfScanner",
    4096,
    nullptr,
    3,               // Higher priority for crisp RF packet RX & scan timing
    &hRfScannerTask,
    1                // Core 1 (Application CPU)
  );

  xTaskCreatePinnedToCore(
    alertHardwareTask,
    "HardwareIO",
    2048,
    nullptr,
    1,               // Lower priority for switch & LEDs
    &hHardwareTask,
    1                // Core 1
  );

  // Start Software Timers
  xTimerStart(scanTriggerTimer, 0);
  xTimerStart(publishTimer, 0);
}

void loop() {
  // Everything runs in FreeRTOS tasks; yield idle loop cleanly
  vTaskDelay(pdMS_TO_TICKS(1000));
}
