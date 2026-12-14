#pragma once
#include <Arduino.h>
#include <ESP8266WebServer.h>
#include "config.h"

class WebServerAPI {
public:
  WebServerAPI();
  void begin();
  void handleClient();
  void setOtaServerEnabled(bool enabled);

private:
  ESP8266WebServer _server;
#if ENABLE_OTA_SERVER
  ESP8266WebServer _otaServer;
  bool _otaServerRunning;
#endif

  void setupRoutes();
  void sendJsonResponse(int code, const String& json);
  void sendJsonP(int code, PGM_P pgmJson);
  void sendError(int code, const String& message);
  void sendErrorP(int code, const __FlashStringHelper* msg);

  // Auth helper
  bool extractSessionUser(String& username, String& role);

  // Route Handlers
  void handleRoot();
  void handleCaptivePortal();
  void handleGetStatus();
  void handlePostConfig();
  void handlePostControl();
  void handleAuthLogin();
  void handleAuthRegister();
  void handleAuthResetPassword();
  void handleDeleteUser();
  void handleAddRelay();
  void handleUpdateRelay();
  void handleDeleteRelay();
  void handleNotFound();
};

extern WebServerAPI webServerAPI;

