# SpectrumGuard IoT — Multi-Room 2.4 GHz RF Spectrum & Wi-Fi Strength Monitor

A passive, multi-room **2.4 GHz RF Congestion / Interference Detector & Wi-Fi Signal Strength Monitor** built with **ESP32**, **NRF24L01+**, **FreeRTOS**, **BLE**, **MQTT/HTTP**, and **Blynk 2.0**. Both nodes have their NRF24L01+ radios in **passive receive mode** (`testRPD()`) to detect congested 2.4 GHz channels or potential interference, while the ESP32's built-in Wi-Fi radio measures exact **Wi-Fi RSSI (dBm)** in each room. 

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
