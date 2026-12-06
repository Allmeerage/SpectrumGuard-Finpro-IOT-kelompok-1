#ifndef SPECTRUMGUARD_PROTOCOL_H
#define SPECTRUMGUARD_PROTOCOL_H

#include <stdint.h>

// Dedicated NRF24L01+ telemetry channel inside the legal 2.4 GHz ISM band
// Channel 76 = 2.476 GHz (above standard Wi-Fi channels 1-11, inside 2.400-2.4835 GHz)
static const uint8_t NRF_TELEMETRY_CHANNEL = 76;

// 5-byte NRF24L01+ pipe address shared between Gateway and Remote Room nodes
static const uint8_t NRF_TELEMETRY_PIPE[6] = "SG001";

// Magic header to validate packets and reject random RF noise
static const uint16_t PACKET_MAGIC = 0x5347; // "SG"

// Scan band modes
enum ScanBandMode : uint8_t {
  SCAN_MODE_FULL_24GHZ = 0, // Channels 0..79 (Full 2.4 GHz ISM band)
  SCAN_MODE_WIFI_ONLY  = 1, // Channels 0..72 (Wi-Fi 2.4 GHz channels 1-13)
  SCAN_MODE_BLE_ONLY   = 2  // BLE advertising & data channels (0..79, focused on 2, 26, 80)
};

// Compact 24-byte payload (NRF24L01+ max static payload is 32 bytes)
typedef struct __attribute__((packed)) {
  uint16_t magic;            // PACKET_MAGIC (0x5347)
  uint8_t  roomId;           // 1 = Gateway Room, 2 = Remote Room 2, etc.
  uint8_t  scanMode;         // ScanBandMode enum
  int8_t   wifiRssiDbm;      // Measured Wi-Fi RSSI in dBm (-100 if SSID not found)
  uint8_t  wifiQualityPct;   // 0..100% normalized Wi-Fi signal quality
  uint8_t  wifiChannel;      // Wi-Fi channel (1..13) of target SSID, 0 if unknown
  uint8_t  nearbyApCount;    // Number of visible 2.4 GHz APs in this room
  uint8_t  rfCongestionPct;  // 0..100% average 2.4 GHz channel occupancy (NRF24 testRPD)
  uint8_t  peakChannel;      // Busiest NRF24 channel (0..79)
  uint8_t  peakHitPct;       // 0..100% activity on the peak channel
  uint8_t  interferenceFlag; // 1 = congestion exceeds threshold (possible interference/jamming)
  uint32_t sequenceNum;      // Incrementing packet counter
  uint32_t uptimeSec;        // Node uptime in seconds
  uint16_t freeHeapKb;       // Free heap in KB (Memory Management telemetry)
  uint16_t checksum;         // Simple additive checksum over preceding bytes
} RoomTelemetryPacket;

static inline uint16_t computePacketChecksum(const RoomTelemetryPacket &pkt) {
  const uint8_t *raw = reinterpret_cast<const uint8_t *>(&pkt);
  uint16_t sum = 0;
  // Exclude the last 2 bytes (checksum field itself)
  for (size_t i = 0; i < sizeof(RoomTelemetryPacket) - sizeof(uint16_t); ++i) {
    sum = static_cast<uint16_t>(sum + raw[i]);
  }
  return sum;
}

static inline uint8_t rssiToQualityPct(int8_t rssiDbm) {
  if (rssiDbm <= -100) return 0;
  if (rssiDbm >= -50)  return 100;
  return static_cast<uint8_t>(2 * (rssiDbm + 100));
}

#endif // SPECTRUMGUARD_PROTOCOL_H
