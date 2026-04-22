# Nextion ESP32 Uploader Suite

A comprehensive, dual-mode toolset designed to flash `.tft` firmware files to Nextion displays using an ESP32 microcontroller as an intermediary. 

This suite provides two distinct methods for updating your Nextion display: a robust **Over-The-Air (Wi-Fi) TCP system** supported by a custom C# Windows desktop application, and a **High-Speed USB Bridge** for direct wired updates.

## 🚀 Key Features

* **Custom C# Desktop App:** A non-blocking, asynchronous Windows Forms application to manage IP discovery, device configuration, and parallel Wi-Fi firmware uploads.
* **Dual Firmware Options:** Choose between Wi-Fi TCP Server firmware or No-Wi-Fi USB Bridge firmware for the ESP32.
* **Hardware Flow Control:** Implements Nextion's official 4KB chunking and `0x05` ACK hardware verification for zero-packet-loss transfers.
* **Blind Sync Recovery:** Automated routines in the ESP32 firmware to recover Nextion displays that are stuck at unknown baud rates from previously failed uploads.
* **Expanded USB RX Buffers:** The USB Bridge firmware utilizes an 8KB RX buffer to prevent PC data overflow during high-speed wired transfers.

## 📁 Repository Structure

```text
Nextion-ESP32-Uploader/
├── PC_Application/
│   └── NextionOTA/               # C# Visual Studio Solution for Wi-Fi Uploads
├── ESP32_Firmware/
│   ├── WiFi_TCP_Loader/          # Firmware for OTA (Wi-Fi) updates
│   └── USB_Bridge_Loader/        # Firmware for direct USB-to-UART bridging
└── README.md