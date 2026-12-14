#include "state_manager.h"
#include "cloud_client.h"
#include <ArduinoJson.h>
#include <ESP8266WiFi.h>
#include <LittleFS.h>
#include <time.h>

static const size_t AV_SERIAL_RING_SIZE = 768;
static char s_serialRing[AV_SERIAL_RING_SIZE];
static size_t s_serialHead = 0;
static bool s_serialWrapped = false;

void avSerialRingPush(uint8_t c) {
  if (c == '\r') return;
  if (c < 32 && c != '\n' && c != '\t') return;
  s_serialRing[s_serialHead] = (char)c;
  s_serialHead = (s_serialHead + 1) % AV_SERIAL_RING_SIZE;
  if (s_serialHead == 0) s_serialWrapped = true;
}

String avSerialRingRead() {
  String out;
  size_t len = s_serialWrapped ? AV_SERIAL_RING_SIZE : s_serialHead;
  out.reserve(len + 4);
  if (s_serialWrapped) {
    for (size_t i = s_serialHead; i < AV_SERIAL_RING_SIZE; i++) {
      out += s_serialRing[i];
    }
  }
  for (size_t i = 0; i < s_serialHead; i++) {
    out += s_serialRing[i];
  }
  return out;
}

#include "serial_capture.h"
AvSerialTee avSerial;

static const char* WEEKDAY_NAMES[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char* MONTH_NAMES[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};

StateManager stateManager;

StateManager::StateManager() : 
  _relayCount(1),
  _lastTouchReading(false),
  _lastDebounceTime(0),
  _touchTriggered(false),
  _sirenActive(false),
  _sirenStartMillis(0),
  _sirenLastToggleMillis(0),
  _sirenPitchHigh(false),
  _chimeMode(0),
  _chimeStep(0),
  _chimeNextMs(0),
  _hasPendingAlert(false),
  _lastPersistMillis(0),
  _persistPending(false),
  _persistDueMs(0),
  _uptimeSeconds(0),
  _timeSynced(false),
  _currentEpoch(0),
  _tzOffsetSec(19800),
  _targetEndEpoch(0),
  _savedLockoutEndEpoch(0),
  _sundayScheduleEnabled(true),
  _isExtraTimeSession(false),
  _extraTimeRemainingSec(0),
  _extraTimeTotalSec(0),
  _weeklyExtraMinutes(0),
  _telemetryDirty(false),
  _autoSchedEnabled(false),
  _autoSchedDay(-1),
  _autoSchedHour(22),
  _autoSchedMin(0),
  _autoSchedStopHour(5),
  _autoSchedStopMin(0),
  _autoSchedStartEpoch(0),
  _autoSchedEndEpoch(0),
  _lastAutoTrigMinute(0),
  _lastAutoStopMinute(0),
  _sundayChargedSec(0),
  _sundayWindowEpoch(0),
  _weeklyExtraUsedSec(0),
  _sundayPendingExt(false),
  _phoneSyncedOnce(false),
  _wifiRangeLevel(WIFI_RANGE_DEFAULT_LEVEL),
  _pendingWifiTxApplyMs(0),
  _pendingWifiTxApply(false),
  _pendingUnsyncedCycles(0),
  _logCount(0),
  _ackVerified(false),
  _otaPort500Enabled(OTA_PORT_500_DEFAULT),
  _otaInProgress(false),
  _ntpVerified(false),
  _buzzerSilentMode(false),
  _isPowerBankSession(false),
  _autoSchedDurationSec(0),
  _wdtFeedCount(0),
  _wdtRecoveries(0),
  _minFreeHeap(81920),
  _wifiDownSinceMs(0),
  _lowHeapSinceMs(0)
{
  _pendingUnsyncedAuthor[0] = '\0';
  strncpy(_timeSource, "WAIT_SYNC", sizeof(_timeSource) - 1);
  _timeSource[sizeof(_timeSource) - 1] = '\0';
  memset(_relays, 0, sizeof(_relays));
  _alertMsg[0] = '\0';
  strncpy(_extraGrantedBy, "Yash_Gajjar", sizeof(_extraGrantedBy) - 1);
  _extraGrantedBy[sizeof(_extraGrantedBy) - 1] = '\0';
  strncpy(_extraReason, "Out of Battery Emergency", sizeof(_extraReason) - 1);
  _extraReason[sizeof(_extraReason) - 1] = '\0';
  strncpy(_scheduleNote, ENABLE_LOCKDOWN_COOLDOWN ? "Waiting for Phone Date & Time Sync" : "Ready (Lockdown Disabled - ON/OFF Allowed)", sizeof(_scheduleNote) - 1);
  _scheduleNote[sizeof(_scheduleNote) - 1] = '\0';

  // Initialize Primary Relay 1 (LOCKDOWN is commented/disabled by default so user can test/toggle freely)
  _relays[0].id = 1;
  strncpy(_relays[0].name, "Relay 1 (Main)", sizeof(_relays[0].name) - 1);
  _relays[0].pin = PIN_RELAY;
  _relays[0].activeLevel = RELAY_ACTIVE_LEVEL;
  _relays[0].onHours = DEFAULT_ON_HOURS;
  _relays[0].lockoutDays = DEFAULT_LOCKOUT_DAYS;
  _relays[0].enabled = true;
#if ENABLE_LOCKDOWN_COOLDOWN
  _relays[0].mode = MODE_LOCKOUT;
  _relays[0].totalLockoutSec = (uint32_t)(DEFAULT_LOCKOUT_DAYS * 86400.0f);
  _relays[0].lockoutRemainingSec = _relays[0].totalLockoutSec;
#else
  _relays[0].mode = MODE_IDLE;
  _relays[0].totalLockoutSec = 0;
  _relays[0].lockoutRemainingSec = 0;
#endif
  _relays[0].onRemainingSec = 0;
  _relays[0].totalOnSec = (uint32_t)(DEFAULT_ON_HOURS * 3600.0f);
  _relays[0].relayActive = false;

  for (int i = 1; i < MAX_RELAYS; i++) {
    _relays[i].id = (uint8_t)(i + 1);
    _relays[i].pin = -1;
    _relays[i].enabled = false;
  }
}

void StateManager::soundHazardAlarm(bool starting) {
  if (_buzzerSilentMode) { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); return; }
  if (_sirenActive) return;
  pinMode(PIN_BUZZER, OUTPUT);
  _chimeMode = starting ? 1 : 2;
  _chimeStep = 0;
  _chimeNextMs = millis();
  tone(PIN_BUZZER, starting ? 2400 : 2600);
}

void StateManager::soundBuzzer(bool turningOn) {
  soundHazardAlarm(turningOn);
}

void StateManager::soundAckBuzzer() {
  if (_buzzerSilentMode) { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); return; }
  if (_sirenActive) return;
  pinMode(PIN_BUZZER, OUTPUT);
  _chimeMode = 3;
  _chimeStep = 0;
  _chimeNextMs = millis();
  tone(PIN_BUZZER, 2000);
}

void StateManager::soundOtaOkBeeps(bool blocking) {
  if (_buzzerSilentMode) { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); return; }
  pinMode(PIN_BUZZER, OUTPUT);
  if (blocking) {
    // 3 crisp OK beeps before reboot
    const int freqs[] = {2200, 2500, 2800};
    for (int i = 0; i < 3; i++) {
      tone(PIN_BUZZER, freqs[i]);
      delay(110);
      noTone(PIN_BUZZER);
      delay(70);
    }
    digitalWrite(PIN_BUZZER, LOW);
    return;
  }
  _sirenActive = false;
  _chimeMode = 3;
  _chimeStep = 0;
  _chimeNextMs = millis();
  tone(PIN_BUZZER, 2200);
}

void StateManager::soundOtaFailBeeps(bool blocking) {
  if (_buzzerSilentMode) { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); return; }
  pinMode(PIN_BUZZER, OUTPUT);
  if (blocking) {
    // 2 long low beeps for OTA fail
    for (int i = 0; i < 2; i++) {
      tone(PIN_BUZZER, 900);
      delay(550);
      noTone(PIN_BUZZER);
      delay(220);
    }
    digitalWrite(PIN_BUZZER, LOW);
    return;
  }
  _sirenActive = false;
  _chimeMode = 4;
  _chimeStep = 0;
  _chimeNextMs = millis();
  tone(PIN_BUZZER, 900);
}

void StateManager::soundDroneStartupTune() {
  if (_buzzerSilentMode) { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); ESP.wdtFeed(); return; }
  pinMode(PIN_BUZZER, OUTPUT);
  // Drone ESC + Flight Controller Startup Chime:
  // Part 1: Fast ascending ESC initialization triad (C5 -> E5 -> G5)
  const int escNotes[] = {523, 659, 784};
  for (int i = 0; i < 3; i++) {
    tone(PIN_BUZZER, escNotes[i]);
    delay(85);
    noTone(PIN_BUZZER);
    delay(25);
  }
  delay(110);

  // Part 2: High Flight Controller Armed / Telemetry Ready melody (C6 -> E6 -> G6 -> C7 double chirp)
  tone(PIN_BUZZER, 1047); delay(95); noTone(PIN_BUZZER); delay(20);
  tone(PIN_BUZZER, 1319); delay(95); noTone(PIN_BUZZER); delay(20);
  tone(PIN_BUZZER, 1568); delay(125); noTone(PIN_BUZZER); delay(65);
  tone(PIN_BUZZER, 2093); delay(90); noTone(PIN_BUZZER); delay(55);
  tone(PIN_BUZZER, 2093); delay(180);
  noTone(PIN_BUZZER);
  digitalWrite(PIN_BUZZER, LOW);
  ESP.wdtFeed();
}

void StateManager::triggerSuspiciousAlarm() {
  _hasPendingAlert = true;
  _telemetryDirty = true;
  storageDB.recordSuspiciousTouch();
  snprintf(_alertMsg, sizeof(_alertMsg), "LOCKDOWN D2 TOUCH PRESSED! 10s Siren Alert (%s)", getCurrentDateStr().c_str());
  addSystemLog("SUSPICIOUS_TOUCH", _alertMsg);
  if (_buzzerSilentMode) {
    _sirenActive = false;
    noTone(PIN_BUZZER);
    digitalWrite(PIN_BUZZER, LOW);
    Serial.println(F("[SIREN] Tamper logged silently (Silent Mode ON)."));
    return;
  }
  pinMode(PIN_BUZZER, OUTPUT);
  _sirenActive = true;
  _sirenStartMillis = millis();
  _sirenLastToggleMillis = millis();
  _sirenPitchHigh = true;
  tone(PIN_BUZZER, 2500);
  Serial.println(F("[SIREN] 10-Second Lockdown Touch Alarm ACTIVATED! (SoftAP remains online)"));
}

void StateManager::stopSiren() {
  if (_sirenActive) {
    _sirenActive = false;
    _telemetryDirty = true;
    noTone(PIN_BUZZER);
    digitalWrite(PIN_BUZZER, LOW);
    Serial.println(F("[SIREN] Siren stopped."));
    addSystemLog("SIREN", "10s Lockdown Touch Siren silenced.");
  }
}

uint32_t StateManager::getSirenRemainingSec() const {
  if (!_sirenActive) return 0;
  unsigned long elapsed = millis() - _sirenStartMillis;
  if (elapsed >= SIREN_DURATION_MS) return 0;
  return (uint32_t)((SIREN_DURATION_MS - elapsed) / 1000);
}

void StateManager::updateSiren() {
  unsigned long currentMillis = millis();
  if (_sirenActive) {
    if (currentMillis - _sirenStartMillis >= SIREN_DURATION_MS) {
      stopSiren();
      return;
    }
    if (currentMillis - _sirenLastToggleMillis >= 250) {
      _sirenLastToggleMillis = currentMillis;
      _sirenPitchHigh = !_sirenPitchHigh;
      tone(PIN_BUZZER, _sirenPitchHigh ? 2500 : 1200);
    }
    return;
  }

  // Flush deferred LittleFS flash writes & TX power changes outside HTTP handlers so SoftAP stays fast
  if (_pendingWifiTxApply && (long)(currentMillis - _pendingWifiTxApplyMs) >= 0) {
    _pendingWifiTxApply = false;
    applyWifiTxPower();
  }
  if (_persistPending && (long)(currentMillis - _persistDueMs) >= 0) {
    _persistPending = false;
    _lastPersistMillis = currentMillis;
    persistAllRelays();
  }

  // Non-blocking multi-tone chimes (keeps SoftAP HTTP instant with 0ms delay!)
  if (_chimeMode == 0 || (long)(currentMillis - _chimeNextMs) < 0) return;

  if (_chimeMode == 1 || _chimeMode == 2) {
    bool startFlag = (_chimeMode == 1);
    uint8_t sub = _chimeStep % 3;
    if (_chimeStep >= 9) {
      noTone(PIN_BUZZER);
      digitalWrite(PIN_BUZZER, LOW);
      _chimeMode = 0;
      return;
    }
    if (sub == 0) {
      tone(PIN_BUZZER, startFlag ? 2400 : 2600);
      _chimeNextMs = currentMillis + 120;
    } else if (sub == 1) {
      tone(PIN_BUZZER, startFlag ? 1400 : 1200);
      _chimeNextMs = currentMillis + 120;
    } else {
      noTone(PIN_BUZZER);
      digitalWrite(PIN_BUZZER, LOW);
      _chimeNextMs = currentMillis + 80;
    }
    _chimeStep++;
  } else if (_chimeMode == 3) {
    static const int ackFreqs[] = {2000, 0, 2400, 0, 2800};
    static const uint16_t ackDur[] = {85, 50, 85, 50, 120};
    if (_chimeStep >= 5) {
      noTone(PIN_BUZZER);
      digitalWrite(PIN_BUZZER, LOW);
      _chimeMode = 0;
      return;
    }
    if (ackFreqs[_chimeStep] > 0) tone(PIN_BUZZER, ackFreqs[_chimeStep]);
    else { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); }
    _chimeNextMs = currentMillis + ackDur[_chimeStep];
    _chimeStep++;
  } else if (_chimeMode == 4) {
    // 2 long low beeps for OTA failure / error
    static const int failFreqs[] = {900, 0, 900};
    static const uint16_t failDur[] = {550, 220, 550};
    if (_chimeStep >= 3) {
      noTone(PIN_BUZZER);
      digitalWrite(PIN_BUZZER, LOW);
      _chimeMode = 0;
      return;
    }
    if (failFreqs[_chimeStep] > 0) tone(PIN_BUZZER, failFreqs[_chimeStep]);
    else { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); }
    _chimeNextMs = currentMillis + failDur[_chimeStep];
    _chimeStep++;
  }
}

static void sanitizeLogText(const char* src, char* dst, size_t maxLen) {
  if (!dst || maxLen == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  size_t j = 0;
  for (size_t i = 0; src[i] != '\0' && j + 1 < maxLen; i++) {
    unsigned char c = (unsigned char)src[i];
    if (c >= 32 && c <= 126 && c != '"' && c != '\\') {
      dst[j++] = (char)c;
    } else if (c == '"' || c == '\\') {
      dst[j++] = '\'';
    }
  }
  dst[j] = '\0';
}

void StateManager::addSystemLog(const char* tag, const char* msg) {
  if (!tag || !msg) return;
  if (_logCount < MAX_SYSTEM_LOGS) {
    _systemLogs[_logCount].uptime = _uptimeSeconds;
    sanitizeLogText(tag, _systemLogs[_logCount].tag, sizeof(_systemLogs[_logCount].tag));
    sanitizeLogText(msg, _systemLogs[_logCount].msg, sizeof(_systemLogs[_logCount].msg));
    _logCount++;
  } else {
    for (int i = 0; i < MAX_SYSTEM_LOGS - 1; i++) {
      _systemLogs[i] = _systemLogs[i + 1];
    }
    _systemLogs[MAX_SYSTEM_LOGS - 1].uptime = _uptimeSeconds;
    sanitizeLogText(tag, _systemLogs[MAX_SYSTEM_LOGS - 1].tag, sizeof(_systemLogs[MAX_SYSTEM_LOGS - 1].tag));
    sanitizeLogText(msg, _systemLogs[MAX_SYSTEM_LOGS - 1].msg, sizeof(_systemLogs[MAX_SYSTEM_LOGS - 1].msg));
  }
  Serial.printf_P(PSTR("[SYSLOG][%s] %s\n"), tag, msg);
}

void StateManager::begin() {
  // Record device boot in wireless/system event log
  addSystemLog("RESTART", (String("Boot reason: ") + ESP.getResetReason()).c_str());

  // Initialize Buzzer on D8 (GPIO15)
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);

  // Initialize Touch Sensor
  pinMode(PIN_TOUCH, INPUT);

  // Restore saved Date/Time, Extra Time Bank & Sunday-to-Sunday Schedule targets from LittleFS
  ScheduleTimeStore sched;
  bool hasSavedSchedule = storageDB.loadScheduleTime(sched);
  if (hasSavedSchedule) {
    _tzOffsetSec = sched.tzOffsetSec;
    _targetEndEpoch = sched.targetEndEpoch;
    _savedLockoutEndEpoch = sched.savedLockoutEndEpoch;
    _sundayScheduleEnabled = sched.sundayScheduleEnabled;
    _extraTimeRemainingSec = sched.extraTimeRemainingSec;
    _extraTimeTotalSec = sched.extraTimeTotalSec;
    _weeklyExtraMinutes = sched.weeklyExtraMinutes;
    strncpy(_extraGrantedBy, sched.extraGrantedBy, sizeof(_extraGrantedBy) - 1);
    _extraGrantedBy[sizeof(_extraGrantedBy) - 1] = '\0';
    strncpy(_extraReason, sched.extraReason, sizeof(_extraReason) - 1);
    _extraReason[sizeof(_extraReason) - 1] = '\0';
    _autoSchedEnabled = sched.autoSchedEnabled;
    _autoSchedDay = sched.autoSchedDay;
    _autoSchedHour = sched.autoSchedHour;
    _autoSchedMin = sched.autoSchedMin;
    _autoSchedStopHour = (sched.autoSchedStopHour < 24) ? sched.autoSchedStopHour : 5;
    _autoSchedStopMin = (sched.autoSchedStopMin < 60) ? sched.autoSchedStopMin : 0;
    _autoSchedStartEpoch = sched.autoSchedStartEpoch;
    _autoSchedEndEpoch = sched.autoSchedEndEpoch;
    _sundayChargedSec = sched.sundayChargedSec;
    _sundayWindowEpoch = sched.sundayWindowEpoch;
    _weeklyExtraUsedSec = sched.weeklyExtraUsedSec;
    _weeklyExtraMinutes = _weeklyExtraUsedSec / 60UL;
    if (sched.lastKnownEpoch > 1700000000UL) {
      addSystemLog("CLOCK_WAIT", "Restored flash schedule. Waiting for Phone/NTP Date & Time sync...");
    }
    if (_extraTimeRemainingSec > 0) {
      addSystemLog("EXTRA_BANK", (String("Restored Extra Time Bank: ") + (_extraTimeRemainingSec / 60) + " min ready for D2 Touch").c_str());
    }
  } else {
    addSystemLog("CLOCK_WAIT", "First boot: Waiting for Phone App connection to sync Date & Time.");
  }

  // Request background SNTP as backup when WiFi internet is connected
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");

  // Restore persisted Admin Port 500 OTA toggle, Wi-Fi Area Range Level (1..10) & Silent Mode from Flash
  SystemSettings bootCfg;
  storageDB.loadSettings(bootCfg);
  _otaPort500Enabled = bootCfg.otaPort500Enabled;
  _buzzerSilentMode = bootCfg.buzzerSilentMode;
  if (_buzzerSilentMode) {
    noTone(PIN_BUZZER);
    digitalWrite(PIN_BUZZER, LOW);
  }
  _wifiRangeLevel = (bootCfg.wifiRangeLevel >= WIFI_RANGE_MIN_LEVEL && bootCfg.wifiRangeLevel <= WIFI_RANGE_MAX_LEVEL)
    ? bootCfg.wifiRangeLevel : WIFI_RANGE_DEFAULT_LEVEL;

  // Load relays from LittleFS or restore legacy settings
  if (!loadAllRelays()) {
    SystemSettings legacySettings;
    storageDB.loadSettings(legacySettings);
    _relays[0].onHours = legacySettings.onHours;
    _relays[0].lockoutDays = legacySettings.lockoutDays;

    PersistentState restoredState;
    if (storageDB.loadState(restoredState)) {
      _relays[0].mode = restoredState.mode;
      _relays[0].onRemainingSec = restoredState.onRemainingSec;
      _relays[0].lockoutRemainingSec = restoredState.lockoutRemainingSec;
      _relays[0].totalOnSec = restoredState.totalOnSec;
      _relays[0].totalLockoutSec = restoredState.totalLockoutSec;

      if (_relays[0].mode == MODE_RELAY_ON) {
        if (_relays[0].onRemainingSec > 0) {
          applyRelayHardware(0, true);
        } else {
          transitionRelayTo(0, MODE_LOCKOUT);
        }
      } else if (_relays[0].mode == MODE_LOCKOUT) {
        applyRelayHardware(0, false);
#if ENABLE_LOCKDOWN_COOLDOWN
        if (_relays[0].lockoutRemainingSec == 0) {
          transitionRelayTo(0, MODE_IDLE);
        }
#else
        /* Lockdown Mode commented out by default; restore READY state on boot */
        transitionRelayTo(0, MODE_IDLE);
#endif
      } else {
        applyRelayHardware(0, false);
      }
    } else {
#if ENABLE_LOCKDOWN_COOLDOWN
      // First-ever boot: start with relay OFF in Sunday-to-Sunday schedule wait until phone syncs Date/Time
      _relays[0].mode = MODE_LOCKOUT;
      _relays[0].totalLockoutSec = (uint32_t)(_relays[0].lockoutDays * 86400.0f);
      _relays[0].lockoutRemainingSec = _relays[0].totalLockoutSec;
#else
      /* Lockdown Mode commented out: first boot starts cleanly in IDLE (ON/OFF allowed) */
      _relays[0].mode = MODE_IDLE;
      _relays[0].totalLockoutSec = 0;
      _relays[0].lockoutRemainingSec = 0;
#endif
      applyRelayHardware(0, false);
    }
  } else {
    // Configure hardware pins for all restored channels and enforce consistent mode/timer invariants
    for (int i = 0; i < _relayCount; i++) {
      #if !ENABLE_LOCKDOWN_COOLDOWN
      if (_relays[i].mode == MODE_LOCKOUT) {
        _relays[i].mode = MODE_IDLE;
        _relays[i].lockoutRemainingSec = 0;
        _relays[i].relayActive = false;
      }
      #endif
      if (_relays[i].mode == MODE_RELAY_ON && _relays[i].onRemainingSec == 0) {
        transitionRelayTo(i, MODE_LOCKOUT);
      } else if (_relays[i].mode == MODE_LOCKOUT && _relays[i].lockoutRemainingSec == 0) {
        _relays[i].totalLockoutSec = (uint32_t)(_relays[i].lockoutDays * 86400.0f);
        if (_relays[i].totalLockoutSec < 60UL) _relays[i].totalLockoutSec = 7UL * 86400UL;
        _relays[i].lockoutRemainingSec = _relays[i].totalLockoutSec;
      } else if (_relays[i].mode == MODE_IDLE) {
        _relays[i].onRemainingSec = 0;
        _relays[i].lockoutRemainingSec = 0;
        _relays[i].relayActive = false;
      }
      if (_relays[i].enabled && _relays[i].pin >= 0) {
        pinMode(_relays[i].pin, OUTPUT);
        bool shouldBeActive = (_relays[i].mode == MODE_RELAY_ON && _relays[i].onRemainingSec > 0);
        _relays[i].relayActive = shouldBeActive;
        digitalWrite(_relays[i].pin, shouldBeActive ? _relays[i].activeLevel : (!_relays[i].activeLevel));
      }
    }
  }

  Serial.printf_P(PSTR("[STATE] Multi-Relay Manager online (%d configured relays). Buzzer initialized on D8.\n"), _relayCount);
}

void StateManager::applyRelayHardware(int index, bool active) {
  if (index < 0 || index >= _relayCount) return;
  bool prevState = _relays[index].relayActive;
  _relays[index].relayActive = active;

  if (_relays[index].pin >= 0) {
    pinMode(_relays[index].pin, OUTPUT);
    digitalWrite(_relays[index].pin, active ? _relays[index].activeLevel : (!_relays[index].activeLevel));
  }

  Serial.printf_P(PSTR("[HW] Relay %d (%s) Pin %d set to %s\n"), 
    _relays[index].id, _relays[index].name, _relays[index].pin, active ? "ENERGIZED (ON)" : "OFF");

  if (prevState != active) {
    soundHazardAlarm(active);
    addSystemLog("ALARM", active ? "Fire/Hazard Alarm 3x: Relay STARTED" : "Fire/Hazard Alarm 3x: Relay STOPPED");
  }
}

const char* StateManager::getModeString() const {
  return getRelayModeString(1);
}

const char* StateManager::getRelayModeString(uint8_t relayId) const {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId) {
      switch (_relays[i].mode) {
        case MODE_IDLE:     return "IDLE";
        case MODE_RELAY_ON: return "RELAY_ON";
        case MODE_LOCKOUT:  return "LOCKOUT";
        default:            return "UNKNOWN";
      }
    }
  }
  return "UNKNOWN";
}

static void formatLocalDateTime(uint32_t epoch, int32_t tzSec, char* outBuf, size_t len) {
  if (epoch < 1700000000UL) {
    strncpy(outBuf, "Unsynced (Wait Phone)", len - 1);
    outBuf[len - 1] = '\0';
    return;
  }
  time_t localT = (time_t)(epoch + tzSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);
  snprintf(outBuf, len, "%04d-%02d-%02d %02d:%02d",
    tmVal.tm_year + 1900, tmVal.tm_mon + 1, tmVal.tm_mday, tmVal.tm_hour, tmVal.tm_min);
}

static void formatLocalYmd(uint32_t epoch, int32_t tzSec, char* outBuf, size_t len) {
  if (epoch < 1700000000UL || !outBuf || len < 11) {
    if (outBuf && len > 0) outBuf[0] = '\0';
    return;
  }
  time_t localT = (time_t)(epoch + tzSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);
  snprintf(outBuf, len, "%04d-%02d-%02d", tmVal.tm_year + 1900, tmVal.tm_mon + 1, tmVal.tm_mday);
}

static void formatLocalMonthYear(uint32_t epoch, int32_t tzSec, char* outBuf, size_t len) {
  if (epoch < 1700000000UL) {
    strncpy(outBuf, "December 2026", len - 1);
    outBuf[len - 1] = '\0';
    return;
  }
  time_t localT = (time_t)(epoch + tzSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);
  snprintf(outBuf, len, "%s %04d", MONTH_NAMES[tmVal.tm_mon % 12], tmVal.tm_year + 1900);
}

String StateManager::getCurrentDateStr() const {
  char buf[28];
  formatLocalDateTime(_currentEpoch, _tzOffsetSec, buf, sizeof(buf));
  return String(buf);
}

String StateManager::getDayOfWeekName() const {
  if (!_timeSynced || _currentEpoch < 1700000000UL) return String("Waiting Sync");
  time_t localT = (time_t)(_currentEpoch + _tzOffsetSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);
  return String(WEEKDAY_NAMES[tmVal.tm_wday % 7]);
}

uint32_t StateManager::computeNextSundayEpoch(uint32_t nowEpoch, int32_t tzOffsetSec, bool forceNextWeek) const {
  time_t localT = (time_t)(nowEpoch + tzOffsetSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);

  // Days until coming Sunday (wday: 0=Sun, 1=Mon, ..., 5=Fri, 6=Sat)
  int daysToSunday = (7 - tmVal.tm_wday) % 7;
  if (daysToSunday == 0 && forceNextWeek) {
    daysToSunday = 7;
  }
  uint32_t secIntoToday = (uint32_t)(tmVal.tm_hour * 3600 + tmVal.tm_min * 60 + tmVal.tm_sec);
  uint32_t nextSunLocal = (uint32_t)localT - secIntoToday + (uint32_t)(daysToSunday * 86400UL);
  if (nextSunLocal <= (uint32_t)localT && forceNextWeek) {
    nextSunLocal += 7UL * 86400UL;
  }
  return (uint32_t)((int64_t)nextSunLocal - tzOffsetSec);
}

void StateManager::setSundayScheduleEnabled(bool enabled) {
  _sundayScheduleEnabled = enabled;
  _telemetryDirty = true;
#if ENABLE_LOCKDOWN_COOLDOWN
  if (_timeSynced && _relays[0].mode == MODE_LOCKOUT) {
    if (enabled) {
      uint32_t nextSun = computeNextSundayEpoch(_currentEpoch, _tzOffsetSec, true);
      _targetEndEpoch = nextSun;
      _relays[0].lockoutRemainingSec = (nextSun > _currentEpoch) ? (nextSun - _currentEpoch) : 0;
      _relays[0].totalLockoutSec = 7UL * 86400UL;
      snprintf(_scheduleNote, sizeof(_scheduleNote), "Fixed Sunday-to-Sunday rule active");
    }
  }
#endif
  markPersistPending();
}

void StateManager::setAutoSchedule(bool enabled, int8_t day, uint8_t hour, uint8_t minute, uint8_t stopHour, uint8_t stopMin, uint32_t startEpoch, uint32_t endEpoch) {
  _autoSchedEnabled = enabled;
  _autoSchedDay = (day >= -1 && day <= 6) ? day : -1;
  _autoSchedHour = (hour < 24) ? hour : 22;
  _autoSchedMin = (minute < 60) ? minute : 0;
  _autoSchedStartEpoch = (startEpoch > 1700000000UL) ? startEpoch : 0;
  _autoSchedEndEpoch = (endEpoch > _autoSchedStartEpoch) ? endEpoch : 0;

  if (_autoSchedStartEpoch > 0 && _autoSchedEndEpoch > _autoSchedStartEpoch) {
    time_t sLocal = (time_t)(_autoSchedStartEpoch + _tzOffsetSec);
    time_t eLocal = (time_t)(_autoSchedEndEpoch + _tzOffsetSec);
    struct tm tmS, tmE;
    gmtime_r(&sLocal, &tmS);
    gmtime_r(&eLocal, &tmE);
    _autoSchedDay = (int8_t)tmS.tm_wday;
    _autoSchedHour = (uint8_t)tmS.tm_hour;
    _autoSchedMin = (uint8_t)tmS.tm_min;
    _autoSchedStopHour = (uint8_t)tmE.tm_hour;
    _autoSchedStopMin = (uint8_t)tmE.tm_min;
    _autoSchedDurationSec = (uint32_t)(_autoSchedEndEpoch - _autoSchedStartEpoch);
    if (_autoSchedDurationSec < (uint32_t)(MIN_ON_HOURS * 3600.0f)) {
      _autoSchedDurationSec = (uint32_t)(MIN_ON_HOURS * 3600.0f);
    }
  } else if (stopHour < 24 && stopMin < 60) {
    _autoSchedStopHour = stopHour;
    _autoSchedStopMin = stopMin;
    int startMins = (int)_autoSchedHour * 60 + (int)_autoSchedMin;
    int endMins = (int)_autoSchedStopHour * 60 + (int)_autoSchedStopMin;
    int diffMins = endMins - startMins;
    if (diffMins <= 0) diffMins += 1440; // Wraps midnight cleanly
    _autoSchedDurationSec = (uint32_t)diffMins * 60UL;
    if (_autoSchedDurationSec < (uint32_t)(MIN_ON_HOURS * 3600.0f)) {
      _autoSchedDurationSec = (uint32_t)(MIN_ON_HOURS * 3600.0f);
    }
  }
  _telemetryDirty = true;
  if (_autoSchedEnabled) {
    float schedHrs = (_autoSchedDurationSec > 0) ? ((float)_autoSchedDurationSec / 3600.0f) : _relays[0].onHours;
    if (_autoSchedStartEpoch > 0 && _autoSchedEndEpoch > _autoSchedStartEpoch) {
      char bS[20], bE[20];
      formatLocalDateTime(_autoSchedStartEpoch, _tzOffsetSec, bS, sizeof(bS));
      formatLocalDateTime(_autoSchedEndEpoch, _tzOffsetSec, bE, sizeof(bE));
      snprintf(_scheduleNote, sizeof(_scheduleNote), "Date Sched: %s -> %s", bS, bE);
    } else {
      const char* dayLbl = (_autoSchedDay >= 0 && _autoSchedDay < 7) ? WEEKDAY_NAMES[_autoSchedDay] : "Daily";
      snprintf(_scheduleNote, sizeof(_scheduleNote), "Scheduled: %s %02u:%02u -> %02u:%02u (%.1fh)",
        dayLbl, _autoSchedHour, _autoSchedMin, _autoSchedStopHour, _autoSchedStopMin, schedHrs);
    }
    addSystemLog("SCHED_SET", _scheduleNote);
  } else {
    snprintf(_scheduleNote, sizeof(_scheduleNote), "Ready (Schedule Paused)");
  }
  markPersistPending();
}

uint32_t StateManager::getWeeklyQuotaSec() const {
  uint32_t weeklyQuota = (uint32_t)(DEFAULT_ON_HOURS * 3600.0f);
  if (_relays[0].onHours > 0.1f && _relays[0].onHours >= DEFAULT_ON_HOURS) {
    weeklyQuota = (uint32_t)(_relays[0].onHours * 3600.0f);
  }
  return (weeklyQuota > 0) ? weeklyQuota : 25200UL;
}

uint32_t StateManager::getWeeklyOverUsageSec() const {
  uint32_t q = getWeeklyQuotaSec();
  return (_sundayChargedSec > q) ? (_sundayChargedSec - q) : 0UL;
}

uint32_t StateManager::getPendingSundaySec() const {
  uint32_t weeklyQuota = getWeeklyQuotaSec();
  if (_sundayChargedSec >= weeklyQuota) return 0;
  return weeklyQuota - _sundayChargedSec;
}

void StateManager::recordAuthorActivity(const char* author, bool isTrigger) {
  const char* authName = (author && strlen(author) > 0) ? author : "System";
  if (!_timeSynced || _currentEpoch < 1700000000UL) {
    if (isTrigger) {
      if (_pendingUnsyncedCycles < 250) _pendingUnsyncedCycles++;
      strncpy(_pendingUnsyncedAuthor, authName, sizeof(_pendingUnsyncedAuthor) - 1);
      _pendingUnsyncedAuthor[sizeof(_pendingUnsyncedAuthor) - 1] = '\0';
    }
    return;
  }
  char ymd[12];
  formatLocalYmd(_currentEpoch, _tzOffsetSec, ymd, sizeof(ymd));
  if (ymd[0] == '2') {
    storageDB.recordDailyAccess(ymd, authName, isTrigger, 0, isWeeklyOverUsage());
  }
}

float StateManager::wifiRangeLevelToDbm(uint8_t level) {
  // Router-safe RF power scale (13.5 - 20.5 dBm): shrinks SoftAP area without starving STA router TCP/MQTT
  static const float kDbmTable[11] = {
    13.5f, 13.5f, 14.5f, 15.5f, 16.5f, 17.5f, 18.2f, 19.0f, 19.8f, 20.5f, 20.5f
  };
  if (level < WIFI_RANGE_MIN_LEVEL) level = WIFI_RANGE_MIN_LEVEL;
  if (level > WIFI_RANGE_MAX_LEVEL) level = WIFI_RANGE_MAX_LEVEL;
  return kDbmTable[level];
}

void StateManager::applyWifiTxPower() const {
  if (WiFi.getMode() != WIFI_OFF) {
    float dbm = getWifiTxPowerDbm();
    if (WiFi.status() != WL_CONNECTED && dbm < 17.5f) {
      dbm = 17.5f; // Ensure reliable router handshake before stepping down TX power
    }
    WiFi.setOutputPower(dbm);
  }
}

void StateManager::setWifiRangeLevel(uint8_t level, const char* source) {
  if (level < WIFI_RANGE_MIN_LEVEL) level = WIFI_RANGE_MIN_LEVEL;
  if (level > WIFI_RANGE_MAX_LEVEL) level = WIFI_RANGE_MAX_LEVEL;
  _wifiRangeLevel = level;
  // Defer RF TX power change by 90ms so HTTP POST response finishes reaching the phone without packet loss
  _pendingWifiTxApply = true;
  _pendingWifiTxApplyMs = millis() + 90UL;
  _telemetryDirty = true;

  SystemSettings s;
  storageDB.loadSettings(s);
  s.onHours = _relays[0].onHours;
  s.lockoutDays = _relays[0].lockoutDays;
  s.otaPort500Enabled = _otaPort500Enabled;
  s.wifiRangeLevel = _wifiRangeLevel;
  s.buzzerSilentMode = _buzzerSilentMode;
  storageDB.saveSettings(s);
  markPersistPending();

  float dbm = getWifiTxPowerDbm();
  Serial.printf_P(PSTR("[WIFI_RANGE] Range set to %u/10 (%.1f dBm) by %s\n"), _wifiRangeLevel, dbm, source ? source : "APP");
  addSystemLog("WIFI_RANGE", (String("Area ") + _wifiRangeLevel + "/10 (" + String(dbm, 1) + " dBm)").c_str());
}

void StateManager::safeRestart(const char* source) {
  addSystemLog("REBOOT", (String("Controlled ESP8266 restart requested by ") + (source ? source : "CMD")).c_str());
  persistAllRelays();
  Serial.printf_P(PSTR("[SYS] Safe Restart triggered by %s -> Rebooting...\n"), source ? source : "CMD");
  delay(80);
  ESP.restart();
}

void StateManager::safeShutdown(const char* source) {
  addSystemLog("SHUTDOWN", (String("Controlled Shutdown requested by ") + (source ? source : "CMD")).c_str());
  stopSiren();
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].enabled) {
      _relays[i].mode = MODE_IDLE;
      _relays[i].onRemainingSec = 0;
      _relays[i].lockoutRemainingSec = 0;
      applyRelayHardware(i, false);
    }
  }
  _targetEndEpoch = 0;
  persistAllRelays();
  Serial.printf_P(PSTR("[SYS] Safe Shutdown triggered by %s -> All relays OFF, Flash saved, entering DeepSleep...\n"),
    source ? source : "CMD");
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true);
  delay(80);
  ESP.deepSleep(0);
}

void StateManager::setOtaPort500Enabled(bool enabled) {
  _otaPort500Enabled = enabled;
  _telemetryDirty = true;
  SystemSettings s;
  storageDB.loadSettings(s);
  s.onHours = _relays[0].onHours;
  s.lockoutDays = _relays[0].lockoutDays;
  s.otaPort500Enabled = enabled;
  s.wifiRangeLevel = _wifiRangeLevel;
  s.buzzerSilentMode = _buzzerSilentMode;
  storageDB.saveSettings(s);
  addSystemLog("OTA_PORT", enabled ? "Admin ENABLED OTA Port 500" : "Admin DISABLED OTA Port 500");
}

void StateManager::setSilentMode(bool silent, const char* source) {
  _buzzerSilentMode = silent;
  _telemetryDirty = true;
  if (silent) {
    // Immediately silence any playing tone, chime, or siren
    _sirenActive = false;
    _chimeMode = 0;
    noTone(PIN_BUZZER);
    digitalWrite(PIN_BUZZER, LOW);
  }
  SystemSettings s;
  storageDB.loadSettings(s);
  s.onHours = _relays[0].onHours;
  s.lockoutDays = _relays[0].lockoutDays;
  s.otaPort500Enabled = _otaPort500Enabled;
  s.wifiRangeLevel = _wifiRangeLevel;
  s.buzzerSilentMode = _buzzerSilentMode;
  storageDB.saveSettings(s);
  markPersistPending();
  addSystemLog("SILENT_MODE", silent ? (String("Buzzer SILENT ON by ") + (source ? source : "APP")).c_str()
                                     : (String("Buzzer SOUND ON by ") + (source ? source : "APP")).c_str());
  Serial.printf_P(PSTR("[BUZZER] Silent Mode -> %s (%s)\n"), silent ? "MUTED" : "ACTIVE", source ? source : "APP");
}

void StateManager::updateWatchdog() {
  ESP.wdtFeed();
  _wdtFeedCount++;
  uint32_t heapNow = ESP.getFreeHeap();
  if (heapNow < _minFreeHeap) {
    _minFreeHeap = heapNow;
  }

  unsigned long nowMs = millis();
  // Software Heap Floor Monitor: log once per 60s if critically low without triggering disruptive reboots!
  // Hardware WDT (8s) handles actual freezes; CloudClient handles the 1-hour router connectivity check cleanly.
  if (heapNow < 3600U) {
    if (_lowHeapSinceMs == 0 || (nowMs - _lowHeapSinceMs) >= 60000UL) {
      _lowHeapSinceMs = nowMs;
      addSystemLog("WDT_HEAP", "Low heap warning (<3.6KB) -> throttling background polling cleanly");
    }
  } else {
    _lowHeapSinceMs = 0;
  }

  if (WiFi.status() == WL_CONNECTED) {
    _wifiDownSinceMs = 0;
  } else if (_wifiDownSinceMs == 0) {
    _wifiDownSinceMs = nowMs;
  }
}

void StateManager::syncDateTime(uint32_t epochSec, int32_t tzOffsetSec, const char* source) {
  if (epochSec < 1700000000UL) return;

  bool isNtp = (source && strstr(source, "NTP") != nullptr);
  // First priority = Wi-Fi NTP; never downgrade an already NTP-verified clock with phone fallback
  if (!isNtp && _ntpVerified) {
    _tzOffsetSec = tzOffsetSec;
    return;
  }
  // If ESP has no network and phone already synced once this boot (Req 3), ignore noisy automatic re-pushes unless explicit
  bool isAutoPhone = (!isNtp && source && strstr(source, "MANUAL") == nullptr && strstr(source, "APP") != nullptr);
  if (!isNtp && _phoneSyncedOnce && _timeSynced && isAutoPhone && (abs((int32_t)epochSec - (int32_t)_currentEpoch) < 120)) {
    return;
  }
  if (!isNtp) {
    _phoneSyncedOnce = true;
  }

  ScheduleTimeStore stored;
  bool hadStored = storageDB.loadScheduleTime(stored);

  bool firstSyncSinceBoot = !_timeSynced;
  if (!firstSyncSinceBoot && isNtp && !_ntpVerified) {
    int32_t delta = (int32_t)epochSec - (int32_t)_currentEpoch;
    if (abs(delta) > 4 && abs(delta) < 86400L * 30L) {
      if (_targetEndEpoch > 1700000000UL) _targetEndEpoch = (uint32_t)((int32_t)_targetEndEpoch + delta);
      if (_savedLockoutEndEpoch > 1700000000UL) _savedLockoutEndEpoch = (uint32_t)((int32_t)_savedLockoutEndEpoch + delta);
    }
  }

  _currentEpoch = epochSec;
  _tzOffsetSec = tzOffsetSec;
  _timeSynced = true;
  if (isNtp) {
    _ntpVerified = true;
    strncpy(_timeSource, "NTP_INTERNET", sizeof(_timeSource) - 1);
  } else {
    strncpy(_timeSource, "PHONE_AP_FALLBACK", sizeof(_timeSource) - 1);
  }
  _timeSource[sizeof(_timeSource) - 1] = '\0';
  _telemetryDirty = true;

  // Sync month rollover for month-end brief report
  char monthBuf[20];
  formatLocalMonthYear(_currentEpoch, _tzOffsetSec, monthBuf, sizeof(monthBuf));
  storageDB.checkMonthRollover(monthBuf);

  if (firstSyncSinceBoot) {
    addSystemLog("TIME_SYNC", (String("Clock synced by ") + source + ": " + getDayOfWeekName() + " " + getCurrentDateStr()).c_str());
    recalculateScheduleOnTimeSync(hadStored && stored.valid, stored.targetEndEpoch, stored.savedLockoutEndEpoch);
    if (_pendingUnsyncedCycles > 0) {
      char ymd[12];
      formatLocalYmd(_currentEpoch, _tzOffsetSec, ymd, sizeof(ymd));
      if (ymd[0] == '2') {
        const char* auth = (strlen(_pendingUnsyncedAuthor) > 0) ? _pendingUnsyncedAuthor : "System";
        while (_pendingUnsyncedCycles > 0) {
          storageDB.recordDailyAccess(ymd, auth, true, 0, isWeeklyOverUsage());
          _pendingUnsyncedCycles--;
        }
      }
      _pendingUnsyncedCycles = 0;
    }
  } else if (isNtp) {
    addSystemLog("NTP_UPG", (String("Internet NTP updated phone clock: ") + getCurrentDateStr()).c_str());
    if (strstr(_scheduleNote, "Waiting") != nullptr) {
      recalculateScheduleOnTimeSync(hadStored && stored.valid, stored.targetEndEpoch, stored.savedLockoutEndEpoch);
    }
  } else if (strstr(_scheduleNote, "Waiting") != nullptr) {
    recalculateScheduleOnTimeSync(hadStored && stored.valid, stored.targetEndEpoch, stored.savedLockoutEndEpoch);
  }
  markPersistPending();
}

void StateManager::tryNtpTimeSync() {
  if (_ntpVerified || WiFi.status() != WL_CONNECTED) return;
  time_t now = time(nullptr);
  if ((uint32_t)now > 1700000000UL) {
    syncDateTime((uint32_t)now, _tzOffsetSec, "NTP_INTERNET");
  }
}

static bool isValidSundayMidnightEpoch(uint32_t epochSec, int32_t tzOffsetSec) {
  if (epochSec < 1700000000UL) return false;
  time_t localT = (time_t)(epochSec + tzOffsetSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);
  return (tmVal.tm_wday == 0 && tmVal.tm_hour == 0 && tmVal.tm_min <= 1);
}

void StateManager::recalculateScheduleOnTimeSync(bool hadStoredSchedule, uint32_t storedTargetEnd, uint32_t storedSavedLockout) {
  time_t localT = (time_t)(_currentEpoch + _tzOffsetSec);
  struct tm tmVal;
  gmtime_r(&localT, &tmVal);
  int wday = tmVal.tm_wday; // 0=Sun .. 5=Fri .. 6=Sat

  if (_relays[0].mode == MODE_RELAY_ON) {
    if (hadStoredSchedule && storedTargetEnd > 1700000000UL) {
      if (_currentEpoch >= storedTargetEnd) {
        // ON window already completed while power was off!
        snprintf(_scheduleNote, sizeof(_scheduleNote), "Power-off exceeded 8h ON -> Moving to Sunday Cooldown");
        addSystemLog("SCHED", _scheduleNote);
        uint32_t nextDeadline = storedSavedLockout > 1700000000UL
          ? storedSavedLockout
          : computeNextSundayEpoch(_currentEpoch, _tzOffsetSec, wday == 0);
        if (_currentEpoch >= nextDeadline) {
          transitionRelayTo(0, MODE_IDLE);
        } else {
          _isExtraTimeSession = false;
          _savedLockoutEndEpoch = 0;
          _relays[0].mode = MODE_LOCKOUT;
          applyRelayHardware(0, false);
          _targetEndEpoch = nextDeadline;
          _relays[0].totalLockoutSec = 7UL * 86400UL;
          _relays[0].lockoutRemainingSec = nextDeadline - _currentEpoch;
        }
      } else {
        _targetEndEpoch = storedTargetEnd;
        _relays[0].onRemainingSec = storedTargetEnd - _currentEpoch;
        snprintf(_scheduleNote, sizeof(_scheduleNote), "Resumed active timer (%u min left)", _relays[0].onRemainingSec / 60);
      }
    } else {
      _targetEndEpoch = _currentEpoch + _relays[0].onRemainingSec;
    }
    return;
  }

    if (_relays[0].mode == MODE_LOCKOUT) {
    if (_sundayScheduleEnabled) {
      uint32_t nextSun = computeNextSundayEpoch(_currentEpoch, _tzOffsetSec, true);
      if (hadStoredSchedule && storedTargetEnd > 1700000000UL && isValidSundayMidnightEpoch(storedTargetEnd, _tzOffsetSec)) {
        // Only honor a stored Sunday deadline if it lies ahead OR strictly after the current week's Sunday anchor;
        // prevents a stale last-week Sunday epoch from unlocking Cooldown -> Green IDLE on Monday-Saturday!
        if (storedTargetEnd > _currentEpoch || storedTargetEnd > _sundayWindowEpoch) {
          nextSun = storedTargetEnd;
        }
      }
      if (_currentEpoch >= nextSun) {
        addSystemLog("SCHED_RESET", "Sunday 00:00 reached -> Unlocking Cooldown & Replenishing 7.0h Power Bank");
        transitionRelayTo(0, MODE_IDLE);
      } else {
        _targetEndEpoch = nextSun;
        _relays[0].totalLockoutSec = 7UL * 86400UL;
        _relays[0].lockoutRemainingSec = nextSun - _currentEpoch;
        uint32_t bankLeft = getPowerBankRemainingSec();
        if (bankLeft > 60UL) {
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Blue Cooldown Active • Bank Left: %uh %um",
            bankLeft / 3600UL, (bankLeft % 3600UL) / 60UL);
        } else {
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Blue Cooldown -> %ud %uh until Sunday",
            _relays[0].lockoutRemainingSec / 86400UL, (_relays[0].lockoutRemainingSec % 86400UL) / 3600UL);
        }
      }
      return;
    } else {
      _targetEndEpoch = _currentEpoch + _relays[0].lockoutRemainingSec;
    }
  } else {
    uint32_t remQuota = getPendingSundaySec();
    if (isWeeklyOverUsage()) {
      snprintf(_scheduleNote, sizeof(_scheduleNote), "OVER USAGE (+%.2fh beyond %.1fh) — Ready",
        getWeeklyOverUsageSec() / 3600.0f, getWeeklyQuotaSec() / 3600.0f);
    } else {
      snprintf(_scheduleNote, sizeof(_scheduleNote), "Ready (%s) — %.1fh weekly left",
        WEEKDAY_NAMES[wday], remQuota / 3600.0f);
    }
  }
}

bool StateManager::grantExtraTime(uint16_t minutes, const char* grantedBy, const char* reason) {
  if (minutes < 1 || minutes > 720) return false;
  uint32_t addSec = (uint32_t)minutes * 60UL;
  const char* adminName = (grantedBy && strlen(grantedBy) > 0) ? grantedBy : "Yash_Gajjar";
  const char* note = (reason && strlen(reason) > 0) ? reason : "Out of Battery Emergency";

  char monthBuf[20];
  formatLocalMonthYear(_currentEpoch, _tzOffsetSec, monthBuf, sizeof(monthBuf));
  String dateStr = getCurrentDateStr();
  storageDB.recordExtraTimeGrant(_currentEpoch, dateStr.c_str(), minutes, adminName, note, monthBuf);

  strncpy(_extraGrantedBy, adminName, sizeof(_extraGrantedBy) - 1);
  _extraGrantedBy[sizeof(_extraGrantedBy) - 1] = '\0';
  strncpy(_extraReason, note, sizeof(_extraReason) - 1);
  _extraReason[sizeof(_extraReason) - 1] = '\0';
  // NOTE: Do NOT add granted whole minutes upfront; extraHoursWeek / analytics count ONLY time actually used!

  // Req 2: Do NOT turn relay ON immediately! Bank extra time until user touches D2 or clicks Start!
  if (_relays[0].mode == MODE_RELAY_ON && _isExtraTimeSession) {
    // Already actively running an extra-time session -> top up live remaining seconds
    _extraTimeRemainingSec += addSec;
    _extraTimeTotalSec += addSec;
    _relays[0].onRemainingSec = _extraTimeRemainingSec;
    _relays[0].totalOnSec = _extraTimeTotalSec;
    if (_timeSynced && _targetEndEpoch > 0) _targetEndEpoch += addSec;
  } else {
    _extraTimeRemainingSec += addSec;
    if (_extraTimeTotalSec < _extraTimeRemainingSec) {
      _extraTimeTotalSec = _extraTimeRemainingSec;
    }
    snprintf(_scheduleNote, sizeof(_scheduleNote), "Extra Time Banked: +%.1fh (Touch D2 or App to Start)", _extraTimeRemainingSec / 3600.0f);
  }

  _telemetryDirty = true;
  addSystemLog("EXTRA_BANK", (String("Admin ") + adminName + " banked +" + String(minutes / 60.0f, 1) + "h (" + note + ") - Waiting user D2/Start").c_str());
  persistAllRelays();
  return true;
}

bool StateManager::triggerExtraTime(const char* source) {
  if (_extraTimeRemainingSec == 0) return false;
  if (_relays[0].mode == MODE_RELAY_ON) return false;

  // Preserve ongoing Sunday-to-Sunday lockout deadline so cooldown resumes cleanly afterwards
  if (_relays[0].mode == MODE_LOCKOUT) {
    if (_timeSynced && _targetEndEpoch > _currentEpoch) {
      _savedLockoutEndEpoch = _targetEndEpoch;
    } else if (_relays[0].lockoutRemainingSec > 0) {
      _savedLockoutEndEpoch = _timeSynced ? (_currentEpoch + _relays[0].lockoutRemainingSec) : _relays[0].lockoutRemainingSec;
    }
  }

  if (_extraTimeTotalSec < _extraTimeRemainingSec) {
    _extraTimeTotalSec = _extraTimeRemainingSec;
  }
  _isExtraTimeSession = true;
  _relays[0].mode = MODE_RELAY_ON;
  _relays[0].totalOnSec = _extraTimeTotalSec;
  _relays[0].onRemainingSec = _extraTimeRemainingSec;
  _targetEndEpoch = _timeSynced ? (_currentEpoch + _extraTimeRemainingSec) : 0;
  applyRelayHardware(0, true);
  storageDB.recordCycleTriggered();
  recordAuthorActivity(source ? source : "USER", true);

  _telemetryDirty = true;
  snprintf(_scheduleNote, sizeof(_scheduleNote), "Extra Time ON (%s): %.1fh left", source ? source : "USER", _extraTimeRemainingSec / 3600.0f);
  addSystemLog("EXTRA_START", (String("Extra Time STARTED by ") + (source ? source : "USER") + " (" + (_extraTimeRemainingSec / 60) + " min left)").c_str());
  persistAllRelays();
  return true;
}

bool StateManager::setExtraTime(uint16_t minutes, const char* adminBy) {
  if (minutes == 0) {
    return clearExtraTime(adminBy, true);
  }
  if (minutes > 720) return false;
  uint32_t newSec = (uint32_t)minutes * 60UL;
  const char* adminName = (adminBy && strlen(adminBy) > 0) ? adminBy : "Yash_Gajjar";

  _extraTimeRemainingSec = newSec;
  if (_relays[0].mode == MODE_RELAY_ON && _isExtraTimeSession) {
    _relays[0].onRemainingSec = newSec;
    if (_relays[0].totalOnSec < newSec) _relays[0].totalOnSec = newSec;
    if (_extraTimeTotalSec < newSec) _extraTimeTotalSec = newSec;
    if (_timeSynced) _targetEndEpoch = _currentEpoch + newSec;
    snprintf(_scheduleNote, sizeof(_scheduleNote), "Admin %s edited active Extra Time: %.2fh left", adminName, newSec / 3600.0f);
  } else {
    _extraTimeTotalSec = newSec;
    snprintf(_scheduleNote, sizeof(_scheduleNote), "Admin %s updated Extra Bank: %.2fh ready", adminName, newSec / 3600.0f);
  }

  _telemetryDirty = true;
  addSystemLog("EXTRA_EDIT", (String("Admin ") + adminName + " set Extra Time to " + String(minutes / 60.0f, 2) + "h").c_str());
  persistAllRelays();
  return true;
}

bool StateManager::clearExtraTime(const char* adminBy, bool stopActiveRelay) {
  const char* adminName = (adminBy && strlen(adminBy) > 0) ? adminBy : "Yash_Gajjar";
  _extraTimeRemainingSec = 0;
  _extraTimeTotalSec = 0;

  if (stopActiveRelay && _relays[0].mode == MODE_RELAY_ON) {
    _relays[0].onRemainingSec = 0;
    transitionRelayTo(0, MODE_LOCKOUT);
  } else {
    snprintf(_scheduleNote, sizeof(_scheduleNote), "Admin %s cleared Extra Bank", adminName);
    persistAllRelays();
  }

  _telemetryDirty = true;
  addSystemLog("EXTRA_CLEAR", (String("Admin ") + adminName + " stopped & cleared Extra Time immediately").c_str());
  return true;
}

bool StateManager::shouldReturnIdleOnManualStop(int index) const {
  (void)index;
  // Always transition to Blue Cooldown Timer immediately when any charging timer finishes or stops (Req 3).
  return !ENABLE_LOCKDOWN_COOLDOWN;
}

bool StateManager::triggerVirtualTouch(const char* source) {
  const char* src = (source && strlen(source) > 0) ? source : "APP_TOUCH";
  if (_relays[0].mode == MODE_RELAY_ON) {
    addSystemLog("APP_TOUCH", (String("Relay turned OFF via App Touch (") + src + ")").c_str());
    SystemMode targetMode = shouldReturnIdleOnManualStop(0) ? MODE_IDLE : MODE_LOCKOUT;
    transitionRelayTo(0, targetMode);
    return true;
  } else if (_relays[0].mode == MODE_LOCKOUT) {
    if (getPendingSundaySec() > 60UL) {
      return restartRelay(1, src);
    } else if (_extraTimeRemainingSec > 0) {
      return triggerExtraTime(src);
    }
  } else if (_relays[0].mode == MODE_IDLE) {
    addSystemLog("APP_TOUCH", (String("Relay STARTED via App Touch fallback (") + src + ")").c_str());
    return triggerRelay(1, src, nullptr);
  }
  return false;
}

void StateManager::transitionRelayTo(int index, SystemMode newMode) {
  if (index < 0 || index >= _relayCount) return;

  bool prevModeIsPowerBank = (index == 0) && _isPowerBankSession;
  SystemMode prevMode = _relays[index].mode;
  bool wasExtraSession = (index == 0) && _isExtraTimeSession;
  _relays[index].mode = newMode;
  _telemetryDirty = true;

  switch (newMode) {
    case MODE_IDLE:
      applyRelayHardware(index, false);
      _relays[index].onRemainingSec = 0;
      _relays[index].lockoutRemainingSec = 0;
      if (index == 0) {
        _isExtraTimeSession = false;
        _isPowerBankSession = false;
        _savedLockoutEndEpoch = 0;
        _targetEndEpoch = 0;
        if (prevMode == MODE_LOCKOUT) {
          _weeklyExtraMinutes = 0;
          _weeklyExtraUsedSec = 0;
        }
        if (index == 0 && prevMode == MODE_RELAY_ON) {
          storageDB.flushAnalyticsNow();
          storageDB.saveCalendar();
        }
        if (_sundayChargedSec >= 120 && getPendingSundaySec() > 60UL) {
          uint32_t remQuota = getPendingSundaySec();
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Paused (Ready to Restart — %uh %um quota left)",
            remQuota / 3600UL, (remQuota % 3600UL) / 60UL);
        } else {
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Cooldown Complete -> Switch ON/OFF Allowed");
        }
      }
      Serial.printf_P(PSTR("[STATE] Relay %d (%s) ---> Transitioned to IDLE (Ready for switch).\n"), 
        _relays[index].id, _relays[index].name);
      break;

    case MODE_RELAY_ON:
      _relays[index].totalOnSec = (uint32_t)(_relays[index].onHours * 3600.0f);
      _relays[index].onRemainingSec = _relays[index].totalOnSec;
      applyRelayHardware(index, true);
      if (prevMode != MODE_RELAY_ON) {
        storageDB.recordCycleTriggered();
      }
      if (index == 0) {
        _isExtraTimeSession = false;
        _isPowerBankSession = false;
        _targetEndEpoch = _timeSynced ? (_currentEpoch + _relays[index].totalOnSec) : 0;
        if (_timeSynced && _targetEndEpoch > 1700000000UL) {
          char endBuf[24];
          formatLocalDateTime(_targetEndEpoch, _tzOffsetSec, endBuf, sizeof(endBuf));
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Started (%.1fh) -> Ends %s", _relays[index].onHours, endBuf);
        } else {
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Relay ON for %.1fh countdown", _relays[index].onHours);
        }
      }
      Serial.printf_P(PSTR("[STATE] Relay %d (%s) ---> Transitioned to RELAY_ON for %u seconds (%.1f h).\n"), 
        _relays[index].id, _relays[index].name, _relays[index].totalOnSec, _relays[index].onHours);
      break;

    case MODE_LOCKOUT:
#if !ENABLE_LOCKDOWN_COOLDOWN
      /* Lockdown Cooldown commented out (ENABLE_LOCKDOWN_COOLDOWN == false):
         Stop/turn-off returns cleanly to MODE_IDLE so user can test/toggle freely without 7-day lockout. */
      if (index == 0 && wasExtraSession) {
        _extraTimeRemainingSec = (_relays[0].onRemainingSec > 0) ? _relays[0].onRemainingSec : 0;
        if (_extraTimeRemainingSec == 0) _extraTimeTotalSec = 0;
        _isExtraTimeSession = false;
      }
      _relays[index].mode = MODE_IDLE;
      applyRelayHardware(index, false);
      _relays[index].onRemainingSec = 0;
      _relays[index].lockoutRemainingSec = 0;
      if (index == 0) {
        _targetEndEpoch = 0;
        snprintf(_scheduleNote, sizeof(_scheduleNote), _autoSchedEnabled
          ? "Relay OFF -> Ready (Auto-Schedule Armed)"
          : "Relay OFF -> Ready (Lockdown Disabled)");
      }
      Serial.printf_P(PSTR("[STATE] Relay %d (%s) ---> Returned to IDLE (Lockdown commented/disabled).\n"),
        _relays[index].id, _relays[index].name);
      break;
#else
      if (index == 0 && (wasExtraSession || prevModeIsPowerBank)) {
        if (wasExtraSession) {
          // Req 3: If user stops extra time early (onRemainingSec > 0), save remaining; if expired (0), wipe clean!
          if (_relays[0].onRemainingSec > 0) {
            _extraTimeRemainingSec = _relays[0].onRemainingSec;
          } else {
            _extraTimeRemainingSec = 0;
            _extraTimeTotalSec = 0;
          }
          _isExtraTimeSession = false;
        }
        _isPowerBankSession = false;
      }
      applyRelayHardware(index, false);
      if (index == 0 && prevMode == MODE_RELAY_ON) {
        storageDB.flushAnalyticsNow();
        storageDB.saveCalendar();
      }
      if (index == 0 && (wasExtraSession || prevModeIsPowerBank) && _savedLockoutEndEpoch > 0) {
        if (_timeSynced && _savedLockoutEndEpoch > 1700000000UL) {
          uint32_t targetResume = _savedLockoutEndEpoch;
          if (_sundayScheduleEnabled && !isValidSundayMidnightEpoch(targetResume, _tzOffsetSec)) {
            targetResume = computeNextSundayEpoch(_currentEpoch, _tzOffsetSec, true);
          }
          if (_currentEpoch >= targetResume) {
            _savedLockoutEndEpoch = 0;
            transitionRelayTo(0, MODE_IDLE);
            return;
          }
          _targetEndEpoch = targetResume;
          _relays[0].totalLockoutSec = 7UL * 86400UL;
          _relays[0].lockoutRemainingSec = targetResume - _currentEpoch;
        } else {
          _relays[0].lockoutRemainingSec = _savedLockoutEndEpoch;
        }
        _savedLockoutEndEpoch = 0;
        if (_extraTimeRemainingSec > 0 && wasExtraSession) {
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Extra Paused: %um left in Bank -> Blue Cooldown", _extraTimeRemainingSec / 60);
        } else {
          uint32_t sunRem = getPendingSundaySec();
          snprintf(_scheduleNote, sizeof(_scheduleNote), sunRem > 60UL
            ? "Blue Cooldown -> Bank Left: %uh %um" : "Blue Cooldown Active until Sunday",
            sunRem / 3600UL, (sunRem % 3600UL) / 60UL);
        }
      } else {
        uint32_t lockSec = (uint32_t)(_relays[index].lockoutDays * 86400.0f);
        if (index == 0 && _sundayScheduleEnabled && _timeSynced) {
          uint32_t nextSun = computeNextSundayEpoch(_currentEpoch, _tzOffsetSec, true);
          _targetEndEpoch = nextSun;
          lockSec = (nextSun > _currentEpoch) ? (nextSun - _currentEpoch) : lockSec;
          _relays[index].totalLockoutSec = 7UL * 86400UL;
          _relays[index].lockoutRemainingSec = lockSec;
          uint32_t sunRem = getPendingSundaySec();
          if (sunRem > 60UL) {
            snprintf(_scheduleNote, sizeof(_scheduleNote), "Blue Cooldown • %uh %um Bank Left", sunRem / 3600UL, (sunRem % 3600UL) / 60UL);
          } else {
            snprintf(_scheduleNote, sizeof(_scheduleNote), "Locked until Next Sunday (%ud left)", lockSec / 86400UL);
          }
        } else {
          _relays[index].totalLockoutSec = lockSec;
          _relays[index].lockoutRemainingSec = lockSec;
          if (index == 0) {
            _targetEndEpoch = _timeSynced ? (_currentEpoch + lockSec) : 0;
          }
        }
      }
      Serial.printf_P(PSTR("[STATE] Relay %d (%s) ---> Transitioned to LOCKOUT/OFF for %u seconds.\n"), 
        _relays[index].id, _relays[index].name, _relays[index].lockoutRemainingSec);
#endif
      break;
  }

  // Defer LittleFS flash write by 250ms so HTTP POST /api/control responds in <5ms without AP stall
  markPersistPending();
}

void StateManager::handleTouchSensor() {
  int rawReading = digitalRead(PIN_TOUCH);
  bool isTouched = (rawReading == TOUCH_ACTIVE_LEVEL);

  if (isTouched != _lastTouchReading) {
    _lastDebounceTime = millis();
  }

  if ((millis() - _lastDebounceTime) > TOUCH_DEBOUNCE_MS) {
    if (isTouched && !_touchTriggered) {
      _touchTriggered = true;
      Serial.println(F("[TOUCH] Capacitive touch switch event detected on D2!"));

      if (_relays[0].mode == MODE_RELAY_ON) {
        if (_isExtraTimeSession) {
          Serial.printf("[TOUCH] D2 Switch: Stopping Extra Time early -> Saving %u sec to local bank!\n", _relays[0].onRemainingSec);
          addSystemLog("TOUCH", "D2 Switch: Extra Time paused & remaining time saved locally");
        } else {
          Serial.println(F("[TOUCH] D2 Switch: Relay is ON -> Turning Relay OFF & starting Cooldown Countdown!"));
          addSystemLog("TOUCH", "D2 Switch pressed: Relay turned OFF -> Cooldown started");
        }
        transitionRelayTo(0, MODE_LOCKOUT);
      } else if (_relays[0].mode == MODE_LOCKOUT) {
#if ENABLE_LOCKDOWN_COOLDOWN
        // If user still has remaining Sunday Power Bank OR Extra Time Bank, allow drawing only remaining balance!
        if (getPendingSundaySec() > 60UL) {
          Serial.printf("[TOUCH-BANK] D2 pressed with %u s Sunday Power Bank remaining -> Starting!\n", getPendingSundaySec());
          restartRelay(1, "TOUCH_D2");
        } else if (_extraTimeRemainingSec > 0) {
          Serial.printf("[TOUCH-EXTRA] User pressed D2 with %u sec Extra Time remaining -> Starting Relay ON locally!\n", _extraTimeRemainingSec);
          triggerExtraTime("TOUCH_D2");
        } else {
          // Req 4: Touch input disabled in lockdown -> 10s alarm + multi-phone alert while AP stays ON
          Serial.printf("[TOUCH-TAMPER] Disabled D2 button pressed in Lockdown (%u s left)! 10s Alarm + Alert!\n", 
            _relays[0].lockoutRemainingSec);
          triggerSuspiciousAlarm();
        }
#else
        /* Lockdown disabled: treat touch as normal toggle ON */
        transitionRelayTo(0, MODE_RELAY_ON);
        recordAuthorActivity("TOUCH_D2", true);
#endif
      } else if (_relays[0].mode == MODE_IDLE) {
        // Standard full charge cycle (7.0h default)
        Serial.println(F("[TOUCH] D2 Switch pressed: Starting Standard Charge Cycle!"));
        addSystemLog("TOUCH", "D2 Switch pressed: Starting Standard Relay ON Cycle");
        transitionRelayTo(0, MODE_RELAY_ON);
        recordAuthorActivity("TOUCH_D2", true);
      }
    } else if (!isTouched) {
      _touchTriggered = false;
    }
  }

  _lastTouchReading = isTouched;
}

void StateManager::tickOneSecond() {
  _uptimeSeconds++;
  if (_timeSynced) {
    _currentEpoch++;
  }
  // Priority 1 = Wi-Fi NTP: keep upgrading until _ntpVerified becomes true even if Phone AP synced earlier
  if (!_ntpVerified) {
    tryNtpTimeSync();
  }

  // Record runtime analytics & store cumulative ESP8266 energy consumption in Watt-hours (Wh)
  if (_relayCount > 0) {
    storageDB.recordStateSecond(_relays[0].relayActive);
    float txDbmNow = getWifiTxPowerDbm();
    float staMa = (WiFi.status() == WL_CONNECTED) ? (18.0f + txDbmNow * 2.2f) : 0.0f;
    float espMaTick = 68.0f + ((float)WiFi.softAPgetStationNum() * 12.0f) + staMa +
      (_relays[0].relayActive ? 44.0f : 0.0f) + (_sirenActive ? 28.0f : 0.0f);
    storageDB.recordEspWattSecond(3.30f * (espMaTick / 1000.0f));
  }

  // Automatic Schedule: Full Date+Time window OR Daily/Weekly HH:MM -> HH:MM fallback
  if (_autoSchedEnabled && _timeSynced && _relayCount > 0) {
    if (_autoSchedStartEpoch > 1700000000UL && _autoSchedEndEpoch > _autoSchedStartEpoch) {
      if (_relays[0].mode != MODE_RELAY_ON && _currentEpoch >= _autoSchedStartEpoch && _currentEpoch < _autoSchedEndEpoch) {
        uint32_t remSec = _autoSchedEndEpoch - _currentEpoch;
        addSystemLog("SCHED_RUN", "Date+Time schedule START hit -> Energizing Relay 1");
        if (_relays[0].mode == MODE_LOCKOUT) resetRelayLockout(1, "DATE_SCHEDULE");
        _relays[0].mode = MODE_IDLE;
        if (triggerRelay(1, "AUTO_SCHED")) {
          _relays[0].totalOnSec = (_autoSchedEndEpoch - _autoSchedStartEpoch);
          _relays[0].onRemainingSec = remSec;
          _targetEndEpoch = _autoSchedEndEpoch;
        }
      } else if (_relays[0].mode == MODE_RELAY_ON && _currentEpoch >= _autoSchedEndEpoch) {
        addSystemLog("SCHED_STOP", "Date+Time schedule END reached -> Stopping Relay 1");
        _autoSchedEnabled = false;
        _autoSchedStartEpoch = 0;
        _autoSchedEndEpoch = 0;
        cancelRelay(1, "SCHEDULE_END");
      } else if (_currentEpoch >= _autoSchedEndEpoch) {
        _autoSchedEnabled = false;
        _autoSchedStartEpoch = 0;
        _autoSchedEndEpoch = 0;
        markPersistPending();
      }
    } else {
      time_t localT = (time_t)(_currentEpoch + _tzOffsetSec);
      struct tm tmVal;
      gmtime_r(&localT, &tmVal);
      uint32_t minKey = (uint32_t)(_currentEpoch / 60UL);
      if (_relays[0].mode == MODE_IDLE || _relays[0].mode == MODE_LOCKOUT) {
        if (tmVal.tm_hour == _autoSchedHour && tmVal.tm_min == _autoSchedMin &&
            (_autoSchedDay == -1 || tmVal.tm_wday == _autoSchedDay) &&
            minKey != _lastAutoTrigMinute) {
          _lastAutoTrigMinute = minKey;
          addSystemLog("SCHED_RUN", "Scheduled START time hit -> Energizing Relay 1");
          if (_relays[0].mode == MODE_LOCKOUT) {
            resetRelayLockout(1, "SCHEDULE");
          }
          triggerRelay(1, "AUTO_SCHED");
        }
      } else if (_relays[0].mode == MODE_RELAY_ON) {
        if (tmVal.tm_hour == _autoSchedStopHour && tmVal.tm_min == _autoSchedStopMin &&
            minKey != _lastAutoStopMinute) {
          _lastAutoStopMinute = minKey;
          addSystemLog("SCHED_STOP", "Scheduled STOP time hit -> Stopping Relay 1");
          cancelRelay(1, "SCHEDULE_STOP");
        }
      }
    }
  }

  // Weekly 7h quota (usable any day Sun-Sat) + Used-Only Extra/Over-Usage counter + Daily Calendar runtime
  if (_relayCount > 0 && _relays[0].mode == MODE_RELAY_ON && _relays[0].relayActive && _isExtraTimeSession) {
    _weeklyExtraUsedSec++;
    _weeklyExtraMinutes = (_weeklyExtraUsedSec + 30UL) / 60UL;
    storageDB.recordExtraUsedSecond();
  }
  if (_timeSynced && _relayCount > 0) {
    time_t localT = (time_t)(_currentEpoch + _tzOffsetSec);
    struct tm tmVal;
    gmtime_r(&localT, &tmVal);
    uint32_t secIntoToday = (uint32_t)(tmVal.tm_hour * 3600 + tmVal.tm_min * 60 + tmVal.tm_sec);
    uint32_t weekSunStart = (uint32_t)_currentEpoch - secIntoToday - (uint32_t)(tmVal.tm_wday * 86400UL);
    if (_sundayWindowEpoch == 0 || weekSunStart > _sundayWindowEpoch + 3600UL) {
      _sundayWindowEpoch = weekSunStart;
      // Reconstruct current week usage from persistent DailyCalendar entries (>= this Sunday's YYYY-MM-DD)
      // so e.g. Monday 41m logged earlier always yields 7h - 41m = 6h 19m Bank Left cleanly!
      char sunYmd[12];
      formatLocalYmd(weekSunStart, _tzOffsetSec, sunYmd, sizeof(sunYmd));
      uint32_t calWeekSec = 0;
      uint32_t calWeekOver = 0;
      int calCnt = storageDB.getCalendarCount();
      for (int c = 0; c < calCnt; c++) {
        const DailyCalendarEntry* ce = storageDB.getCalendarEntry(c);
        if (ce && sunYmd[0] == '2' && strcmp(ce->dateStr, sunYmd) >= 0) {
          calWeekSec += ce->runSeconds;
          calWeekOver += ce->overSec;
        }
      }
      _sundayChargedSec = calWeekSec;
      _weeklyExtraUsedSec = calWeekOver;
      _weeklyExtraMinutes = (_weeklyExtraUsedSec + 30UL) / 60UL;
      _sundayPendingExt = (_sundayChargedSec > getWeeklyQuotaSec());
      _telemetryDirty = true;
    } else {
      // Ensure weekly counter never lags behind today's recorded calendar seconds
      uint32_t todaySec = getTodayChargedSec();
      if (todaySec > _sundayChargedSec) {
        _sundayChargedSec = todaySec;
      }
    }
    if (_relays[0].mode == MODE_RELAY_ON && _relays[0].relayActive) {
      _sundayChargedSec++;
      bool overNow = (_sundayChargedSec > getWeeklyQuotaSec());
      if (overNow) {
        if (!_sundayPendingExt) {
          _sundayPendingExt = true;
          addSystemLog("OVER_USAGE", "Weekly 7.0h quota exceeded -> Over-Usage Red Alert active");
          _telemetryDirty = true;
        }
        if (!_isExtraTimeSession) {
          _weeklyExtraUsedSec++;
          _weeklyExtraMinutes = (_weeklyExtraUsedSec + 30UL) / 60UL;
          storageDB.recordExtraUsedSecond();
        }
      }
      char ymdBuf[12];
      formatLocalYmd(_currentEpoch, _tzOffsetSec, ymdBuf, sizeof(ymdBuf));
      if (ymdBuf[0] == '2') {
        storageDB.recordDailyAccess(ymdBuf, nullptr, false, 1, overNow);
      }
      if ((_uptimeSeconds % 60) == 0) {
        storageDB.saveCalendar();
        storageDB.flushAnalyticsNow();
      }
    }
  }

  for (int i = 0; i < _relayCount; i++) {
    if (!_relays[i].enabled) continue;

    if (_relays[i].mode == MODE_RELAY_ON) {
      if (_relays[i].onRemainingSec > 0) {
        _relays[i].onRemainingSec--;
      }
      if (i == 0 && _isExtraTimeSession) {
        _extraTimeRemainingSec = _relays[0].onRemainingSec;
        if ((_extraTimeRemainingSec % 10) == 0) {
          persistAllRelays(); // Frequent local flash save during Extra Time (Req 4)
        }
      }
      if (_relays[i].onRemainingSec == 0) {
        SystemMode endMode = ENABLE_LOCKDOWN_COOLDOWN ? MODE_LOCKOUT : MODE_IDLE;
        Serial.printf("[TIMER] Relay %d (%s) active duty expired! Moving to %s.\n", 
          _relays[i].id, _relays[i].name, (endMode == MODE_LOCKOUT) ? "BLUE COOLDOWN" : "IDLE");
        storageDB.saveCalendar();
        addSystemLog("TIMER", _isExtraTimeSession ? "Extra Time Bank finished -> Blue Cooldown Started"
                                                   : (endMode == MODE_LOCKOUT ? "Timer finished -> Blue Cooldown Started" : "Charge cycle finished -> Ready"));
        transitionRelayTo(i, endMode);
        _persistPending = false;
        _lastPersistMillis = millis();
        persistAllRelays();
        if (cloudClient.isConnected() && ESP.getFreeHeap() > 9000) {
          cloudClient.publishTelemetryNow();
        }
      }
    } 
    else if (_relays[i].mode == MODE_LOCKOUT) {
      if (_relays[i].lockoutRemainingSec > 0) {
        _relays[i].lockoutRemainingSec--;
        if (_relays[i].lockoutRemainingSec == 0) {
          Serial.printf("[TIMER] Relay %d (%s) lockout/off period complete! Transitioning to IDLE.\n", 
            _relays[i].id, _relays[i].name);
          addSystemLog("TIMER", "Cooldown complete -> Switch UNLOCKED!");
          transitionRelayTo(i, MODE_IDLE);
        }
      } else if (_timeSynced) {
        if (i == 0 && _sundayScheduleEnabled) {
          uint32_t nextSun = computeNextSundayEpoch(_currentEpoch, _tzOffsetSec, true);
          if (_currentEpoch < nextSun) {
            _targetEndEpoch = nextSun;
            _relays[0].totalLockoutSec = 7UL * 86400UL;
            _relays[0].lockoutRemainingSec = nextSun - _currentEpoch;
          } else {
            transitionRelayTo(i, MODE_IDLE);
          }
        } else {
          transitionRelayTo(i, MODE_IDLE);
        }
      }
    }
  }

  if ((millis() - _lastPersistMillis >= PERSIST_INTERVAL_MS) &&
      ((_relayCount > 0 && _relays[0].mode == MODE_RELAY_ON) || _persistPending)) {
    _lastPersistMillis = millis();
    _persistPending = false;
    persistAllRelays();
  }
}

// Backward compatible primary methods
bool StateManager::triggerCycle(const char* source, const char* oneTimeToken) {
  return triggerRelay(1, source, oneTimeToken);
}

bool StateManager::cancelCycle(const char* source) {
  return cancelRelay(1, source);
}

bool StateManager::resetLockout(const char* source) {
  return resetRelayLockout(1, source);
}

bool StateManager::extendActiveTimer(uint32_t additionalSeconds) {
  return extendRelayTimer(1, additionalSeconds);
}

bool StateManager::updateTimers(float onHours, float lockoutDays) {
  if (onHours < MIN_ON_HOURS || onHours > MAX_ON_HOURS ||
      lockoutDays < MIN_LOCKOUT_DAYS || lockoutDays > MAX_LOCKOUT_DAYS) {
    return false;
  }
  _relays[0].onHours = onHours;
  _relays[0].lockoutDays = lockoutDays;
  persistAllRelays();
  return true;
}

// Multi-Relay Operations
const RelayChannel* StateManager::getRelay(int index) const {
  if (index >= 0 && index < _relayCount) return &_relays[index];
  return nullptr;
}

RelayChannel* StateManager::getRelayById(uint8_t id) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == id) return &_relays[i];
  }
  return nullptr;
}

bool StateManager::triggerRelay(uint8_t relayId, const char* source, const char* oneTimeToken) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId && _relays[i].enabled) {
      if (i == 0 && _relays[i].mode == MODE_LOCKOUT && (!oneTimeToken || strlen(oneTimeToken) == 0)) {
        if (getPendingSundaySec() > 60UL || _extraTimeRemainingSec > 0) {
          return restartRelay(relayId, source);
        }
      }
      if (_relays[i].mode != MODE_IDLE) {
        Serial.printf("[CMD] Cannot trigger Relay %d from %s: mode is %s\n", 
          relayId, source, getRelayModeString(relayId));
        return false;
      }
      if (oneTimeToken && strlen(oneTimeToken) > 0) {
        if (!storageDB.consumeOneTimeToken(oneTimeToken)) {
          Serial.println(F("[AUTH-L2] REJECTED: Invalid or expired 1-time token."));
          return false;
        }
      }
      Serial.printf("[CMD] Relay %d triggered by %s\n", relayId, source);
      transitionRelayTo(i, MODE_RELAY_ON);
      recordAuthorActivity(source, true);
      // Subtract used Sunday Power Bank hours cleanly without ever overwriting _relays[0].onHours!
      if (i == 0 && _sundayScheduleEnabled && _timeSynced && _sundayChargedSec >= 60UL) {
        uint32_t remQuota = getPendingSundaySec();
        if (remQuota >= 60UL && remQuota < _relays[0].onRemainingSec) {
          _relays[0].totalOnSec = getWeeklyQuotaSec();
          _relays[0].onRemainingSec = remQuota;
          _targetEndEpoch = _currentEpoch + remQuota;
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Power Bank Run: %uh %um left of %.1fh",
            remQuota / 3600UL, (remQuota % 3600UL) / 60UL, _relays[0].onHours);
        } else if (isWeeklyOverUsage()) {
          snprintf(_scheduleNote, sizeof(_scheduleNote), "OVER USAGE Active (+%.2fh beyond %.1fh)",
            getWeeklyOverUsageSec() / 3600.0f, getWeeklyQuotaSec() / 3600.0f);
        }
      }
      return true;
    }
  }
  return false;
}

bool StateManager::cancelRelay(uint8_t relayId, const char* source) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId && _relays[i].enabled) {
      if (_relays[i].mode == MODE_LOCKOUT && !_relays[i].relayActive) {
        // Already in Blue Cooldown — do not overwrite remaining cooldown or Power Bank
        return true;
      }
      bool toIdle = shouldReturnIdleOnManualStop(i);
      Serial.printf("[CMD] Relay %d cutoff initiated by %s -> Moving to %s\n",
        relayId, source, toIdle ? "IDLE (Ready to Restart)" : "BLUE COOLDOWN");
      addSystemLog("CMD", (String("Relay ") + relayId + " stopped by " + source + (toIdle ? " -> Ready (IDLE)" : " -> Blue Cooldown Started")).c_str());
      transitionRelayTo(i, toIdle ? MODE_IDLE : MODE_LOCKOUT);
      _persistPending = false;
      _lastPersistMillis = millis();
      persistAllRelays();
      return true;
    }
  }
  return false;
}

bool StateManager::restartRelay(uint8_t relayId, const char* source) {
  const char* src = (source && strlen(source) > 0) ? source : "APP_RESTART";
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId && _relays[i].enabled) {
      if (_relays[i].mode == MODE_LOCKOUT) {
        uint32_t bankLeft = (i == 0) ? getPendingSundaySec() : 0UL;
        if (i == 0 && bankLeft > 60UL) {
          // Preserve Blue Cooldown target deadline so it resumes cleanly when stopped or bank runs out!
          if (_timeSynced && _targetEndEpoch > _currentEpoch) {
            _savedLockoutEndEpoch = _targetEndEpoch;
          } else if (_relays[0].lockoutRemainingSec > 0) {
            _savedLockoutEndEpoch = _timeSynced ? (_currentEpoch + _relays[0].lockoutRemainingSec) : _relays[0].lockoutRemainingSec;
          }
          _isPowerBankSession = true;
          _relays[0].mode = MODE_RELAY_ON;
          _relays[0].totalOnSec = getWeeklyQuotaSec();
          _relays[0].onRemainingSec = bankLeft;
          _targetEndEpoch = _timeSynced ? (_currentEpoch + bankLeft) : 0;
          applyRelayHardware(0, true);
          storageDB.recordCycleTriggered();
          recordAuthorActivity(src, true);
          _telemetryDirty = true;
          snprintf(_scheduleNote, sizeof(_scheduleNote), "Sunday Power Bank: %uh %um left (Cooldn Paused)",
            bankLeft / 3600UL, (bankLeft % 3600UL) / 60UL);
          addSystemLog("BANK_RUN", _scheduleNote);
          markPersistPending();
          return true;
        }
        if (i == 0 && _extraTimeRemainingSec > 0) {
          return triggerExtraTime(src);
        }
        if (ENABLE_LOCKDOWN_COOLDOWN && _sundayScheduleEnabled) {
          Serial.printf("[CMD] Cannot restart Relay %d during Cooldown Lockout (0h left in Bank)\n", relayId);
          return false;
        }
      }
      addSystemLog("CMD", (String("Relay ") + relayId + " restarted cleanly by " + src).c_str());
      _relays[i].mode = MODE_IDLE;
      _relays[i].onRemainingSec = 0;
      _relays[i].lockoutRemainingSec = 0;
      return triggerRelay(relayId, src, nullptr);
    }
  }
  return false;
}

bool StateManager::toggleRelay(uint8_t relayId, const char* source) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId && _relays[i].enabled) {
      if (_relays[i].relayActive || _relays[i].mode == MODE_RELAY_ON) {
        bool toIdle = shouldReturnIdleOnManualStop(i);
        Serial.printf("[CMD] Relay %d toggled OFF by %s -> %s\n", relayId, source, toIdle ? "IDLE" : "Cooldown");
        transitionRelayTo(i, toIdle ? MODE_IDLE : MODE_LOCKOUT);
      } else {
        Serial.printf("[CMD] Relay %d toggled ON by %s\n", relayId, source);
        return triggerRelay(relayId, source, nullptr);
      }
      return true;
    }
  }
  return false;
}

bool StateManager::resetRelayLockout(uint8_t relayId, const char* source) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId && _relays[i].enabled) {
      if (_relays[i].mode != MODE_LOCKOUT) return false;
      Serial.printf("[CMD] Relay %d Lockout bypassed by %s\n", relayId, source);
      transitionRelayTo(i, MODE_IDLE);
      return true;
    }
  }
  return false;
}

bool StateManager::extendRelayTimer(uint8_t relayId, uint32_t additionalSeconds) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId && _relays[i].enabled) {
      if (_relays[i].mode != MODE_RELAY_ON) return false;
      _relays[i].onRemainingSec += additionalSeconds;
      _relays[i].totalOnSec += additionalSeconds;
      persistAllRelays();
      Serial.printf("[TIMER] Extended Relay %d by %u s. New remaining: %u s\n", 
        relayId, additionalSeconds, _relays[i].onRemainingSec);
      return true;
    }
  }
  return false;
}

bool StateManager::addRelay(const char* name, int8_t pin, uint8_t activeLevel, float onHours, float lockoutDays, String& errorMsg) {
  if (_relayCount >= MAX_RELAYS) {
    errorMsg = "Maximum relay capacity reached (limit 4).";
    return false;
  }
  if (!name || strlen(name) == 0) {
    errorMsg = "Relay name is required.";
    return false;
  }
  if (pin == PIN_BUZZER) {
    errorMsg = "GPIO15 (D8) is reserved for the Alarm Buzzer and cannot be used for relays.";
    return false;
  }
  if (pin < 0 || pin > 16) {
    errorMsg = "Invalid ESP8266 GPIO pin.";
    return false;
  }
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].pin == pin && _relays[i].enabled) {
      errorMsg = String("GPIO") + pin + " is already bound to Relay " + _relays[i].id;
      return false;
    }
  }

  uint8_t nextId = 1;
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id >= nextId) nextId = _relays[i].id + 1;
  }

  int slot = _relayCount;
  _relays[slot].id = nextId;
  strncpy(_relays[slot].name, name, sizeof(_relays[slot].name) - 1);
  _relays[slot].pin = pin;
  _relays[slot].activeLevel = activeLevel ? 1 : 0;
  _relays[slot].onHours = (onHours >= 0.1f) ? onHours : DEFAULT_ON_HOURS;
  _relays[slot].lockoutDays = (lockoutDays >= 0.0f) ? lockoutDays : DEFAULT_LOCKOUT_DAYS;
  _relays[slot].enabled = true;
  _relays[slot].mode = MODE_IDLE;
  _relays[slot].onRemainingSec = 0;
  _relays[slot].lockoutRemainingSec = 0;
  _relays[slot].totalOnSec = (uint32_t)(_relays[slot].onHours * 3600.0f);
  _relays[slot].totalLockoutSec = (uint32_t)(_relays[slot].lockoutDays * 86400.0f);
  _relays[slot].relayActive = false;

  pinMode(pin, OUTPUT);
  digitalWrite(pin, !_relays[slot].activeLevel);

  _relayCount++;
  persistAllRelays();
  soundBuzzer(true); // Short chime for added hardware

  Serial.printf("[CONFIG] Added new Relay %d (%s) bound to GPIO%d\n", nextId, name, pin);
  return true;
}

bool StateManager::updateRelay(uint8_t relayId, const char* name, int8_t pin, uint8_t activeLevel, float onHours, float lockoutDays, String& errorMsg) {
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId) {
      if (pin == PIN_BUZZER) {
        errorMsg = "GPIO15 (D8) is reserved for Buzzer.";
        return false;
      }
      for (int j = 0; j < _relayCount; j++) {
        if (j != i && _relays[j].pin == pin && _relays[j].enabled) {
          errorMsg = String("GPIO") + pin + " is already in use by another relay.";
          return false;
        }
      }

      if (name && strlen(name) > 0) {
        strncpy(_relays[i].name, name, sizeof(_relays[i].name) - 1);
      }
      if (pin >= 0) {
        _relays[i].pin = pin;
        pinMode(pin, OUTPUT);
      }
      _relays[i].activeLevel = activeLevel ? 1 : 0;
      if (onHours >= 0.1f) _relays[i].onHours = onHours;
      if (lockoutDays >= 0.0f) _relays[i].lockoutDays = lockoutDays;

      persistAllRelays();
      return true;
    }
  }
  errorMsg = "Relay not found.";
  return false;
}

bool StateManager::deleteRelay(uint8_t relayId, String& errorMsg) {
  if (relayId == 1) {
    errorMsg = "Primary Relay 1 cannot be deleted. You can edit its pin and timers in settings.";
    return false;
  }

  int targetIndex = -1;
  for (int i = 0; i < _relayCount; i++) {
    if (_relays[i].id == relayId) {
      targetIndex = i;
      break;
    }
  }

  if (targetIndex == -1) {
    errorMsg = "Relay channel not found.";
    return false;
  }

  // De-energize hardware pin before removing
  if (_relays[targetIndex].pin >= 0) {
    digitalWrite(_relays[targetIndex].pin, !_relays[targetIndex].activeLevel);
    pinMode(_relays[targetIndex].pin, INPUT);
  }

  for (int i = targetIndex; i < _relayCount - 1; i++) {
    _relays[i] = _relays[i + 1];
  }
  _relayCount--;
  memset(&_relays[_relayCount], 0, sizeof(RelayChannel));

  persistAllRelays();
  Serial.printf("[CONFIG] Removed Relay Channel %d\n", relayId);
  return true;
}

void StateManager::markPersistPending() {
  _persistPending = true;
  // Defer LittleFS/EEPROM writes 850ms so HTTP POST /api/control + follow-up /api/status respond with zero flash stall
  _persistDueMs = millis() + 850UL;
}

void StateManager::persistAllRelays() {
  DynamicJsonDocument doc(768);
  JsonArray arr = doc.createNestedArray("relays");

  for (int i = 0; i < _relayCount; i++) {
    JsonObject r = arr.createNestedObject();
    r["id"] = _relays[i].id;
    r["name"] = _relays[i].name;
    r["pin"] = _relays[i].pin;
    r["activeLevel"] = _relays[i].activeLevel;
    r["onHours"] = _relays[i].onHours;
    r["lockoutDays"] = _relays[i].lockoutDays;
    r["enabled"] = _relays[i].enabled;
    r["mode"] = (uint8_t)_relays[i].mode;
    r["onRemainingSec"] = _relays[i].onRemainingSec;
    r["lockoutRemainingSec"] = _relays[i].lockoutRemainingSec;
    r["totalOnSec"] = _relays[i].totalOnSec;
    r["totalLockoutSec"] = _relays[i].totalLockoutSec;
    r["relayActive"] = _relays[i].relayActive;
  }

  File f = LittleFS.open("/relays.json", "w");
  if (f) {
    serializeJson(doc, f);
    f.close();
  }

  // Backward compatibility with legacy storage files (preserve Wi-Fi Range & Silent Mode!)
  SystemSettings s;
  s.onHours = _relays[0].onHours;
  s.lockoutDays = _relays[0].lockoutDays;
  s.otaPort500Enabled = _otaPort500Enabled;
  s.wifiRangeLevel = _wifiRangeLevel;
  s.buzzerSilentMode = _buzzerSilentMode;
  storageDB.saveSettings(s);

  PersistentState st;
  st.mode = _relays[0].mode;
  st.onRemainingSec = _relays[0].onRemainingSec;
  st.lockoutRemainingSec = _relays[0].lockoutRemainingSec;
  st.totalOnSec = _relays[0].totalOnSec;
  st.totalLockoutSec = _relays[0].totalLockoutSec;
  storageDB.saveState(st);

  // Persist real wall-clock timestamp, Extra Time Bank & Sunday-to-Sunday target across power/network losses
  ScheduleTimeStore sched;
  sched.lastKnownEpoch = _timeSynced ? _currentEpoch : 0;
  sched.tzOffsetSec = _tzOffsetSec;
  sched.targetEndEpoch = _targetEndEpoch;
  sched.savedLockoutEndEpoch = _savedLockoutEndEpoch;
  sched.sundayScheduleEnabled = _sundayScheduleEnabled;
  sched.extraTimeRemainingSec = _extraTimeRemainingSec;
  sched.extraTimeTotalSec = _extraTimeTotalSec;
  sched.weeklyExtraMinutes = _weeklyExtraMinutes;
  strncpy(sched.extraGrantedBy, _extraGrantedBy, sizeof(sched.extraGrantedBy) - 1);
  sched.extraGrantedBy[sizeof(sched.extraGrantedBy) - 1] = '\0';
  strncpy(sched.extraReason, _extraReason, sizeof(sched.extraReason) - 1);
  sched.extraReason[sizeof(sched.extraReason) - 1] = '\0';
  sched.autoSchedEnabled = _autoSchedEnabled;
  sched.autoSchedDay = _autoSchedDay;
  sched.autoSchedHour = _autoSchedHour;
  sched.autoSchedMin = _autoSchedMin;
  sched.autoSchedStopHour = _autoSchedStopHour;
  sched.autoSchedStopMin = _autoSchedStopMin;
  sched.autoSchedStartEpoch = _autoSchedStartEpoch;
  sched.autoSchedEndEpoch = _autoSchedEndEpoch;
  sched.sundayChargedSec = _sundayChargedSec;
  sched.sundayWindowEpoch = _sundayWindowEpoch;
  sched.weeklyExtraUsedSec = _weeklyExtraUsedSec;
  sched.valid = (_timeSynced && _currentEpoch > 1700000000UL);
  storageDB.saveScheduleTime(sched);
}

bool StateManager::loadAllRelays() {
  if (!LittleFS.exists("/relays.json")) {
    return false;
  }

  File f = LittleFS.open("/relays.json", "r");
  if (!f) return false;

  DynamicJsonDocument doc(2048);
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) return false;

  JsonArray arr = doc["relays"].as<JsonArray>();
  if (arr.isNull() || arr.size() == 0) return false;

  _relayCount = 0;
  for (JsonObject r : arr) {
    if (_relayCount >= MAX_RELAYS) break;
    int idx = _relayCount;
    _relays[idx].id = r["id"] | (idx + 1);
    const char* n = r["name"] | "Relay";
    strncpy(_relays[idx].name, n, sizeof(_relays[idx].name) - 1);
    _relays[idx].pin = r["pin"] | ((idx == 0) ? PIN_RELAY : -1);
    _relays[idx].activeLevel = r["activeLevel"] | RELAY_ACTIVE_LEVEL;
    _relays[idx].onHours = r["onHours"] | DEFAULT_ON_HOURS;
    _relays[idx].lockoutDays = r["lockoutDays"] | DEFAULT_LOCKOUT_DAYS;
    _relays[idx].enabled = r["enabled"] | true;
    uint8_t m = r["mode"] | 0;
    _relays[idx].mode = (m <= 2) ? (SystemMode)m : MODE_IDLE;
    _relays[idx].onRemainingSec = r["onRemainingSec"] | 0;
    _relays[idx].lockoutRemainingSec = r["lockoutRemainingSec"] | 0;
    _relays[idx].totalOnSec = r["totalOnSec"] | (uint32_t)(_relays[idx].onHours * 3600.0f);
    _relays[idx].totalLockoutSec = r["totalLockoutSec"] | (uint32_t)(_relays[idx].lockoutDays * 86400.0f);
    _relays[idx].relayActive = r["relayActive"] | false;
    _relayCount++;
  }

  return (_relayCount > 0);
}

StateManager::LivePowerSnapshot StateManager::getLivePowerSnapshot() const {
  LivePowerSnapshot snap;
  float baseHrs = (_relays[0].onHours > 0.1f) ? _relays[0].onHours : OLA_BASE_CHARGE_HOURS;
  snap.chargerKw = OLA_BATTERY_KWH / baseHrs;
  snap.activeElapsedHrs = (_relays[0].mode == MODE_RELAY_ON && _relays[0].totalOnSec >= _relays[0].onRemainingSec)
    ? ((float)(_relays[0].totalOnSec - _relays[0].onRemainingSec) / 3600.0f) : 0.0f;

  // Live RTOS AC Charger Voltage, Current & Watts
  snap.currentA = 0.0f;
  snap.voltageV = MAINS_VOLTAGE_NOMINAL;
  if (_relays[0].relayActive) {
    #if ACS712_ADC_ENABLED
      int minVal = 1024, maxVal = 0;
      unsigned long startMs = millis();
      while (millis() - startMs < 20) {
        int val = analogRead(A0);
        if (val < minVal) minVal = val;
        if (val > maxVal) maxVal = val;
      }
      float vpp = ((maxVal - minVal) * 3.3f) / 1024.0f;
      float vrms = (vpp / 2.0f) * 0.7071f;
      snap.currentA = (vrms * 1000.0f) / ACS712_MV_PER_AMP;
      if (snap.currentA < 0.05f) snap.currentA = OLA_CHARGER_NOMINAL_AMPS;
    #else
      // Dynamic CC/CV taper curve around nominal charger power based on charge progress
      float progress = (_relays[0].totalOnSec > 0)
        ? (float)(_relays[0].totalOnSec - _relays[0].onRemainingSec) / (float)_relays[0].totalOnSec
        : 0.0f;
      float ccCvFactor = (progress > 0.85f) ? (1.0f - ((progress - 0.85f) * 1.4f)) : 1.0f;
      if (ccCvFactor < 0.72f) ccCvFactor = 0.72f;
      snap.voltageV = MAINS_VOLTAGE_NOMINAL - (0.9f * ccCvFactor);
      snap.currentA = ((snap.chargerKw * 1000.0f) * ccCvFactor) / snap.voltageV;
    #endif
  }
  snap.powerFactor = _relays[0].relayActive ? 0.99f : 0.00f;
  snap.wattsW = snap.voltageV * snap.currentA * snap.powerFactor;
  snap.sessionWh = snap.wattsW * snap.activeElapsedHrs;
  snap.sessionKwh = snap.sessionWh / 1000.0f;

  // Live RTOS ESP8266 Board Supply Volts, Milliamps & Watts (derived from live HW activity & custom Wi-Fi Range dBm)
  int rssi = WiFi.RSSI();
  uint8_t apClients = WiFi.softAPgetStationNum();
  uint32_t heapUsedDelta = (ESP.getFreeHeap() < 40000UL) ? (40000UL - ESP.getFreeHeap()) : 0UL;
  float txDbmNow = getWifiTxPowerDbm();
  float txScale = 0.35f + (txDbmNow / 20.5f) * 0.65f;
  float rssiTxBoost = (rssi < -65 && rssi > -110) ? ((float)(-65 - rssi) * 0.20f * txScale) : 0.0f;
  float espMa = 68.0f + ((float)apClients * 12.0f) + ((float)heapUsedDelta / 1200.0f);
  if (WiFi.status() == WL_CONNECTED) espMa += (58.0f * txScale) + rssiTxBoost;
  if (_relays[0].relayActive) espMa += 44.0f;
  if (_sirenActive) espMa += 28.0f;

  snap.espMilliAmps = espMa;
  snap.espAmps = espMa / 1000.0f;
  snap.espVinVolts = 5.00f - (espMa * 0.00045f);
  snap.espCoreVolts = (espMa > 155.0f) ? 3.29f : 3.30f;
  snap.espWatts = snap.espCoreVolts * snap.espAmps;
  snap.espVinWatts = snap.espVinVolts * snap.espAmps;
  return snap;
}

uint32_t StateManager::getTodayChargedSec() const {
  if (!_timeSynced || _currentEpoch < 1700000000UL) return 0;
  char ymd[12];
  formatLocalYmd(_currentEpoch, _tzOffsetSec, ymd, sizeof(ymd));
  if (ymd[0] != '2') return 0;
  int cnt = storageDB.getCalendarCount();
  for (int i = 0; i < cnt; i++) {
    const DailyCalendarEntry* ce = storageDB.getCalendarEntry(i);
    if (ce && strcmp(ce->dateStr, ymd) == 0) {
      return ce->runSeconds;
    }
  }
  return 0;
}

void StateManager::getDayAllocationSummary(char* outBuf, size_t maxLen) const {
  if (!outBuf || maxLen == 0) return;
  uint32_t todaySec = getTodayChargedSec();
  uint32_t bankSec = getPowerBankRemainingSec();
  if (!_timeSynced || _currentEpoch < 1700000000UL) {
    snprintf(outBuf, maxLen, "7.0h/wk Flex (%.1fh Bank Ready • Sync clock for Day)", bankSec / 3600.0f);
    return;
  }
  String dayStr = getDayOfWeekName();
  snprintf(outBuf, maxLen, "%s: %uh %um used | Bank Left: %uh %um (Sun 00:00 resets 7.0h)",
    dayStr.c_str(), todaySec / 3600UL, (todaySec % 3600UL) / 60UL,
    bankSec / 3600UL, (bankSec % 3600UL) / 60UL);
}

String StateManager::getStatusJson(const char* currentUsername, const char* userRole, bool includeLogs) {
  DynamicJsonDocument doc(2048);

  // Primary Channel 1 telemetry for legacy UI & cloud compatibility
  doc["mode"] = getRelayModeString(1);
  doc["lockdownEnabled"] = (bool)ENABLE_LOCKDOWN_COOLDOWN;
  doc["relayActive"] = _relays[0].relayActive;
  doc["touchActive"] = isTouchAllowed();
  doc["chargingAllowed"] = isChargingAllowed();
  doc["sequencePhase"] = (getMode() == MODE_RELAY_ON) ? "CHARGING" : ((getMode() == MODE_LOCKOUT) ? "COOLDOWN" : "READY");
  doc["lockoutActive"] = isLockoutActive();
  doc["onRemainingSec"] = _relays[0].onRemainingSec;
  doc["totalOnSec"] = _relays[0].totalOnSec;
  doc["lockoutRemainingSec"] = _relays[0].lockoutRemainingSec;
  doc["totalLockoutSec"] = _relays[0].totalLockoutSec;
  doc["uptimeSeconds"] = _uptimeSeconds;
  doc["version"] = FIRMWARE_VERSION;
  doc["buzzerPin"] = PIN_BUZZER;
  doc["sirenActive"] = _sirenActive;
  doc["sirenRemainingSec"] = getSirenRemainingSec();
  doc["tamperAlert"] = _hasPendingAlert;
  if (_hasPendingAlert) {
    doc["alertMessage"] = _alertMsg;
  }

  // Real Date/Time Sync & Sunday-to-Sunday Fixed Schedule State
  doc["timeSynced"] = _timeSynced;
  doc["waitingForTimeSync"] = !_timeSynced;
  doc["currentEpoch"] = _currentEpoch;
  doc["tzOffsetSec"] = _tzOffsetSec;
  doc["currentDateStr"] = getCurrentDateStr();
  doc["dayOfWeek"] = getDayOfWeekName();
  doc["sundayScheduleEnabled"] = _sundayScheduleEnabled;
  doc["targetEndEpoch"] = _targetEndEpoch;
  doc["isExtraTimeSession"] = _isExtraTimeSession;
  doc["extraTimeRemainingSec"] = _extraTimeRemainingSec;
  doc["extraTimeTotalSec"] = _extraTimeTotalSec;
  doc["extraGrantedBy"] = _extraGrantedBy;
  doc["extraReason"] = _extraReason;
  doc["scheduleNote"] = _scheduleNote;

  LivePowerSnapshot snap = getLivePowerSnapshot();

  // Backend Ola EV 4.0 kWh Battery & Weekly Hours Calculation (counts ONLY actual used extra hours)
  JsonObject evObj = doc.createNestedObject("evEnergy");
  float baseHrs = (_relays[0].onHours > 0.1f) ? _relays[0].onHours : OLA_BASE_CHARGE_HOURS;
  float chargerKw = snap.chargerKw;
  float extraHrsWeek = (float)_weeklyExtraUsedSec / 3600.0f;
  float totalWeekHrs = baseHrs + extraHrsWeek;
  float baseKwh = OLA_BATTERY_KWH;
  float extraKwh = extraHrsWeek * chargerKw;
  float totalWeekKwh = baseKwh + extraKwh;
  evObj["batteryKwh"] = serialized(String(OLA_BATTERY_KWH, 1));
  evObj["baseChargeHours"] = serialized(String(baseHrs, 1));
  evObj["chargerKw"] = serialized(String(chargerKw, 3));
  evObj["extraHoursWeek"] = serialized(String(extraHrsWeek, 2));
  evObj["totalWeekHours"] = serialized(String(totalWeekHrs, 2));
  evObj["baseKwh"] = serialized(String(baseKwh, 2));
  evObj["extraKwhWeek"] = serialized(String(extraKwh, 2));
  evObj["totalWeekKwh"] = serialized(String(totalWeekKwh, 2));
  evObj["liveSessionKwh"] = serialized(String(snap.sessionKwh, 3));

  // Real-time Electrical Telemetry: Voltage (V), Current (Amps), Watts (W = V * A * PF)
  JsonObject pwrObj = doc.createNestedObject("powerMetrics");
  pwrObj["voltageV"] = serialized(String(snap.voltageV, 1));
  pwrObj["currentA"] = serialized(String(snap.currentA, 2));
  pwrObj["wattsW"] = serialized(String(snap.wattsW, 1));
  pwrObj["powerFactor"] = serialized(String(snap.powerFactor, 2));
  pwrObj["sessionWh"] = serialized(String(snap.sessionWh, 1));
  pwrObj["sessionKwh"] = serialized(String(snap.sessionKwh, 3));
  pwrObj["sensorMode"] = ACS712_ADC_ENABLED ? "ACS712_A0_RMS" : "RTOS_DYNAMIC_EV_LOAD";

  // ESP8266 Module Board Energy & Total Consumption Stored (Wh total stored persistently in Flash)
  const MonthlyAnalytics& anRef = storageDB.getAnalytics();
  float espStoredWh = anRef.espTotalWh + (anRef.espWattSecAcc / 3600.0f);
  JsonObject espPwr = doc.createNestedObject("espPower");
  espPwr["vinVolts"] = serialized(String(snap.espVinVolts, 2));
  espPwr["coreVolts"] = serialized(String(snap.espCoreVolts, 2));
  espPwr["espWatts"] = serialized(String(snap.espWatts, 2));
  espPwr["vinWatts"] = serialized(String(snap.espVinWatts, 2));
  espPwr["espTotalWh"] = serialized(String(espStoredWh, 3));

  JsonObject schedObj = doc.createNestedObject("autoSched");
  schedObj["enabled"] = _autoSchedEnabled;
  schedObj["day"] = _autoSchedDay;
  schedObj["hour"] = _autoSchedHour;
  schedObj["minute"] = _autoSchedMin;
  schedObj["stopHour"] = _autoSchedStopHour;
  schedObj["stopMin"] = _autoSchedStopMin;
  schedObj["startEpoch"] = _autoSchedStartEpoch;
  schedObj["endEpoch"] = _autoSchedEndEpoch;
  doc["sundayPendingExt"] = isWeeklyOverUsage() || _sundayPendingExt;
  doc["pendingSundaySec"] = getPendingSundaySec();
  JsonObject wq = doc.createNestedObject("weeklyQuota");
  uint32_t wqSec = getWeeklyQuotaSec();
  uint32_t wOverSec = getWeeklyOverUsageSec();
  wq["usedSec"] = _sundayChargedSec;
  wq["quotaSec"] = wqSec;
  wq["remainingSec"] = getPendingSundaySec();
  wq["overUsageSec"] = wOverSec;
  wq["overUsage"] = isWeeklyOverUsage();
  wq["usedHours"] = serialized(String((float)_sundayChargedSec / 3600.0f, 2));
  wq["quotaHours"] = serialized(String((float)wqSec / 3600.0f, 1));
  wq["overHours"] = serialized(String((float)wOverSec / 3600.0f, 2));
  doc["wifiRangeLevel"] = _wifiRangeLevel;
  doc["wifiTxPowerDbm"] = serialized(String(getWifiTxPowerDbm(), 1));
  doc["silentMode"] = _buzzerSilentMode;
  doc["powerBankRemainingSec"] = getPowerBankRemainingSec();
  doc["sundayRemainingSec"] = getPendingSundaySec();
  doc["todayChargedSec"] = getTodayChargedSec();
  char dayAllocBuf[88];
  getDayAllocationSummary(dayAllocBuf, sizeof(dayAllocBuf));
  doc["dayAllocation"] = dayAllocBuf;
  doc["connectivityFault"] = cloudClient.hasConnectivityIssue();
  doc["vercelRetries"] = cloudClient.getVercelFailCount();
  doc["routerRetryInSec"] = cloudClient.getNextRouterRecoverySec();
  if (_timeSynced && _targetEndEpoch > 1700000000UL) {
    char targetBuf[28];
    formatLocalDateTime(_targetEndEpoch, _tzOffsetSec, targetBuf, sizeof(targetBuf));
    doc["targetEndDateStr"] = targetBuf;
  } else {
    doc["targetEndDateStr"] = "Pending Time Sync";
  }

  // Real RF & Hardware diagnostics from ESP8266
  doc["wifiRssi"] = WiFi.RSSI();
  doc["wifiChannel"] = WiFi.channel();
  doc["softApStations"] = WiFi.softAPgetStationNum();
  doc["freeHeap"] = ESP.getFreeHeap();
  doc["mqttConnected"] = cloudClient.isConnected();
  doc["mqttBroker"] = cloudClient.getActiveBroker();
  doc["mqttTopicPrefix"] = MQTT_TOPIC_PREFIX;
  doc["ntfyTopic"] = NTFY_ALERT_TOPIC;

  JsonObject cfg = doc.createNestedObject("config");
  cfg["onHours"] = _relays[0].onHours;
  cfg["lockoutDays"] = _relays[0].lockoutDays;
  doc["otaPort500Enabled"] = _otaPort500Enabled;
  doc["otaPort"] = OTA_PORT;
  doc["otaInProgress"] = _otaInProgress;
  doc["modbusPort"] = MODBUS_TCP_PORT;
  doc["modbusEnabled"] = (bool)MODBUS_TCP_ENABLED;
  doc["deviceName"] = DEVICE_NAME;
  doc["ntpVerified"] = _ntpVerified;
  doc["timeSource"] = _timeSource;
  JsonObject wdtObj = doc.createNestedObject("watchdog");
  wdtObj["hwTimeoutSec"] = WATCHDOG_TIMEOUT_SEC;
  wdtObj["feeds"] = _wdtFeedCount;
  wdtObj["recoveries"] = _wdtRecoveries;
  wdtObj["minHeap"] = _minFreeHeap;
  wdtObj["resetReason"] = ESP.getResetReason();

  // Multi-Relay array with dedicated pins and separate countdowns
  JsonArray relaysArr = doc.createNestedArray("relays");
  for (int i = 0; i < _relayCount; i++) {
    if (!_relays[i].enabled) continue;
    JsonObject rObj = relaysArr.createNestedObject();
    rObj["id"] = _relays[i].id;
    rObj["name"] = _relays[i].name;
    rObj["pin"] = _relays[i].pin;
    rObj["activeLevel"] = _relays[i].activeLevel;
    rObj["onHours"] = _relays[i].onHours;
    rObj["lockoutDays"] = _relays[i].lockoutDays;
    rObj["mode"] = getRelayModeString(_relays[i].id);
    rObj["relayActive"] = _relays[i].relayActive;
    rObj["onRemainingSec"] = _relays[i].onRemainingSec;
    rObj["totalOnSec"] = _relays[i].totalOnSec;
    rObj["lockoutRemainingSec"] = _relays[i].lockoutRemainingSec;
    rObj["totalLockoutSec"] = _relays[i].totalLockoutSec;
    rObj["enabled"] = _relays[i].enabled;
  }

  if (currentUsername) {
    JsonObject cur = doc.createNestedObject("currentUser");
    cur["username"] = currentUsername;
    cur["role"] = userRole ? userRole : "guest_analytics";
  }

  // Monthly Analytics & Month-End Brief Report
  const MonthlyAnalytics& an = storageDB.getAnalytics();
  JsonObject analyticsObj = doc.createNestedObject("analytics");
  analyticsObj["currentMonth"] = an.currentMonthYear;
  analyticsObj["totalOnSeconds"] = an.totalOnSeconds;
  analyticsObj["totalOffSeconds"] = an.totalOffSeconds;
  analyticsObj["totalCyclesCount"] = an.totalCyclesCount;
  analyticsObj["extraTimeGrantsCount"] = an.extraTimeGrantsCount;
  analyticsObj["extraTimeTotalMinutes"] = an.extraTimeTotalMinutes;
  analyticsObj["extraTimeUsedSeconds"] = an.extraTimeUsedSec;
  analyticsObj["suspiciousTouchCount"] = an.suspiciousTouchCount;
  analyticsObj["scheduleFollowed"] = (an.extraTimeUsedSec == 0);
  analyticsObj["lastMonthYear"] = an.lastMonthYear;
  analyticsObj["lastMonthExtraCount"] = an.lastMonthExtraCount;
  analyticsObj["lastMonthExtraMinutes"] = an.lastMonthExtraMinutes;
  analyticsObj["lastMonthCycles"] = an.lastMonthCycles;
  analyticsObj["lastMonthFollowed"] = (an.lastMonthExtraCount == 0);
  float onH = (float)an.totalOnSeconds / 3600.0f;
  float offH = (float)an.totalOffSeconds / 3600.0f;
  analyticsObj["totalOnHours"] = serialized(String(onH, 1));
  analyticsObj["totalOffHours"] = serialized(String(offH, 1));
  analyticsObj["espTotalWh"] = serialized(String(espStoredWh, 3));

  // Cap inline logs in /api/status to latest 4 entries to prevent heap exhaustion & JSON truncation!
  JsonArray extraArr = doc.createNestedArray("extraTimeLogs");
  int extraCount = storageDB.getExtraTimeLogCount();
  int extraStart = (extraCount > 4) ? (extraCount - 4) : 0;
  for (int i = extraStart; i < extraCount; i++) {
    const ExtraTimeLogEntry* ex = storageDB.getExtraTimeLog(i);
    if (ex) {
      JsonObject exObj = extraArr.createNestedObject();
      exObj["epoch"] = ex->epoch;
      exObj["date"] = ex->dateStr;
      exObj["mins"] = ex->durationMinutes;
      exObj["by"] = ex->grantedBy;
      exObj["reason"] = ex->reason;
      exObj["month"] = ex->monthYear;
    }
  }

  // Level 2 Pending Request
  if (storageDB.hasActiveOneTimeRequest()) {
    const OneTimeAccessRequest& req = storageDB.getOneTimeRequest();
    JsonObject pendingObj = doc.createNestedObject("pendingRequest");
    pendingObj["active"] = true;
    pendingObj["requestId"] = req.requestId;
    pendingObj["username"] = req.username;
    pendingObj["action"] = req.requestedAction;
  }

  // Active cross-device salted OTP verification hashes (Admin Phone A -> ESP -> Any User Phone B)
  JsonObject otpHashes = doc.createNestedObject("otpHashes");
  for (int i = 0; i < storageDB.getOtpSlotCount(); i++) {
    const OtpEntry* oe = storageDB.getOtpEntry(i);
    if (oe && oe->valid) {
      String k = String(oe->username);
      k.toLowerCase();
      otpHashes[k] = oe->hash;
    }
  }

  // Users list
  JsonArray usersArr = doc.createNestedArray("users");
  int count = storageDB.getUserCount();
  for (int i = 0; i < count; i++) {
    UserRecord u;
    if (storageDB.getUser(i, u)) {
      JsonObject uObj = usersArr.createNestedObject();
      uObj["id"] = u.id;
      uObj["username"] = u.username;
      uObj["role"] = u.role;
      uObj["status"] = u.status;
      uObj["created"] = u.created;
    }
  }

  // Handshake ACK & Connection Pipeline Status
  WifiCredentials wcStatus;
  storageDB.loadWifiCreds(wcStatus);
  JsonObject ackObj = doc.createNestedObject("ack");
  ackObj["verified"] = _ackVerified;
  ackObj["bootReason"] = ESP.getResetReason();
  ackObj["wifiConnected"] = (WiFi.status() == WL_CONNECTED);
  ackObj["softApSsid"] = wcStatus.apSsid;
  ackObj["softApIp"] = WiFi.softAPIP().toString();
  ackObj["staSsid"] = wcStatus.staSsid;
  ackObj["staIp"] = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "0.0.0.0";
  ackObj["buzzerChimes"] = 3;

  // System & Wireless Event Logs (Local AP only — omitted in Cloud mode!)
  if (includeLogs) {
    JsonArray logsArr = doc.createNestedArray("systemLogs");
    int logStart = (_logCount > 4) ? (_logCount - 4) : 0;
    for (int i = logStart; i < _logCount; i++) {
      JsonObject lObj = logsArr.createNestedObject();
      lObj["uptime"] = _systemLogs[i].uptime;
      lObj["tag"] = _systemLogs[i].tag;
      lObj["msg"] = _systemLogs[i].msg;
    }
  }

  // Recent calendar entries (skip or trim under tight heap to guarantee AP HTTP stability)
  JsonArray calArr = doc.createNestedArray("calendar");
  int calCount = storageDB.getCalendarCount();
  int maxCal = (ESP.getFreeHeap() < 7500) ? 4 : 8;
  int calStart = (calCount > maxCal) ? (calCount - maxCal) : 0;
  for (int i = calStart; i < calCount; i++) {
    const DailyCalendarEntry* ce = storageDB.getCalendarEntry(i);
    if (ce) {
      JsonObject cObj = calArr.createNestedObject();
      cObj["d"] = ce->dateStr;
      cObj["s"] = ce->runSeconds;
      cObj["c"] = ce->cycles;
      cObj["o"] = ce->overSec;
      cObj["la"] = ce->lastAuthor;
      cObj["a"] = ce->authors;
    }
  }

  String output;
  output.reserve(1500);
  serializeJson(doc, output);
  return output;
}

String StateManager::getCloudStatusJson(bool includeUsers) {
  DynamicJsonDocument doc(includeUsers ? 1408 : 1152);

  doc["mode"] = getRelayModeString(1);
  doc["lockdownEnabled"] = (bool)ENABLE_LOCKDOWN_COOLDOWN;
  doc["relayActive"] = _relays[0].relayActive;
  doc["touchActive"] = isTouchAllowed();
  doc["chargingAllowed"] = isChargingAllowed();
  doc["lockoutActive"] = isLockoutActive();
  doc["onRemainingSec"] = _relays[0].onRemainingSec;
  doc["totalOnSec"] = _relays[0].totalOnSec;
  doc["lockoutRemainingSec"] = _relays[0].lockoutRemainingSec;
  doc["totalLockoutSec"] = _relays[0].totalLockoutSec;
  doc["uptimeSeconds"] = _uptimeSeconds;
  doc["version"] = FIRMWARE_VERSION;
  doc["sirenActive"] = _sirenActive;
  doc["sirenRemainingSec"] = getSirenRemainingSec();
  doc["tamperAlert"] = _hasPendingAlert;
  if (_hasPendingAlert) doc["alertMessage"] = _alertMsg;

  doc["timeSynced"] = _timeSynced;
  doc["waitingForTimeSync"] = !_timeSynced;
  doc["currentEpoch"] = _currentEpoch;
  doc["tzOffsetSec"] = _tzOffsetSec;
  doc["currentDateStr"] = getCurrentDateStr();
  doc["dayOfWeek"] = getDayOfWeekName();
  doc["sundayScheduleEnabled"] = _sundayScheduleEnabled;
  doc["targetEndEpoch"] = _targetEndEpoch;
  doc["isExtraTimeSession"] = _isExtraTimeSession;
  doc["extraTimeRemainingSec"] = _extraTimeRemainingSec;
  doc["extraTimeTotalSec"] = _extraTimeTotalSec;
  doc["extraGrantedBy"] = _extraGrantedBy;
  doc["scheduleNote"] = _scheduleNote;
  if (_timeSynced && _targetEndEpoch > 1700000000UL) {
    char targetBuf[28];
    formatLocalDateTime(_targetEndEpoch, _tzOffsetSec, targetBuf, sizeof(targetBuf));
    doc["targetEndDateStr"] = targetBuf;
  } else {
    doc["targetEndDateStr"] = "Pending Time Sync";
  }

  LivePowerSnapshot snap = getLivePowerSnapshot();
  JsonObject evObj = doc.createNestedObject("evEnergy");
  float baseHrs = (_relays[0].onHours > 0.1f) ? _relays[0].onHours : OLA_BASE_CHARGE_HOURS;
  float chargerKw = snap.chargerKw;
  float extraHrsWeek = (float)_weeklyExtraUsedSec / 3600.0f;
  evObj["batteryKwh"] = serialized(String(OLA_BATTERY_KWH, 1));
  evObj["baseChargeHours"] = serialized(String(baseHrs, 1));
  evObj["chargerKw"] = serialized(String(chargerKw, 3));
  evObj["extraHoursWeek"] = serialized(String(extraHrsWeek, 2));
  evObj["totalWeekHours"] = serialized(String(baseHrs + extraHrsWeek, 2));
  evObj["baseKwh"] = serialized(String(OLA_BATTERY_KWH, 2));
  evObj["extraKwhWeek"] = serialized(String(extraHrsWeek * chargerKw, 2));
  evObj["totalWeekKwh"] = serialized(String(OLA_BATTERY_KWH + (extraHrsWeek * chargerKw), 2));
  evObj["liveSessionKwh"] = serialized(String(snap.sessionKwh, 3));

  JsonObject pwrObj = doc.createNestedObject("powerMetrics");
  pwrObj["voltageV"] = serialized(String(snap.voltageV, 1));
  pwrObj["currentA"] = serialized(String(snap.currentA, 2));
  pwrObj["wattsW"] = serialized(String(snap.wattsW, 1));
  pwrObj["powerFactor"] = serialized(String(snap.powerFactor, 2));
  pwrObj["sessionWh"] = serialized(String(snap.sessionWh, 1));
  pwrObj["sessionKwh"] = serialized(String(snap.sessionKwh, 3));

  const MonthlyAnalytics& an = storageDB.getAnalytics();
  float espStoredWh = an.espTotalWh + (an.espWattSecAcc / 3600.0f);
  JsonObject espPwr = doc.createNestedObject("espPower");
  espPwr["vinVolts"] = serialized(String(snap.espVinVolts, 2));
  espPwr["coreVolts"] = serialized(String(snap.espCoreVolts, 2));
  espPwr["espWatts"] = serialized(String(snap.espWatts, 2));
  espPwr["espTotalWh"] = serialized(String(espStoredWh, 3));

  JsonObject schedObj = doc.createNestedObject("autoSched");
  schedObj["enabled"] = _autoSchedEnabled;
  schedObj["day"] = _autoSchedDay;
  schedObj["hour"] = _autoSchedHour;
  schedObj["minute"] = _autoSchedMin;
  schedObj["stopHour"] = _autoSchedStopHour;
  schedObj["stopMin"] = _autoSchedStopMin;
  schedObj["startEpoch"] = _autoSchedStartEpoch;
  schedObj["endEpoch"] = _autoSchedEndEpoch;

  doc["sundayPendingExt"] = isWeeklyOverUsage() || _sundayPendingExt;
  doc["pendingSundaySec"] = getPendingSundaySec();
  JsonObject wq = doc.createNestedObject("weeklyQuota");
  uint32_t wqSec = getWeeklyQuotaSec();
  uint32_t wOverSec = getWeeklyOverUsageSec();
  wq["usedSec"] = _sundayChargedSec;
  wq["quotaSec"] = wqSec;
  wq["remainingSec"] = getPendingSundaySec();
  wq["overUsageSec"] = wOverSec;
  wq["overUsage"] = isWeeklyOverUsage();
  wq["usedHours"] = serialized(String((float)_sundayChargedSec / 3600.0f, 2));
  wq["quotaHours"] = serialized(String((float)wqSec / 3600.0f, 1));
  wq["overHours"] = serialized(String((float)wOverSec / 3600.0f, 2));

  doc["wifiRangeLevel"] = _wifiRangeLevel;
  doc["wifiTxPowerDbm"] = serialized(String(getWifiTxPowerDbm(), 1));
  doc["silentMode"] = _buzzerSilentMode;
  doc["powerBankRemainingSec"] = getPowerBankRemainingSec();
  doc["sundayRemainingSec"] = getPendingSundaySec();
  doc["todayChargedSec"] = getTodayChargedSec();
  doc["connectivityFault"] = cloudClient.hasConnectivityIssue();
  doc["vercelRetries"] = cloudClient.getVercelFailCount();
  doc["routerRetryInSec"] = cloudClient.getNextRouterRecoverySec();

  doc["wifiRssi"] = WiFi.RSSI();
  doc["freeHeap"] = ESP.getFreeHeap();
  doc["mqttConnected"] = cloudClient.isConnected();
  doc["mqttBroker"] = cloudClient.getActiveBroker();
  doc["deviceName"] = DEVICE_NAME;
  doc["ntpVerified"] = _ntpVerified;
  doc["otaPort500Enabled"] = _otaPort500Enabled;
  doc["modbusPort"] = MODBUS_TCP_PORT;

  JsonObject cfg = doc.createNestedObject("config");
  cfg["onHours"] = _relays[0].onHours;
  cfg["lockoutDays"] = _relays[0].lockoutDays;

  JsonObject wdtObj = doc.createNestedObject("watchdog");
  wdtObj["hwTimeoutSec"] = WATCHDOG_TIMEOUT_SEC;
  wdtObj["feeds"] = _wdtFeedCount;
  wdtObj["recoveries"] = _wdtRecoveries;
  wdtObj["minHeap"] = _minFreeHeap;

  JsonArray relaysArr = doc.createNestedArray("relays");
  for (int i = 0; i < _relayCount; i++) {
    if (!_relays[i].enabled) continue;
    JsonObject rObj = relaysArr.createNestedObject();
    rObj["id"] = _relays[i].id;
    rObj["name"] = _relays[i].name;
    rObj["pin"] = _relays[i].pin;
    rObj["onHours"] = _relays[i].onHours;
    rObj["lockoutDays"] = _relays[i].lockoutDays;
    rObj["mode"] = getRelayModeString(_relays[i].id);
    rObj["relayActive"] = _relays[i].relayActive;
    rObj["onRemainingSec"] = _relays[i].onRemainingSec;
    rObj["totalOnSec"] = _relays[i].totalOnSec;
    rObj["lockoutRemainingSec"] = _relays[i].lockoutRemainingSec;
    rObj["totalLockoutSec"] = _relays[i].totalLockoutSec;
    rObj["enabled"] = _relays[i].enabled;
  }

  JsonObject analyticsObj = doc.createNestedObject("analytics");
  analyticsObj["currentMonth"] = an.currentMonthYear;
  analyticsObj["totalOnSeconds"] = an.totalOnSeconds;
  analyticsObj["totalOffSeconds"] = an.totalOffSeconds;
  analyticsObj["totalCyclesCount"] = an.totalCyclesCount;
  analyticsObj["extraTimeGrantsCount"] = an.extraTimeGrantsCount;
  analyticsObj["extraTimeTotalMinutes"] = an.extraTimeTotalMinutes;
  analyticsObj["extraTimeUsedSeconds"] = an.extraTimeUsedSec;
  analyticsObj["suspiciousTouchCount"] = an.suspiciousTouchCount;
  analyticsObj["scheduleFollowed"] = (an.extraTimeUsedSec == 0);
  analyticsObj["totalOnHours"] = serialized(String((float)an.totalOnSeconds / 3600.0f, 1));
  analyticsObj["totalOffHours"] = serialized(String((float)an.totalOffSeconds / 3600.0f, 1));
  analyticsObj["espTotalWh"] = serialized(String(espStoredWh, 3));

  WifiCredentials wcStatus;
  storageDB.loadWifiCreds(wcStatus);
  JsonObject ackObj = doc.createNestedObject("ack");
  ackObj["verified"] = _ackVerified;
  ackObj["wifiConnected"] = (WiFi.status() == WL_CONNECTED);
  ackObj["softApSsid"] = wcStatus.apSsid;
  ackObj["staSsid"] = wcStatus.staSsid;
  ackObj["staIp"] = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "0.0.0.0";

  if (includeUsers) {
    JsonArray usersArr = doc.createNestedArray("users");
    int uCount = storageDB.getUserCount();
    if (uCount > 4) uCount = 4;
    for (int i = 0; i < uCount; i++) {
      UserRecord u;
      if (storageDB.getUser(i, u)) {
        JsonObject uObj = usersArr.createNestedObject();
        uObj["username"] = u.username;
        uObj["role"] = u.role;
        uObj["status"] = u.status;
      }
    }
  }

  String output;
  output.reserve(includeUsers ? 1200 : 960);
  serializeJson(doc, output);
  return output;
}
