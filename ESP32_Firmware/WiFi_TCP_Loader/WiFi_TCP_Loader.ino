/******************************************************************************
 * @file      NextionOTA.ino
 * @brief     NEXTION WI-FI PRODUCTION LOADER - V27.0 (STANDARD ESP32 VERSION)
 * @author    [Your Name/Company]
 * * @note      HARDWARE CONFIGURATION:
 * 1. Board: ESP32 Dev Module (WROOM)
 * 2. UART Pins: RX=17, TX=16 (Hardware Serial2)
 * - Nextion Yellow (TX) -> ESP32 Pin 17 (RX)
 * - Nextion Blue   (RX) -> ESP32 Pin 16 (TX)
 * - WROVER Warning: Pins 16/17 are reserved for PSRAM on WROVER. 
 * Switch to pins 4 and 5 if using a WROVER module.
 * 3. Status LED: Pin 2 (Onboard Blue LED)
 * * @details   KEY FEATURES:
 * - Asynchronous TCP Server for .tft file reception.
 * - "Blind Sync" to recover Nextion from undefined baud rates.
 * - Explicit flow control (4KB chunking + ACK verification).
 ******************************************************************************/

#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiServer.h>
#include <HardwareSerial.h>
#include <esp_wifi.h> 
#include <Preferences.h> 

// === PIN CONFIGURATION ===
const uint8_t nexRX_pin = 17; 
const uint8_t nexTX_pin = 16; 
const uint8_t powerLed  = 2;  

// === SYSTEM CONSTANTS ===
const long TARGET_BAUD = 115200; 
const int NEXTION_CHUNK_SIZE = 4096; 
const int ACK_TIMEOUT_MS = 15000; 
const int WIFI_PORT = 23;

WiFiServer server(WIFI_PORT);
WiFiClient client;
HardwareSerial& NextionSerial = Serial2; 
Preferences preferences; 

bool isWifiConnected = false;

/**
 * @brief Defines the operational states for the OTA process.
 */
enum UploadState { 
  NOT_UPLOADING, 
  WAITING_FOR_WHMI_COMMAND, 
  WAITING_FOR_0x05_READY_BYTE, 
  RECEIVING_DATA, 
  FINISHING_UPLOAD 
};

UploadState currentState = NOT_UPLOADING;

// === GLOBAL VARIABLES ===
long fileSizeFromWhmi = 0;
long totalBytesToNextion = 0;
unsigned long lastDataTime = 0;
uint8_t receiveBuffer[NEXTION_CHUNK_SIZE]; 
int bufferIndex = 0;

/**
 * @brief  Forces synchronization of the Nextion baud rate.
 * @note   Attempts communication at both 921600 and 115200 baud to ensure
 * the Nextion display is reset to the target 115200 baud rate.
 */
void syncNextionBaudRate() {
  Serial.println("[SYNC] Scanning and syncing Nextion baud rate...");
  
  long speeds[] = {921600, 115200}; 
  
  for(int i=0; i<2; i++) {
    long speed = speeds[i];
    NextionSerial.updateBaudRate(speed);
    delay(50);
    
    // Transmit standard command to force 115200 baud
    NextionSerial.print("bauds=115200");
    NextionSerial.write(0xFF); NextionSerial.write(0xFF); NextionSerial.write(0xFF);
    NextionSerial.flush(); 
    delay(50); 
  }
  
  // Revert ESP32 UART to standard speed and clear buffer
  NextionSerial.updateBaudRate(TARGET_BAUD);
  while(NextionSerial.available()) NextionSerial.read(); 
  
  Serial.println("[SYNC] Synchronization complete.");
}

/**
 * @brief  Transmits the buffered chunk to the Nextion display and awaits an ACK.
 * @note   Halts the upload process if the 0x05 ACK byte is not received within ACK_TIMEOUT_MS.
 */
void transferChunkAndAwaitACK() {
  if (bufferIndex > 0) {
    NextionSerial.write(receiveBuffer, bufferIndex);
    totalBytesToNextion += bufferIndex;
    
    unsigned long startTime = millis();
    bool ackReceived = false;
    
    // Block and wait for hardware ACK
    while (millis() - startTime < ACK_TIMEOUT_MS) {
      if (NextionSerial.available()) {
        if (NextionSerial.read() == 0x05) {
          ackReceived = true;
          break; 
        }
      }
      yield(); 
    }
    
    if (!ackReceived) {
      Serial.println("[ERROR] ACK not received. Aborting.");
      if (client) client.print("UPLOAD_ERROR: NO_ACK\n"); 
      resetUploadState();
      return;
    }
    bufferIndex = 0; // Flush logical buffer
  }
}

/**
 * @brief  Aborts the current operation and resets the state machine.
 * @note   Includes a safety fallback to ensure the Nextion display does not remain stuck at a high baud rate.
 */
void resetUploadState() {
  if (client) client.stop();
  
  // Transmit fallback command
  NextionSerial.print("bauds=115200");
  NextionSerial.write(0xFF); NextionSerial.write(0xFF); NextionSerial.write(0xFF);
  NextionSerial.flush();
  delay(50);

  // Restore baseline UART settings
  NextionSerial.updateBaudRate(TARGET_BAUD); 
  while(NextionSerial.available()) NextionSerial.read();
  
  currentState = NOT_UPLOADING;
  bufferIndex = 0;
  totalBytesToNextion = 0;
  fileSizeFromWhmi = 0;
  Serial.println("[RESET] System reverted to 115200 baud.");
}

void setup() {
  // 1. Initialize Status Indicators
  pinMode(powerLed, OUTPUT);
  digitalWrite(powerLed, LOW); 

  delay(500); 
  Serial.begin(115200); 
  
  // 2. Initialize Hardware UART for Nextion
  NextionSerial.begin(TARGET_BAUD, SERIAL_8N1, nexRX_pin, nexTX_pin);
  
  delay(500);
  Serial.println("\n[BOOT] Starting ESP32 STANDARD V27.0...");

  // 3. Configure MAC Address via NVS
  preferences.begin("mac_store", false); 
  uint8_t mac[6];
  if (preferences.getBytes("custom_mac", mac, 6) < 6) {
    for(int i=0; i<6; i++) mac[i] = random(0, 255);
    mac[0] &= 0xFE; mac[0] |= 0x02; 
    preferences.putBytes("custom_mac", mac, 6);
  }
  preferences.end();
  WiFi.mode(WIFI_STA);
  esp_wifi_set_mac(WIFI_IF_STA, &mac[0]);

  // 4. Initialize Wi-Fi connection
  preferences.begin("wifi_conf", true);
  String saved_ssid = preferences.getString("ssid", ""); 
  String saved_pass = preferences.getString("pass", "");
  preferences.end();
  
  if(saved_ssid != "") {
    Serial.print("[WIFI] Connecting to: "); Serial.println(saved_ssid);
    WiFi.begin(saved_ssid.c_str(), saved_pass.c_str());
  }

  // 5. Execute hardware sync
  syncNextionBaudRate();
  
  digitalWrite(powerLed, HIGH); 
  Serial.println("[SYSTEM] Ready. Power LED Active.");
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!isWifiConnected) {
      Serial.println("[WIFI] CONNECTED");
      Serial.print("IP: "); Serial.println(WiFi.localIP());
      server.begin();
      isWifiConnected = true;
    }
    handleWiFiUpload();
  } 
  else {
    isWifiConnected = false;
    handleUSBConfig();
    
    // Heartbeat LED for disconnected state
    digitalWrite(powerLed, (millis() / 500) % 2); 
  }
  yield(); 
}

/**
 * @brief  Parses incoming USB Serial data for Wi-Fi configuration commands.
 * @note   Expected format: "CONFIG:ssid,pass\n"
 */
void handleUSBConfig() {
  if (Serial.available() > 0) {
    String data = Serial.readStringUntil('\n');
    data.trim();
    if (data.startsWith("CONFIG:")) {
      int splitIndex = data.indexOf(',');
      if (splitIndex > 0) {
        String ssid = data.substring(7, splitIndex);
        String pass = data.substring(splitIndex + 1);
        
        preferences.begin("wifi_conf", false); 
        preferences.putString("ssid", ssid);
        preferences.putString("pass", pass);
        preferences.end();
        
        Serial.println("[CONFIG] Credentials saved. Reconnecting...");
        WiFi.disconnect();
        WiFi.begin(ssid.c_str(), pass.c_str());
      }
    }
  }
}

/**
 * @brief  Executes the TCP state machine to handle the OTA firmware payload.
 */
void handleWiFiUpload() {
  // Manage incoming client connections
  if (currentState == NOT_UPLOADING && (!client || !client.connected())) {
    client = server.available();
    if (client) {
      client.setNoDelay(true); // Disable Nagle's algorithm for faster TCP
      currentState = WAITING_FOR_WHMI_COMMAND;
      lastDataTime = millis();
      while(NextionSerial.available()) NextionSerial.read(); 
      Serial.println("[UPL] Client Connected.");
    }
    return;
  }

  // Handle premature client disconnection
  if (currentState != NOT_UPLOADING && (!client || !client.connected())) {
      Serial.println("[UPL] Connection Lost.");
      resetUploadState();
      return;
  }

  // Execute State Machine
  switch (currentState) {
    case WAITING_FOR_WHMI_COMMAND:
      if (client.available()) {
        lastDataTime = millis();
        String command = client.readStringUntil('\n');
        command.trim();
        if (command.startsWith("whmi-wri")) {
            int firstComma = command.indexOf(',');
            int lastComma = command.lastIndexOf(',');
            
            String sizeStr = command.substring(9, firstComma);
            fileSizeFromWhmi = sizeStr.toInt();
            
            String baudStr = command.substring(firstComma + 1, lastComma);
            long newBaudRate = baudStr.toInt(); 

            Serial.printf("[UPL] Size: %ld, Baud: %ld\n", fileSizeFromWhmi, newBaudRate);
            
            // Forward initiation command to Nextion
            NextionSerial.print(command);
            NextionSerial.write(0xFF); NextionSerial.write(0xFF); NextionSerial.write(0xFF);
            NextionSerial.flush(); 
            delay(100); 

            // Dynamically adjust UART speed based on payload instruction
            if (newBaudRate > 115200) {
                NextionSerial.updateBaudRate(newBaudRate);
                Serial.printf("[UPL] Serial Baud set to %ld.\n", newBaudRate);
            }
            
            currentState = WAITING_FOR_0x05_READY_BYTE;
            lastDataTime = millis();
        }
      }
      break;

    case WAITING_FOR_0x05_READY_BYTE:
      if (NextionSerial.available()) {
        if (NextionSerial.read() == 0x05) {
          client.print("READY_FOR_DATA\n");
          currentState = RECEIVING_DATA;
          totalBytesToNextion = 0;
          bufferIndex = 0;
          Serial.println("[UPL] Ready (0x05).");
          lastDataTime = millis();
        }
      }
      if (millis() - lastDataTime > 8000) {
        Serial.println("[ERROR] Handshake Timeout.");
        resetUploadState();
      }
      break;

    case RECEIVING_DATA:
      while (client.available()) {
        lastDataTime = millis();
        int space = NEXTION_CHUNK_SIZE - bufferIndex;
        if (space > 0) {
            int len = client.read(&receiveBuffer[bufferIndex], space);
            if (len > 0) bufferIndex += len;
        }
        
        // Trigger hardware transmission when buffer reaches chunk limit
        if (bufferIndex >= NEXTION_CHUNK_SIZE) {
          transferChunkAndAwaitACK();
          if (currentState != RECEIVING_DATA) return;
        }
      } 
      
      // Verify payload completion
      if (totalBytesToNextion + bufferIndex >= fileSizeFromWhmi) {
          if (bufferIndex > 0) {
              transferChunkAndAwaitACK();
              if (currentState != RECEIVING_DATA) return;
          }
          if (totalBytesToNextion == fileSizeFromWhmi) {
              currentState = FINISHING_UPLOAD;
              lastDataTime = millis();
              Serial.println("[UPL] Data Transfer Complete.");
          }
      } else if (millis() - lastDataTime > 30000) {
        Serial.println("[ERROR] Data flow stopped.");
        resetUploadState();
      }
      break;

    case FINISHING_UPLOAD:
      // Await hardware completion signal from Nextion flash memory
      if (NextionSerial.available() || (millis() - lastDataTime > 5000)) { 
          client.print("FILE_RECEIVED_OK\n");
          delay(10);
          client.print("UPLOAD_OK\n"); 
          Serial.println("[UPL] SUCCESS.");
          resetUploadState();
      }
      break;
  }
}