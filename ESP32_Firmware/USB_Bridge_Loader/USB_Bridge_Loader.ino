/******************************************************************************
 * @file      NextionUSB_Bridge.ino
 * @brief     NEXTION USB BRIDGE LOADER - V1.0 (NO-WIFI VERSION)
 * @author    [Your Name/Company]
 * * @note      HARDWARE CONFIGURATION:
 * 1. Board: ESP32-S3 (or standard ESP32)
 * 2. UART Pins: RX=17, TX=16 (Hardware Serial2)
 * - Nextion Yellow (TX) -> ESP32 Pin 17 (RX)
 * - Nextion Blue   (RX) -> ESP32 Pin 16 (TX)
 * 3. Status LED: Pin 2 (Onboard LED)
 * * @details   KEY FEATURES:
 * - Active USB-to-UART bridging with explicit flow control.
 * - Expanded Hardware RX Buffer to prevent PC data overflow.
 * - Non-Volatile Memory Usage: NONE.
 * - RAM Usage: 4KB Buffer + 8KB RX Buffer.
 ******************************************************************************/

#include <Arduino.h>
#include <HardwareSerial.h>

// === PIN CONFIGURATION ===
const uint8_t nexRX_pin = 17; 
const uint8_t nexTX_pin = 16; 
const uint8_t powerLed  = 2;  

// === SYSTEM CONSTANTS ===
const long TARGET_BAUD = 9600; 
const int NEXTION_CHUNK_SIZE = 4096; 
const int ACK_TIMEOUT_MS = 15000; 

HardwareSerial& NextionSerial = Serial2; 

/**
 * @brief Defines the operational states for the USB upload process.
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
 * @brief  Scans and synchronizes the Nextion baud rate.
 * @note   Attempts communication at high and low speeds to ensure the 
 * Nextion display is pulled back to a stable 9600 baud state.
 */
void syncNextionBaudRate() {
  long speeds[] = {921600, 115200, 9600}; 
  
  for(int i=0; i<3; i++) {
    long speed = speeds[i];
    NextionSerial.updateBaudRate(speed);
    delay(50);
    
    // Transmit standard command to force 9600 baud
    NextionSerial.print("bauds=9600");
    NextionSerial.write(0xFF); NextionSerial.write(0xFF); NextionSerial.write(0xFF);
    NextionSerial.flush(); 
    delay(50); 
  }
  
  // Revert ESP32 UART to standard speed and clear buffer
  NextionSerial.updateBaudRate(9600);
  while(NextionSerial.available()) NextionSerial.read(); 
}

/**
 * @brief  Transmits the buffered chunk to the Nextion display and awaits an ACK.
 * @return true if the 0x05 ACK byte is received within ACK_TIMEOUT_MS, false otherwise.
 */
bool transferChunkAndAwaitACK() {
  if (bufferIndex > 0) {
    NextionSerial.write(receiveBuffer, bufferIndex);
    totalBytesToNextion += bufferIndex;
    
    unsigned long startTime = millis();
    bool ackReceived = false;
    
    // Block and wait for hardware ACK (0x05)
    while (millis() - startTime < ACK_TIMEOUT_MS) {
      if (NextionSerial.available()) {
        if (NextionSerial.read() == 0x05) {
          ackReceived = true;
          break; 
        }
      }
      yield(); // Feed the hardware Watchdog Timer
    }
    
    if (!ackReceived) {
      Serial.println("UPLOAD_ERROR: NO_ACK"); 
      return false;
    }
    bufferIndex = 0; // Flush logical buffer
  }
  return true;
}

/**
 * @brief  Aborts the current operation, notifies the PC, and resets the state machine.
 */
void resetUploadState() {
  // Transmit fallback command
  NextionSerial.print("bauds=9600");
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
  
  Serial.println("RESET_COMPLETE"); 
}

void setup() {
  // 1. Initialize Status Indicators
  pinMode(powerLed, OUTPUT);
  digitalWrite(powerLed, LOW);

  // 2. Initialize Main USB Serial
  Serial.begin(921600); 
  
  // CRITICAL: Expand hardware RX buffer to prevent dropped packets
  Serial.setRxBufferSize(8192); 

  delay(500);

  // 3. Initialize Hardware UART for Nextion
  NextionSerial.begin(9600, SERIAL_8N1, nexRX_pin, nexTX_pin);
  
  // 4. Execute hardware sync
  syncNextionBaudRate();
  
  digitalWrite(powerLed, HIGH); 
  
  // Transmit boot signal to C# desktop application
  Serial.println("ESP32_USB_BRIDGE_READY");
}

void loop() {
  handleUSBUpload();
  yield();
}

/**
 * @brief  Executes the active USB-to-UART bridging state machine.
 */
void handleUSBUpload() {
  
  // Timeout check: Detect dead connections
  if (currentState != NOT_UPLOADING && (millis() - lastDataTime > 30000)) {
      Serial.println("ERROR_TIMEOUT");
      resetUploadState();
      return;
  }

  switch (currentState) {
    case NOT_UPLOADING:
    case WAITING_FOR_WHMI_COMMAND:
      if (Serial.available()) {
        String command = Serial.readStringUntil('\n');
        command.trim();
        
        if (command.startsWith("whmi-wri")) {
            currentState = WAITING_FOR_WHMI_COMMAND; 
            lastDataTime = millis();
            
            int firstComma = command.indexOf(',');
            int lastComma = command.lastIndexOf(',');
            
            if(firstComma > 0 && lastComma > firstComma) {
               String sizeStr = command.substring(9, firstComma);
               fileSizeFromWhmi = sizeStr.toInt();
               
               String baudStr = command.substring(firstComma + 1, lastComma);
               long newBaudRate = baudStr.toInt();

               // Forward initiation command to Nextion
               NextionSerial.print(command);
               NextionSerial.write(0xFF); NextionSerial.write(0xFF); NextionSerial.write(0xFF);
               NextionSerial.flush();
               delay(100);

               // Synchronize ESP32 speed to match Nextion
               if (newBaudRate > 9600) {
                   NextionSerial.updateBaudRate(newBaudRate);
               }
               
               currentState = WAITING_FOR_0x05_READY_BYTE;
            }
        }
      }
      break;

    case WAITING_FOR_0x05_READY_BYTE:
      if (NextionSerial.available()) {
        if (NextionSerial.read() == 0x05) {
          Serial.print("READY_FOR_DATA\n");
          currentState = RECEIVING_DATA;
          totalBytesToNextion = 0;
          bufferIndex = 0;
          lastDataTime = millis();
        }
      }
      break;

    case RECEIVING_DATA:
      while (Serial.available()) {
        lastDataTime = millis();
        
        if (bufferIndex < NEXTION_CHUNK_SIZE) {
           receiveBuffer[bufferIndex++] = Serial.read();
        }
        
        // Trigger hardware transmission when buffer reaches chunk limit
        if (bufferIndex >= NEXTION_CHUNK_SIZE) {
          if (!transferChunkAndAwaitACK()) {
             resetUploadState();
             return;
          }
        }
        
        // Verify payload completion
        if (totalBytesToNextion + bufferIndex >= fileSizeFromWhmi) {
           if (bufferIndex > 0) {
              if (!transferChunkAndAwaitACK()) {
                 resetUploadState();
                 return;
              }
           }
           if (totalBytesToNextion == fileSizeFromWhmi) {
              currentState = FINISHING_UPLOAD;
              lastDataTime = millis();
           }
           break; 
        }
      }
      break;

    case FINISHING_UPLOAD:
      // Await hardware completion signal from Nextion flash memory
      delay(500); 
      Serial.print("UPLOAD_OK\n");
      resetUploadState(); 
      break;
  }
}