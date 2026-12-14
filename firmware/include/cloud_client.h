#pragma once
#include <Arduino.h>
#include <WiFiClient.h>
#include "config.h"

class CloudClient {
public:
  CloudClient();
  void begin();
  void update();

  bool isConnected() const { return _mqttConnected; }
  const char* getActiveBroker() const { return _useFallback ? MQTT_BROKER_FALLBACK : MQTT_BROKER_PRIMARY; }
  void publishTelemetryNow(bool forceUsers = false);
  void stopForOta() { _tcp.stop(); _mqttConnected = false; _mqttConnecting = false; }
  bool hasConnectivityIssue() const { return _connectivityIssue; }
  uint8_t getVercelFailCount() const { return _vercelFailCount; }
  uint32_t getNextRouterRecoverySec() const;

private:
  WiFiClient _tcp;
  bool _mqttConnected;
  bool _mqttConnecting;
  bool _useFallback;
  bool _initialUsersPending;
  uint8_t _primaryFailCount;
  uint8_t _vercelFailCount;
  bool _connectivityIssue;
  bool _staPaused;
  unsigned long _staAttemptEndMs;
  unsigned long _mqttConnectStartMs;
  unsigned long _lastConnectAttemptMs;
  unsigned long _lastPublishMs;
  unsigned long _lastPingMs;
  unsigned long _lastRxMs;
  unsigned long _lastVercelProbeMs;
  unsigned long _lastRouterRetryMs;
  bool _lastAlertSent;

  bool connectMqtt();
  bool finishMqttConnack();
  void handleIncoming();
  void processCommandPayload(const String& payload);
  bool mqttPublish(const char* topic, const String& payload, bool retain);
  bool mqttSubscribe(const char* topic);
  void sendPingReq();
  void sendNtfyPushAlert(const char* msg);
  void probeVercelToken();
};

extern CloudClient cloudClient;
