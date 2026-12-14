#include "cloud_client.h"
#include "state_manager.h"
#include "storage_db.h"
#include "web_server_api.h"
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <ArduinoJson.h>
#include "serial_capture.h"

CloudClient cloudClient;

CloudClient::CloudClient() :
  _mqttConnected(false),
  _mqttConnecting(false),
  _useFallback(false),
  _initialUsersPending(false),
  _primaryFailCount(0),
  _vercelFailCount(0),
  _connectivityIssue(false),
  _staPaused(false),
  _staAttemptEndMs(90000UL),
  _mqttConnectStartMs(0),
  _lastConnectAttemptMs(0),
  _lastPublishMs(0),
  _lastPingMs(0),
  _lastRxMs(0),
  _lastVercelProbeMs(0),
  _lastRouterRetryMs(0),
  _lastAlertSent(false)
{}

void CloudClient::begin() {
  #if MQTT_ENABLED
    Serial.printf_P(PSTR("[CLOUD-MQTT] Alternate Worldwide Cloud ready (%s:%d)\n"), MQTT_BROKER_PRIMARY, MQTT_BROKER_PORT);
    stateManager.addSystemLog("CLOUD_INIT", (String(F("MQTT Cloud ready: ")) + MQTT_BROKER_PRIMARY).c_str());
  #endif
}

static size_t encodeRemainingLength(uint8_t* buf, size_t len) {
  size_t idx = 0;
  do {
    uint8_t d = len % 128;
    len /= 128;
    if (len > 0) d |= 0x80;
    buf[idx++] = d;
  } while (len > 0 && idx < 4);
  return idx;
}

bool CloudClient::connectMqtt() {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (ESP.getFreeHeap() < 8000) return false;
  _tcp.stop();
  _mqttConnected = false;
  _mqttConnecting = false;

  // Prefer Primary broker (emqx) while primary fails < 2; switch to fallback cleanly without rapid flip-flop
  if (_primaryFailCount < 2) {
    _useFallback = false;
  }
  const char* broker = _useFallback ? MQTT_BROKER_FALLBACK : MQTT_BROKER_PRIMARY;
  static IPAddress s_primaryIp, s_fallbackIp;
  IPAddress& cachedIp = _useFallback ? s_fallbackIp : s_primaryIp;

  _tcp.setTimeout(350);
  bool tcpOk = false;
  if (cachedIp != IPAddress(0, 0, 0, 0)) {
    tcpOk = _tcp.connect(cachedIp, MQTT_BROKER_PORT);
    if (!tcpOk) {
      cachedIp = IPAddress(0, 0, 0, 0); // Cache invalidated -> re-resolve next try
    }
  }
  if (!tcpOk) {
    IPAddress resolved;
    if (WiFi.hostByName(broker, resolved) && resolved != IPAddress(0, 0, 0, 0)) {
      cachedIp = resolved;
      tcpOk = _tcp.connect(resolved, MQTT_BROKER_PORT);
    } else {
      tcpOk = _tcp.connect(broker, MQTT_BROKER_PORT);
    }
  }
  if (!tcpOk) {
    Serial.printf_P(PSTR("[CLOUD-MQTT] TCP connect failed to %s:%d\n"), broker, MQTT_BROKER_PORT);
    if (!_useFallback) {
      _primaryFailCount++;
      if (_primaryFailCount >= 2) _useFallback = true;
    } else {
      _useFallback = false;
      _primaryFailCount = 0;
    }
    return false;
  }
  _tcp.setNoDelay(true);

  String mac = WiFi.macAddress();
  mac.replace(":", "");
  String clientId = String(F("av_esp_")) + mac + "_" + String((uint32_t)(millis() & 0xFFFF), HEX);
  String lwtTopic = String(F(MQTT_TOPIC_PREFIX)) + F("/lwt");
  String lwtMsg = String(F("{\"online\":false,\"connectionLost\":true,\"device\":\"")) + DEVICE_NAME + F("\",\"reason\":\"MQTT_LWT_ESP_DISCONNECTED\"}");

  // Build MQTT 3.1.1 CONNECT packet WITH Last Will & Testament (LWT Flag 0x04 | Retain 0x20 | Clean 0x02 = 0x26)
  uint8_t varHeader[10] = {
    0x00, 0x04, 'M', 'Q', 'T', 'T',
    0x04,       // Protocol level 4 (3.1.1)
    0x26,       // Clean session + Will Flag + Will Retain
    0x00, 0x3C  // Keepalive 60s
  };
  uint16_t cidLen = clientId.length();
  uint16_t wtLen = lwtTopic.length();
  uint16_t wmLen = lwtMsg.length();
  uint32_t remLen = sizeof(varHeader) + (2 + cidLen) + (2 + wtLen) + (2 + wmLen);

  uint8_t headerBuf[6];
  headerBuf[0] = 0x10; // CONNECT
  size_t rlBytes = encodeRemainingLength(&headerBuf[1], remLen);

  auto writeLenStr = [&](const String& s) {
    uint16_t n = s.length();
    uint8_t lb[2] = { (uint8_t)(n >> 8), (uint8_t)(n & 0xFF) };
    _tcp.write(lb, 2);
    _tcp.write((const uint8_t*)s.c_str(), n);
  };

  _tcp.write(headerBuf, 1 + rlBytes);
  _tcp.write(varHeader, sizeof(varHeader));
  writeLenStr(clientId);
  writeLenStr(lwtTopic);
  writeLenStr(lwtMsg);
  _tcp.flush();

  // Wait non-blocking across MqttCloud 45ms ticks so SoftAP Port 80 HTTP stays 100% responsive!
  _mqttConnecting = true;
  _mqttConnectStartMs = millis();
  return finishMqttConnack();
}

bool CloudClient::finishMqttConnack() {
  if (!_mqttConnecting) return _mqttConnected;
  if (!_tcp.connected()) {
    _mqttConnecting = false;
    _tcp.stop();
    if (!_useFallback) {
      _primaryFailCount++;
      if (_primaryFailCount >= 2) _useFallback = true;
    } else {
      _useFallback = false;
      _primaryFailCount = 0;
    }
    return false;
  }
  if (_tcp.available() < 4) {
    if ((long)(millis() - _mqttConnectStartMs) >= 1600L) {
      _mqttConnecting = false;
      _tcp.stop();
      if (!_useFallback) {
        _primaryFailCount++;
        if (_primaryFailCount >= 2) _useFallback = true;
      } else {
        _useFallback = false;
        _primaryFailCount = 0;
      }
      return false;
    }
    return false;
  }

  _mqttConnecting = false;
  uint8_t ack[4];
  _tcp.read(ack, 4);
  if (ack[0] != 0x20 || ack[3] != 0x00) {
    _tcp.stop();
    _useFallback = !_useFallback;
    return false;
  }

  const char* broker = getActiveBroker();
  _mqttConnected = true;
  _primaryFailCount = 0;
  _connectivityIssue = false;
  _lastRxMs = millis();
  _lastPingMs = millis();

  String cmdTopic = String(F(MQTT_TOPIC_PREFIX)) + F("/cmd");
  mqttSubscribe(cmdTopic.c_str());
  String lwtTopic = String(F(MQTT_TOPIC_PREFIX)) + F("/lwt");
  String onlineAck = String(F("{\"online\":true,\"connectionLost\":false,\"device\":\"")) + DEVICE_NAME + F("\"}");
  mqttPublish(lwtTopic.c_str(), onlineAck, true);
  _tcp.flush();

  Serial.printf_P(PSTR("[CLOUD-MQTT] Connected & subscribed on %s!\n"), broker);
  stateManager.addSystemLog("MQTT_OK", (String(F("Worldwide Cloud ONLINE (")) + broker + ")").c_str());
  if (!stateManager.isAckVerified()) {
    stateManager.setAckVerified(true);
    stateManager.soundAckBuzzer();
  }

  // Allow SUBSCRIBE + LWT TCP buffers 260ms to drain cleanly before sending initial telemetry frame
  _initialUsersPending = true;
  _lastPublishMs = millis() - (MQTT_SYNC_INTERVAL_MS - 260UL);
  return true;
}

bool CloudClient::mqttSubscribe(const char* topic) {
  if (!_mqttConnected || !_tcp.connected()) return false;
  uint16_t tLen = strlen(topic);
  uint32_t remLen = 2 + 2 + tLen + 1;
  uint8_t hdr[6];
  hdr[0] = 0x82; // SUBSCRIBE (QoS 1 required flag)
  size_t rlBytes = encodeRemainingLength(&hdr[1], remLen);

  _tcp.write(hdr, 1 + rlBytes);
  uint8_t pid[2] = { 0x00, 0x01 };
  _tcp.write(pid, 2);
  uint8_t tLenBuf[2] = { (uint8_t)(tLen >> 8), (uint8_t)(tLen & 0xFF) };
  _tcp.write(tLenBuf, 2);
  _tcp.write((const uint8_t*)topic, tLen);
  uint8_t qos = 0x00;
  _tcp.write(&qos, 1);
  return true;
}

bool CloudClient::mqttPublish(const char* topic, const String& payload, bool retain) {
  if (!_mqttConnected || !_tcp.connected()) return false;
  uint16_t tLen = strlen(topic);
  uint32_t pLen = payload.length();
  if (pLen == 0) return false;
  uint32_t remLen = 2 + tLen + pLen;

  uint8_t hdr[6];
  hdr[0] = 0x30 | (retain ? 0x01 : 0x00);
  size_t rlBytes = encodeRemainingLength(&hdr[1], remLen);

  if (_tcp.write(hdr, 1 + rlBytes) != (1 + rlBytes)) return false;
  uint8_t tLenBuf[2] = { (uint8_t)(tLen >> 8), (uint8_t)(tLen & 0xFF) };
  if (_tcp.write(tLenBuf, 2) != 2) return false;
  if (_tcp.write((const uint8_t*)topic, tLen) != tLen) return false;

  // Stream payload in chunks with LwIP send-buffer patience (no re-entrant handleClient calls)
  const uint8_t* ptr = (const uint8_t*)payload.c_str();
  size_t sent = 0;
  uint8_t zeroRetries = 0;
  while (sent < pLen) {
    if (!_tcp.connected()) break;
    size_t chunk = (pLen - sent > 256) ? 256 : (pLen - sent);
    size_t written = _tcp.write(ptr + sent, chunk);
    if (written == 0) {
      zeroRetries++;
      if (zeroRetries > 220) break; // Up to ~660ms for LwIP TCP_SND_BUF drain over WAN
      ESP.wdtFeed();
      delay(3);
      yield();
      continue;
    }
    zeroRetries = 0;
    sent += written;
    ESP.wdtFeed();
    yield();
  }
  _tcp.flush();
  return (sent == pLen);
}

void CloudClient::sendPingReq() {
  if (!_mqttConnected || !_tcp.connected()) return;
  uint8_t ping[2] = { 0xC0, 0x00 };
  if (_tcp.write(ping, 2) != 2) {
    Serial.println(F("[CLOUD-MQTT] PINGREQ write failed -> Reconnecting..."));
    _mqttConnected = false;
    _tcp.stop();
    return;
  }
  _tcp.flush();
}

void CloudClient::publishTelemetryNow(bool forceUsers) {
  if (!_mqttConnected || !_tcp.connected()) return;
  if (ESP.getFreeHeap() < 6000) return;
  bool dirty = stateManager.hasTelemetryDirty();
  bool includeUsers = forceUsers || _initialUsersPending;
  String json = stateManager.getCloudStatusJson(includeUsers);
  if (json.length() == 0) return;
  String topic = String(F(MQTT_TOPIC_PREFIX)) + F("/telemetry");
  // Keep PING_ACK & routine ticks non-retained so subscribers never discard live replies
  if (!mqttPublish(topic.c_str(), json, dirty)) {
    Serial.println(F("[CLOUD-MQTT] Telemetry publish failed -> Resetting socket for clean reconnect"));
    _mqttConnected = false;
    _tcp.stop();
    return;
  }
  _initialUsersPending = false;
  if (dirty) stateManager.clearTelemetryDirty();
}

void CloudClient::sendNtfyPushAlert(const char* msg) {
  if (WiFi.status() != WL_CONNECTED || !msg) return;
  // Use plain HTTP on port 80 (0 KB BearSSL RAM -> prevents ESP8266 OOM crash!)
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(1000);
  String url = String(F("http://")) + F(NTFY_ALERT_HOST) + "/" + F(NTFY_ALERT_TOPIC);
  if (http.begin(client, url)) {
    http.addHeader(F("Title"), F("ALERT: ESP8266 Suspicious Activity"));
    http.addHeader(F("Priority"), F("urgent"));
    http.addHeader(F("Tags"), F("rotating_light,warning"));
    int code = http.POST(String(msg));
    Serial.printf_P(PSTR("[NTFY] Multi-phone push alert HTTP=%d\n"), code);
    http.end();
  }
}

uint32_t CloudClient::getNextRouterRecoverySec() const {
  if (!_connectivityIssue && WiFi.status() == WL_CONNECTED) return 0;
  unsigned long now = millis();
  unsigned long elapsed = now - _lastRouterRetryMs;
  if (elapsed >= ROUTER_RECONNECT_INTERVAL_MS) return 0;
  return (uint32_t)((ROUTER_RECONNECT_INTERVAL_MS - elapsed) / 1000UL);
}

void CloudClient::probeVercelToken() {
  if (WiFi.status() != WL_CONNECTED) {
    _connectivityIssue = true;
    return;
  }
  // Protect ESP8266 heap from HTTPClient allocations while SoftAP / MQTT bursts are active
  if (ESP.getFreeHeap() < 9500) {
    return;
  }
  String tok = String(F("av_")) + String(millis(), HEX) + "_" + String((uint16_t)random(0xFFFF), HEX);
  WiFiClient client;
  client.setTimeout(900);
  HTTPClient http;
  http.setReuse(false);
  http.setTimeout(900);
  String url = String(F("http://")) + F(VERCEL_SERVER_HOST) + F("/api/heartbeat?token=") + tok +
               F("&device=") + DEVICE_NAME + F("&rssi=") + String(WiFi.RSSI()) + F("&up=") + String(stateManager.getUptime());
  int code = -1;
  bool tokenEchoed = false;
  if (http.begin(client, url)) {
    http.addHeader(F("X-CyberRelay-Token"), tok);
    code = http.GET();
    if (code == 200) {
      String resp = http.getString();
      tokenEchoed = (resp.indexOf(tok) >= 0);
    }
    http.end();
  }
  // Accept 200/201/204 (HTTP gateway JSON echo) or 301/302/307/308 (Vercel HTTPS redirect edge reachable, 0 KB BearSSL overhead)
  if (code == 200 || code == 201 || code == 204 || code == 301 || code == 302 || code == 307 || code == 308) {
    if (_connectivityIssue || _vercelFailCount > 0) {
      stateManager.addSystemLog("VERCEL_OK", tokenEchoed ? "Vercel Gateway Token Echoed -> Online" : "Vercel Connectivity Verified -> Internet Online");
    }
    _vercelFailCount = 0;
    _connectivityIssue = false;
  } else {
    if (_vercelFailCount < 250) _vercelFailCount++;
    Serial.printf_P(PSTR("[VERCEL] Token probe failed (#%u, http=%d)\n"), _vercelFailCount, code);
    if (_vercelFailCount >= 3) {
      if (!_connectivityIssue) {
        _connectivityIssue = true;
        _lastRouterRetryMs = millis();
        stateManager.addSystemLog("NET_FAULT", "Vercel probe failed 3x -> Connectivity Issue! 1h router recovery armed");
      }
    }
  }
}

static bool waitForTcpData(WiFiClient& tcp, uint16_t timeoutMs) {
  unsigned long startMs = millis();
  while (tcp.available() == 0) {
    if (!tcp.connected()) return false;
    if ((millis() - startMs) >= timeoutMs) return false;
    ESP.wdtFeed();
    delay(1);
  }
  return true;
}

void CloudClient::handleIncoming() {
  while (_tcp.available() > 0) {
    int firstByte = _tcp.read();
    if (firstByte < 0) break;
    _lastRxMs = millis();

    // Decode variable-byte remaining length (timeout-guarded against deadlock)
    uint32_t remLen = 0;
    uint32_t mult = 1;
    uint8_t encoded = 0;
    int guard = 0;
    do {
      if (!waitForTcpData(_tcp, 150)) {
        _mqttConnected = false;
        _tcp.stop();
        return;
      }
      encoded = (uint8_t)_tcp.read();
      remLen += (encoded & 0x7F) * mult;
      mult *= 128;
      guard++;
    } while ((encoded & 0x80) != 0 && guard < 4);

    uint8_t pktType = (uint8_t)(firstByte & 0xF0);
    if (pktType == 0x30) { // PUBLISH
      if (remLen < 2 || remLen > 2048) {
        while (remLen-- > 0 && _tcp.available()) {
          _tcp.read();
          if ((remLen & 0x3F) == 0) { ESP.wdtFeed(); yield(); }
        }
        continue;
      }
      uint8_t tLenB[2];
      for (int k = 0; k < 2; k++) {
        if (!waitForTcpData(_tcp, 150)) {
          _mqttConnected = false;
          _tcp.stop();
          return;
        }
        tLenB[k] = (uint8_t)_tcp.read();
      }
      uint16_t tLen = ((uint16_t)tLenB[0] << 8) | tLenB[1];
      uint32_t consumed = 2;
      String topic;
      topic.reserve(tLen + 2);
      for (uint16_t i = 0; i < tLen && consumed < remLen; i++) {
        if (!waitForTcpData(_tcp, 150)) {
          _mqttConnected = false;
          _tcp.stop();
          return;
        }
        topic += (char)_tcp.read();
        consumed++;
      }
      uint8_t qos = (firstByte >> 1) & 0x03;
      if (qos > 0 && consumed + 2 <= remLen) {
        if (!waitForTcpData(_tcp, 150)) { _mqttConnected = false; _tcp.stop(); return; }
        _tcp.read();
        if (!waitForTcpData(_tcp, 150)) { _mqttConnected = false; _tcp.stop(); return; }
        _tcp.read();
        consumed += 2;
      }
      String payload;
      payload.reserve((remLen > consumed ? remLen - consumed : 0) + 4);
      while (consumed < remLen) {
        if (!waitForTcpData(_tcp, 150)) {
          _mqttConnected = false;
          _tcp.stop();
          return;
        }
        payload += (char)_tcp.read();
        consumed++;
      }
      processCommandPayload(payload);
    } else {
      // Discard remaining bytes of PINGRESP / SUBACK / etc. (strictly timeout-guarded)
      for (uint32_t i = 0; i < remLen && i < 2048; i++) {
        if (!waitForTcpData(_tcp, 120)) {
          _mqttConnected = false;
          _tcp.stop();
          return;
        }
        _tcp.read();
      }
    }
  }
}

void CloudClient::processCommandPayload(const String& payload) {
  DynamicJsonDocument doc(768);
  DeserializationError err = deserializeJson(doc, payload);
  if (err || !doc.containsKey("action")) return;

  const char* action = doc["action"] | "";
  const char* oneTimeToken = doc["oneTimeToken"] | "";
  const char* requestedBy = doc["requestedBy"] | "MQTT_CLOUD";
  const char* cmdId = doc["cmdId"] | "";
  uint32_t cmdTs = doc["timestamp"] | 0;
  uint8_t relayId = doc["relayId"] | 1;

  // Deduplicate by unique cmdId (allows rapid ON/OFF toggles within same 1s); ignore stale >300s EXTRA_TIME replays
  static char lastCmdId[28] = "";
  static uint32_t lastCmdTs = 0;
  static char lastCmdAction[28] = "";
  if (cmdId && strlen(cmdId) > 0) {
    if (strcmp(cmdId, lastCmdId) == 0) {
      Serial.printf_P(PSTR("[CLOUD-MQTT] Ignored duplicate cmdId %s (%s)\n"), cmdId, action);
      return;
    }
    strncpy(lastCmdId, cmdId, sizeof(lastCmdId) - 1);
    lastCmdId[sizeof(lastCmdId) - 1] = '\0';
  } else if (cmdTs > 1700000000UL && strcmp_P(action, PSTR("PING_ACK")) != 0 && strcmp_P(action, PSTR("CHECK_ACK")) != 0) {
    if (cmdTs == lastCmdTs && strcmp(action, lastCmdAction) == 0) {
      Serial.printf_P(PSTR("[CLOUD-MQTT] Ignored duplicate command %s (ts=%u)\n"), action, cmdTs);
      return;
    }
    lastCmdTs = cmdTs;
    strncpy(lastCmdAction, action, sizeof(lastCmdAction) - 1);
    lastCmdAction[sizeof(lastCmdAction) - 1] = '\0';
  }
  if (cmdTs > 1700000000UL && (strcmp_P(action, PSTR("EXTRA_TIME")) == 0 || strcmp_P(action, PSTR("GRANT_EXTRA_TIME")) == 0)) {
    if (stateManager.isTimeSynced() && (stateManager.getCurrentEpoch() > cmdTs + 300UL)) {
      Serial.printf_P(PSTR("[CLOUD-MQTT] Ignored stale EXTRA_TIME (age=%us)\n"), stateManager.getCurrentEpoch() - cmdTs);
      return;
    }
  }

  Serial.printf_P(PSTR("[CLOUD-MQTT] Command RX: %s from %s\n"), action, requestedBy);

  if (strcmp_P(action, PSTR("SYNC_TIME")) == 0) {
    uint32_t epoch = doc["epoch"] | 0;
    int32_t tzOffsetSec = doc["tzOffsetSec"] | 19800;
    if (epoch > 1700000000UL) {
      stateManager.syncDateTime(epoch, tzOffsetSec, requestedBy);
    }
  } else if (strcmp_P(action, PSTR("TRIGGER")) == 0) {
    stateManager.triggerRelay(relayId, requestedBy, oneTimeToken);
  } else if (strcmp_P(action, PSTR("CANCEL")) == 0) {
    stateManager.cancelRelay(relayId, requestedBy);
    stateManager.recordAuthorActivity(requestedBy, false);
  } else if (strcmp_P(action, PSTR("RESTART")) == 0 || strcmp_P(action, PSTR("RESTART_RELAY")) == 0) {
    stateManager.restartRelay(relayId, requestedBy);
  } else if (strcmp_P(action, PSTR("TOGGLE")) == 0) {
    stateManager.toggleRelay(relayId, requestedBy);
  } else if (strcmp_P(action, PSTR("RESET_LOCKOUT")) == 0) {
    stateManager.resetRelayLockout(relayId, requestedBy);
  } else if (strcmp_P(action, PSTR("SILENCE_SIREN")) == 0 || strcmp_P(action, PSTR("STOP_SIREN")) == 0) {
    stateManager.stopSiren();
    stateManager.clearPendingAlert();
  } else if (strcmp_P(action, PSTR("EXTRA_TIME")) == 0 || strcmp_P(action, PSTR("GRANT_EXTRA_TIME")) == 0) {
    uint16_t mins = doc["minutes"] | 0;
    if (mins == 0 && doc.containsKey("hours")) {
      float hrs = doc["hours"] | 0.0f;
      mins = (uint16_t)(hrs * 60.0f);
    }
    const char* reason = doc["reason"] | "Out of Battery Emergency";
    stateManager.grantExtraTime(mins > 0 ? mins : 180, requestedBy, reason);
  } else if (strcmp_P(action, PSTR("START_EXTRA_TIME")) == 0) {
    stateManager.triggerExtraTime(requestedBy);
  } else if (strcmp_P(action, PSTR("VIRTUAL_TOUCH")) == 0) {
    stateManager.triggerVirtualTouch(requestedBy);
  } else if (strcmp_P(action, PSTR("SET_EXTRA_TIME")) == 0 || strcmp_P(action, PSTR("REDUCE_EXTRA_TIME")) == 0) {
    int mins = doc["minutes"] | -1;
    if (mins < 0 && doc.containsKey("hours")) {
      mins = (int)((doc["hours"] | 0.0f) * 60.0f);
    }
    if (mins >= 0) {
      stateManager.setExtraTime((uint16_t)mins, requestedBy);
    }
  } else if (strcmp_P(action, PSTR("CLEAR_EXTRA_TIME")) == 0) {
    stateManager.clearExtraTime(requestedBy, true);
  } else if (strcmp_P(action, PSTR("EXTEND")) == 0) {
    int extraMinutes = doc["minutes"] | (doc["seconds"] | 0) / 60;
    if (extraMinutes <= 0) extraMinutes = 15;
    stateManager.extendRelayTimer(relayId, (uint32_t)extraMinutes * 60);
  } else if (strcmp_P(action, PSTR("SET_USER_STATUS")) == 0) {
    const char* target = doc["targetUsername"] | "";
    const char* status = doc["status"] | "disabled";
    const char* adminPass = doc["adminPassword"] | "";
    String e;
    storageDB.setUserStatus(target, status, adminPass, e);
  } else if (strcmp_P(action, PSTR("RESET_PASSWORD")) == 0) {
    const char* target = doc["targetUsername"] | (doc["targetUser"] | "");
    const char* authKey = doc["authKey"] | "";
    const char* newPassword = doc["newPassword"] | "";
    String e;
    storageDB.resetUserPassword(target, authKey, newPassword, e);
  } else if (strcmp_P(action, PSTR("ISSUE_OTP")) == 0 || strcmp_P(action, PSTR("AUTH_OTP")) == 0) {
    const char* otpUser = doc["targetUser"] | (doc["username"] | "");
    const char* otpCode = doc["otp"] | "";
    if (storageDB.issueOtpForUser(otpUser, otpCode)) {
      stateManager.addSystemLog("AUTH_OTP", (String(F("Cloud OTP active for ")) + otpUser).c_str());
    }
  } else if (strcmp_P(action, PSTR("PING_ACK")) == 0) {
    stateManager.setAckVerified(true);
    // Reply immediately with a compact non-retained live packet (no dirty retain flag / heavy users array)
    publishTelemetryNow(false);
    return;
  } else if (strcmp_P(action, PSTR("CHECK_ACK")) == 0 || strcmp_P(action, PSTR("SOUND_ACK")) == 0) {
    stateManager.soundAckBuzzer();
    stateManager.setAckVerified(true);
    stateManager.addSystemLog("ACK_CLOUD", "MQTT Cloud verified ACK handshake. 3-beep buzzer fired.");
  } else if (strcmp_P(action, PSTR("UPDATE_CONFIG")) == 0) {
    float onHours = doc["onHours"] | -1.0f;
    float lockoutDays = doc["lockoutDays"] | -1.0f;
    if (onHours > 0 && lockoutDays > 0) {
      stateManager.updateTimers(onHours, lockoutDays);
    }
    if (doc.containsKey("sundayScheduleEnabled")) {
      stateManager.setSundayScheduleEnabled(doc["sundayScheduleEnabled"] | true);
    }
    if (doc.containsKey("wifiRangeLevel")) {
      int lvl = doc["wifiRangeLevel"] | -1;
      if (lvl >= WIFI_RANGE_MIN_LEVEL && lvl <= WIFI_RANGE_MAX_LEVEL) {
        stateManager.setWifiRangeLevel((uint8_t)lvl, requestedBy);
      }
    }
  } else if (strcmp_P(action, PSTR("SET_WIFI_RANGE")) == 0) {
    int lvl = doc["level"] | (doc["wifiRangeLevel"] | -1);
    if (lvl >= WIFI_RANGE_MIN_LEVEL && lvl <= WIFI_RANGE_MAX_LEVEL) {
      stateManager.setWifiRangeLevel((uint8_t)lvl, requestedBy);
    }
  } else if (strcmp_P(action, PSTR("SET_SILENT_MODE")) == 0) {
    bool en = doc["enabled"] | (doc["silent"] | false);
    stateManager.setSilentMode(en, requestedBy);
  } else if (strcmp_P(action, PSTR("SET_WIFI_CREDS")) == 0) {
    WifiCredentials wc;
    storageDB.loadWifiCreds(wc);
    const char* aS = doc["apSsid"] | "";
    const char* aP = doc["apPass"] | "";
    const char* sS = doc["staSsid"] | "";
    const char* sP = doc["staPass"] | "";
    if (strlen(aS) >= 2 && strlen(aS) <= 32) {
      strncpy(wc.apSsid, aS, sizeof(wc.apSsid) - 1);
      wc.apSsid[sizeof(wc.apSsid) - 1] = '\0';
    }
    if (strlen(aP) >= 8 || (doc.containsKey("apPass") && strlen(aP) == 0 && doc["clearApPass"] == true)) {
      strncpy(wc.apPass, aP, sizeof(wc.apPass) - 1);
      wc.apPass[sizeof(wc.apPass) - 1] = '\0';
    }
    if (strlen(sS) >= 1 && strlen(sS) <= 32) {
      strncpy(wc.staSsid, sS, sizeof(wc.staSsid) - 1);
      wc.staSsid[sizeof(wc.staSsid) - 1] = '\0';
    }
    if (doc.containsKey("staPass") && strlen(sP) > 0) {
      strncpy(wc.staPass, sP, sizeof(wc.staPass) - 1);
      wc.staPass[sizeof(wc.staPass) - 1] = '\0';
    }
    storageDB.saveWifiCreds(wc);
    stateManager.addSystemLog("WIFI_CFG", (String(F("Updated Wi-Fi AP=")) + wc.apSsid + F(" STA=") + wc.staSsid).c_str());
    publishTelemetryNow();
    delay(100);
    stateManager.safeRestart("MQTT_WIFI_CFG");
  } else if (strcmp_P(action, PSTR("RESTART_ESP")) == 0) {
    publishTelemetryNow();
    delay(40);
    stateManager.safeRestart("MQTT_CLOUD");
  } else if (strcmp_P(action, PSTR("SET_AUTO_SCHEDULE")) == 0) {
    bool en = doc["enabled"] | false;
    int8_t day = doc["day"] | -1;
    uint8_t hr = doc["hour"] | 22;
    uint8_t mn = doc["minute"] | 0;
    uint8_t shr = doc.containsKey("stopHour") ? (doc["stopHour"] | 255) : 255;
    uint8_t smn = doc.containsKey("stopMin") ? (doc["stopMin"] | 255) : (doc.containsKey("stopMinute") ? (doc["stopMinute"] | 255) : 255);
    uint32_t sEp = doc["startEpoch"] | 0;
    uint32_t eEp = doc["endEpoch"] | 0;
    stateManager.setAutoSchedule(en, day, hr, mn, shr, smn, sEp, eEp);
    stateManager.recordAuthorActivity(requestedBy, false);
  } else if (strcmp_P(action, PSTR("SET_OTA_PORT")) == 0 || strcmp_P(action, PSTR("SET_OTA_PORT_500")) == 0) {
    bool en = doc["enabled"] | true;
    stateManager.setOtaPort500Enabled(en);
  } else if (strcmp_P(action, PSTR("UPSERT_USER")) == 0) {
    const char* uName = doc["targetUser"] | (doc["username"] | "");
    const char* uPass = doc["password"] | "";
    const char* uRole = doc["role"] | "guest_analytics";
    const char* uStat = doc["status"] | "active";
    String e;
    storageDB.upsertSyncedUser(uName, uPass, uRole, uStat, e);
  } else if (strcmp_P(action, PSTR("REQUEST_ACCESS")) == 0) {
    const char* reqAction = doc["requestedAction"] | "TRIGGER_RELAY";
    String reqId, e;
    storageDB.createOneTimeRequest(requestedBy, reqAction, reqId, e);
  } else if (strcmp_P(action, PSTR("GRANT_ACCESS")) == 0) {
    const char* adminPass = doc["adminPassword"] | "";
    String tok, e;
    if (storageDB.approveOneTimeRequest(adminPass, tok, e)) {
      stateManager.triggerRelay(1, "MAHI_1TIME_GRANT", tok.c_str());
    }
  } else if (strcmp_P(action, PSTR("REJECT_ACCESS")) == 0) {
    storageDB.rejectOneTimeRequest();
  }

  publishTelemetryNow();
}

void CloudClient::update() {
  #if !MQTT_ENABLED || !ENABLE_INTERNET_WIFI
    return;
  #endif

  unsigned long now = millis();

  // When router STA is disconnected:
  // - Never choke initial association or normal auto-reconnect when no AP client is browsing.
  // - Only pause STA background channel scans if a SoftAP phone is connected AND STA failed for >90s,
  //   then re-check router connectivity cleanly every 1 hour (ROUTER_RECONNECT_INTERVAL_MS = 3600000ms).
  if (WiFi.status() != WL_CONNECTED) {
    _mqttConnected = false;
    _mqttConnecting = false;
    if (!_connectivityIssue) {
      _connectivityIssue = true;
      _staAttemptEndMs = now + 90000UL;
      if (_lastRouterRetryMs == 0) _lastRouterRetryMs = now;
    }
    bool apClientActive = (WiFi.softAPgetStationNum() > 0);
    bool inConnectWindow = ((long)(_staAttemptEndMs - now) > 0);
    // Pause STA channel sweeps after 30s offline if a phone is connected to Local AP
    // so SoftAP sockets never drop while still giving the router plenty of boot time to associate.
    if (apClientActive && (!inConnectWindow || ((long)(now - (_staAttemptEndMs - 60000UL)) > 0)) && !_staPaused) {
      _staPaused = true;
      WiFi.setAutoReconnect(false);
      WiFi.disconnect(false);
      Serial.println(F("[ROUTER_1H] SoftAP client active & router offline -> Pausing STA scan (keeping AP socket locked; next check in 1h)"));
    } else if (!apClientActive && _staPaused) {
      // No SoftAP phone active -> resume router STA immediately
      WifiCredentials wc;
      storageDB.loadWifiCreds(wc);
      if (strlen(wc.staSsid) > 0 && strcmp(wc.staSsid, "Home_WiFi_Name") != 0) {
        _staPaused = false;
        _staAttemptEndMs = now + 90000UL;
        WiFi.setAutoReconnect(true);
        WiFi.setOutputPower(18.5f);
        WiFi.begin(wc.staSsid, wc.staPass);
      }
    }
    if ((long)(now - _lastRouterRetryMs) >= (long)ROUTER_RECONNECT_INTERVAL_MS) {
      _lastRouterRetryMs = now;
      WifiCredentials wc;
      storageDB.loadWifiCreds(wc);
      if (strlen(wc.staSsid) > 0 && strcmp(wc.staSsid, "Home_WiFi_Name") != 0) {
        _staPaused = false;
        _staAttemptEndMs = now + 90000UL;
        stateManager.addSystemLog("ROUTER_1H", "1h Connectivity Check -> Checking Router Wi-Fi");
        Serial.println(F("[ROUTER_1H] 1h interval reached -> Checking Router STA connection..."));
        WiFi.setAutoReconnect(true);
        WiFi.setOutputPower(18.5f);
        WiFi.begin(wc.staSsid, wc.staPass);
      }
    }
    return;
  }

  static bool s_appliedConnectedTx = false;
  if (_staPaused || !s_appliedConnectedTx) {
    _staPaused = false;
    s_appliedConnectedTx = true;
    stateManager.applyWifiTxPower();
  }

  // Periodic 1-Hour Router Recovery when connected to Router AP but Vercel Internet Probe failed 3x
  if (_connectivityIssue && ((long)(now - _lastRouterRetryMs) >= (long)ROUTER_RECONNECT_INTERVAL_MS)) {
    _lastRouterRetryMs = now;
    WifiCredentials wc;
    storageDB.loadWifiCreds(wc);
    if (strlen(wc.staSsid) > 0 && strcmp(wc.staSsid, "Home_WiFi_Name") != 0) {
      stateManager.addSystemLog("ROUTER_1H", "1h Connectivity Check -> Re-associating Router Wi-Fi");
      Serial.println(F("[ROUTER_1H] Re-associating Router STA connection after 1h offline interval..."));
      WiFi.disconnect(false);
      delay(20);
      _staAttemptEndMs = now + 20000UL;
      WiFi.begin(wc.staSsid, wc.staPass);
      return;
    }
  }

  // Skip blocking Vercel HTTP probe while Local AP phone is browsing or when live MQTT is healthy (< 5m)
  bool apBusy = (WiFi.softAPgetStationNum() > 0);
  unsigned long probeGap = (_vercelFailCount > 0 && _vercelFailCount < 3)
    ? 10000UL
    : (_mqttConnected ? 300000UL : VERCEL_HEARTBEAT_INTERVAL_MS);
  if (!apBusy && (_lastVercelProbeMs == 0 || (now - _lastVercelProbeMs >= probeGap))) {
    _lastVercelProbeMs = now;
    probeVercelToken();
  }

  if (_mqttConnecting) {
    finishMqttConnack();
    return;
  }

  if (!_mqttConnected || !_tcp.connected()) {
    _mqttConnected = false;
    unsigned long retryInterval = apBusy ? 10000UL : 3500UL;
    if (_lastConnectAttemptMs == 0 || (now - _lastConnectAttemptMs >= retryInterval)) {
      _lastConnectAttemptMs = now;
      connectMqtt();
    }
    return;
  }

  // Receive real-time cloud commands / PINGRESP
  handleIncoming();

  // Keepalive ping every 15 seconds (comfortable margin inside 60s broker keepalive & 52s RX watchdog)
  if (now - _lastPingMs >= 15000UL) {
    _lastPingMs = now;
    sendPingReq();
  }

  // Half-open TCP / silent broker disconnect watchdog (>52s without any RX packet -> force clean reconnect)
  if (_mqttConnected && (now - _lastRxMs >= 52000UL)) {
    Serial.println(F("[CLOUD-MQTT] Keepalive RX timeout (52s) -> Reconnecting to broker..."));
    _mqttConnected = false;
    _tcp.stop();
    return;
  }

  // Broadcast suspicious activity alert to ALL phones immediately!
  if (stateManager.hasPendingAlert() && !_lastAlertSent) {
    _lastAlertSent = true;
    StaticJsonDocument<256> alertDoc;
    alertDoc["type"] = "SUSPICIOUS_TOUCH";
    alertDoc["message"] = stateManager.getPendingAlertMsg();
    alertDoc["dateStr"] = stateManager.getCurrentDateStr();
    alertDoc["sirenRemainingSec"] = stateManager.getSirenRemainingSec();
    alertDoc["epoch"] = stateManager.getCurrentEpoch();
    String alertPayload;
    serializeJson(alertDoc, alertPayload);
    String alertTopic = String(MQTT_TOPIC_PREFIX) + "/alerts";
    mqttPublish(alertTopic.c_str(), alertPayload, false);
    publishTelemetryNow();
    sendNtfyPushAlert(stateManager.getPendingAlertMsg());
  } else if (!stateManager.hasPendingAlert() && !stateManager.isSirenActive()) {
    _lastAlertSent = false;
  }

  // Publish telemetry on dirty state or every MQTT_SYNC_INTERVAL_MS
  if (stateManager.hasTelemetryDirty() || (now - _lastPublishMs >= MQTT_SYNC_INTERVAL_MS)) {
    _lastPublishMs = now;
    publishTelemetryNow();
  }
}
