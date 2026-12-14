#include <Arduino.h>
#include <ESP8266WiFi.h>
#include "config.h"
#if ENABLE_OTA_SERVER
#include <ArduinoOTA.h>
#endif
#include "storage_db.h"
#include "state_manager.h"
#include "web_server_api.h"
#include "firebase_client.h"
#include "cloud_client.h"
#include "modbus_server.h"
#include "rtos_tasks.h"
#include "serial_capture.h"

// Task 1: High frequency capacitive touch sensor polling & debouncing (15 ms)
void taskTouchSensor() {
  stateManager.handleTouchSensor();
}

// Task 2: 1 Hz Clock Tick & Countdown decrements (1000 ms)
void taskCountdownTick() {
  stateManager.tickOneSecond();
}

static bool g_arduinoOtaActive = false;

// Task 3: Network Web Server & Modbus TCP (Port 81)
void taskNetworkServer() {
  webServerAPI.handleClient();
  if (stateManager.isOtaInProgress()) {
    return;
  }
  modbusServer.handleClient();
#if ENABLE_OTA_SERVER
  bool wantOta = stateManager.isOtaPort500Enabled();
  if (wantOta && !g_arduinoOtaActive) {
    ArduinoOTA.setPort(ARDUINO_OTA_PORT);
    ArduinoOTA.begin();
    g_arduinoOtaActive = true;
  } else if (!wantOta && g_arduinoOtaActive) {
    ArduinoOTA.end();
    g_arduinoOtaActive = false;
  }
  if (g_arduinoOtaActive) {
    ArduinoOTA.handle();
  }
#endif
}

// Task 4: Firebase Realtime Cloud Synchronization (100 ms loop check)
void taskFirebaseCloud() {
  if (stateManager.isOtaInProgress()) return;
  firebaseClient.update();
}

// Task 4B: Alternate Zero-Config Worldwide MQTT Cloud Synchronization (50 ms)
void taskMqttCloud() {
  if (stateManager.isOtaInProgress()) return;
  cloudClient.update();
}

// Task 5: Background diagnostic logger (60000 ms)
void taskDiagnosticLog() {
  Serial.printf("[DIAG] Heap: %u bytes | Mode: %s | Relay: %d | Cloud: %d (MQTT:%d) | Up: %u s\n",
    ESP.getFreeHeap(),
    stateManager.getModeString(),
    stateManager.isRelayActive(),
    (cloudClient.isConnected() || firebaseClient.isConnected()),
    cloudClient.isConnected(),
    stateManager.getUptime()
  );
}

void setup() {
  #if !USE_PHYSICAL_GPIO1_FOR_RELAY
    Serial.begin(115200);
    delay(200);
    Serial.println();
    Serial.println(F("=================================================="));
    Serial.println(F("   CYBER-RELAY RTOS // ESP8266 MANAGEMENT HUB    "));
    Serial.println(F("=================================================="));
  #endif

  // 1. Initialize Storage & 3-Tier Predefined Users
  storageDB.begin();

  // 2. Initialize Hardware Relay & Touch State Manager
  stateManager.begin();

  // 3. Configure Wi-Fi Dual AP + Station Mode using persisted Flash/EEPROM credentials & TX Level
  WifiCredentials wifiCreds;
  storageDB.loadWifiCreds(wifiCreds);
  WiFi.mode(WIFI_AP_STA);
  // Keep SDK auto-reconnect active so home router association survives transient drops;
  // CloudClient only pauses STA sweeps during prolonged router outages when a SoftAP client is active.
  WiFi.setAutoReconnect(true);
  WiFi.setOutputPower(18.5f); // Safe association TX power so router handshake succeeds regardless of Range setting
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.softAPConfig(
    IPAddress(192, 168, 4, 1),
    IPAddress(192, 168, 4, 1),
    IPAddress(255, 255, 255, 0)
  );

  bool apStarted = WiFi.softAP(wifiCreds.apSsid, strlen(wifiCreds.apPass) >= 8 ? wifiCreds.apPass : NULL, WIFI_AP_CHANNEL, false, WIFI_AP_MAX_CONN);
  if (apStarted) {
    float dbm = stateManager.getWifiTxPowerDbm();
    Serial.printf_P(PSTR("[WIFI] Access Point '%s' initialized (Range %u/10 = %.1f dBm).\n"), wifiCreds.apSsid, stateManager.getWifiRangeLevel(), dbm);
    Serial.printf_P(PSTR("[WIFI] Connect to Wi-Fi and browse to: http://%s\n"), WiFi.softAPIP().toString().c_str());
    stateManager.addSystemLog("AP_START", (String(F("SoftAP '")) + wifiCreds.apSsid + F("' (") + stateManager.getWifiRangeLevel() + F("/10)")).c_str());
  }

  #if ENABLE_INTERNET_WIFI
    if (strlen(wifiCreds.staSsid) > 0 && strcmp(wifiCreds.staSsid, "Home_WiFi_Name") != 0) {
      WiFi.begin(wifiCreds.staSsid, wifiCreds.staPass);
      Serial.printf_P(PSTR("[WIFI] Connecting to Internet Router: %s (Range %u/10 = %.1f dBm)\n"),
        wifiCreds.staSsid, stateManager.getWifiRangeLevel(), stateManager.getWifiTxPowerDbm());
      stateManager.addSystemLog("WIFI_STA", (String(F("Connecting to ")) + wifiCreds.staSsid).c_str());
    }
  #endif

  // 4. Start Web Server (Port 80) & Modbus TCP (Port 81); OTA handled separately when ENABLE_OTA_SERVER=true
  webServerAPI.begin();
  modbusServer.begin();
#if ENABLE_OTA_SERVER
  ArduinoOTA.setPort(ARDUINO_OTA_PORT);
  ArduinoOTA.setHostname(OTA_HOSTNAME);
  if (strlen(OTA_PASSWORD) > 0) ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() {
    stateManager.setOtaInProgress(true);
    stateManager.addSystemLog("OTA", "ArduinoOTA update started");
  });
  ArduinoOTA.onEnd([]() {
    stateManager.setOtaInProgress(false);
    Serial.println(F("\n[OTA] Update OK -> 3 Beeps!"));
    stateManager.soundOtaOkBeeps(true);
  });
  ArduinoOTA.onError([](ota_error_t err) {
    stateManager.setOtaInProgress(false);
    Serial.printf("\n[OTA] Error[%u] -> 2 Long Beeps!\n", (unsigned)err);
    stateManager.addSystemLog("OTA_ERR", "Wireless OTA update failed");
    stateManager.soundOtaFailBeeps(true);
  });
  if (stateManager.isOtaPort500Enabled()) {
    ArduinoOTA.begin();
    g_arduinoOtaActive = true;
  }
#endif

  // 5. Initialize Cloud Clients (Firebase + Alternate Worldwide MQTT)
  firebaseClient.begin();
  cloudClient.begin();

  // 6. Register RTOS Priority Tasks
  rtosScheduler.registerTask("NetworkServer", 4, taskNetworkServer);
  rtosScheduler.registerTask("TouchSensor", 15, taskTouchSensor);
  rtosScheduler.registerTask("CountdownTick", 1000, taskCountdownTick);
  rtosScheduler.registerTask("FirebaseCloud", 120, taskFirebaseCloud);
  rtosScheduler.registerTask("MqttCloud", 45, taskMqttCloud);
  rtosScheduler.registerTask("Diagnostics", 60000, taskDiagnosticLog);
  rtosScheduler.begin();

  // Enable 8-second ESP8266 Hardware Watchdog Timer (auto-reset on infinite loops/hangs)
  ESP.wdtDisable();
  ESP.wdtEnable(WDTO_8S);

  // Play Drone Controller Startup Tune on D8 Buzzer!
  stateManager.soundDroneStartupTune();

  Serial.printf("[SYSTEM] %s setup completed. Hardware WDT (8s) + RTOS ready.\n", DEVICE_NAME);
}

void loop() {
  rtosScheduler.run();
  stateManager.updateSiren();
  stateManager.updateWatchdog();
}
