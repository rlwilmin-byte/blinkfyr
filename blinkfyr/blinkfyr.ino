/*
 * blinkfyr - Unified Field Beacon, UV LepiLED Duty-Cycler & AudioMoth Time-Sync
 * https://github.com/rlwilmin-byte/blinkfyr
 *
 * Hardware: blinkfyr (Arduino Uno + IRF520 MOSFET + LTV-4N35 Optocoupler + PKM22EPP-40 Piezo)
 *
 * Unified Operating Profiles (Persisted in EEPROM across reboots/power cycles):
 * 1. UV_DUTY (Factory Default):
 *    - Alternates Pin 8 switched DC output + Pin 13 LED continuously ON <-> OFF.
 *    - Sub-mode A (Default on entry): 3-MIN (3 min ON, 3 min OFF, repeating).
 *      Audio confirmation: 3x 1.0s chirps (1000ms ON / 500ms OFF).
 *    - Sub-mode B: 15-SEC (15s ON, 15s OFF, repeating).
 *      Audio confirmation: 5x 120ms chirps (120ms ON / 100ms OFF).
 *    - Always starts immediately ON when entering UV_DUTY or toggling sub-modes.
 *    - Physical button (Pin 2): Toggles 3-MIN <-> 15-SEC.
 *
 * 2. AUDIOMOTH:
 *    - Emits simultaneous optical (Pin 8 + Pin 13) and acoustic (Pin 9, 4.0 kHz) sync pulses.
 *    - Startup / Boot (TRIPLE): 3x 1.0s pulses (1000ms ON, 1000ms OFF x 3).
 *    - Periodic 30-Min Heartbeat (SINGLE): 1x 1.0s pulse every 30 minutes (drift-free).
 *    - Manual Mark (DOUBLE): 2x 250ms pulses (250ms ON, 200ms OFF, 250ms ON).
 *    - Physical button (Pin 2): Fires DOUBLE pulse without disturbing the 30-min schedule.
 *
 * Dual PC-Master / Standalone Fallback Timing:
 * - Both profiles use drift-free arithmetic advancement (`lastTimerEvent += intervalMs`).
 * - When connected to `logger.py`, the PC acts as master clock, phase-locking the
 *   Arduino via `SYNC:<ms>` and triggering exact wall-clock transitions via `'p'`.
 * - If unplugged, the Arduino continues autonomously on the established wall-clock phase.
 *
 * Serial Commands (115200 baud):
 * - 'u' / 'U'   -> Switch to UV_DUTY profile (saved to EEPROM)
 * - 'a' / 'A'   -> Switch to AUDIOMOTH profile (saved to EEPROM)
 * - 'm' / 'M'   -> Toggle between UV_DUTY <-> AUDIOMOTH (saved to EEPROM)
 * - 't' / 'T'   -> In UV_DUTY: toggle 3-MIN <-> 15-SEC; in AUDIOMOTH: manual DOUBLE beep
 * - 'b' / 'B'   -> Manual DOUBLE beep (coupled in AUDIOMOTH, buzzer-only in UV_DUTY)
 * - 'p' / 'P'   -> PC-driven periodic trigger (with auto-timer race guard) & re-anchor
 * - 'f' / 'F'   -> Force immediate periodic trigger & re-anchor
 * - 'r' / 'R'   -> Re-trigger startup sequence for active profile
 * - "SYNC:<ms>" -> Phase-align fallback timer so next event fires in <ms> milliseconds
 * - '?' / 's'   -> Query active profile, sub-mode, sync status, and remaining time
 *
 * Pin Map:
 * - Pin 8:  Switched DC Output (via LTV-4N35 Optocoupler -> IRF520 Gate)
 * - Pin 9:  Piezo Buzzer (PKM22EPP-40, 4.0 kHz)
 * - Pin 2:  Tactile Pushbutton to GND (internal pullup)
 * - Pin 13: On-board indicator LED (LED_BUILTIN)
 */

#include <EEPROM.h>

const uint8_t OUTPUT_PIN = 8;
const uint8_t BUZZER_PIN = 9;
const uint8_t BUTTON_PIN = 2;
const unsigned int BUZZER_FREQ_HZ = 4000;

// Timing intervals
const unsigned long INTERVAL_3_MIN_MS  = 3UL * 60UL * 1000UL;   // 180,000 ms
const unsigned long INTERVAL_15_SEC_MS = 15UL * 1000UL;         //  15,000 ms
const unsigned long INTERVAL_30_MIN_MS = 30UL * 60UL * 1000UL;  // 1,800,000 ms
const unsigned long DEBOUNCE_MS        = 50UL;
const unsigned long PC_RACE_GUARD_MS   = 1500UL;
const unsigned long CMD_TIMEOUT_MS     = 250UL;

// EEPROM addresses for persisting active profile across reboots
const int EEPROM_MAGIC_ADDR   = 0;
const int EEPROM_PROFILE_ADDR = 1;
const uint8_t EEPROM_MAGIC_VAL = 0xBF;

enum Profile : uint8_t {
  PROFILE_UV_DUTY   = 0,
  PROFILE_AUDIOMOTH = 1
};

enum UvSubMode : uint8_t {
  UV_3_MIN  = 0,
  UV_15_SEC = 1
};

// Pulse/chirp patterns: alternating [ON, OFF, ON, ...] durations in milliseconds
const unsigned long UV_CHIRP_3MIN[] = {1000UL, 500UL, 1000UL, 500UL, 1000UL};
const uint8_t UV_CHIRP_3MIN_LEN = sizeof(UV_CHIRP_3MIN) / sizeof(UV_CHIRP_3MIN[0]);

const unsigned long UV_CHIRP_15S[]  = {120UL, 100UL, 120UL, 100UL, 120UL, 100UL, 120UL, 100UL, 120UL};
const uint8_t UV_CHIRP_15S_LEN  = sizeof(UV_CHIRP_15S) / sizeof(UV_CHIRP_15S[0]);

const unsigned long AM_SINGLE[]     = {1000UL};
const uint8_t AM_SINGLE_LEN     = sizeof(AM_SINGLE) / sizeof(AM_SINGLE[0]);

const unsigned long AM_DOUBLE[]     = {250UL, 200UL, 250UL};
const uint8_t AM_DOUBLE_LEN     = sizeof(AM_DOUBLE) / sizeof(AM_DOUBLE[0]);

const unsigned long AM_TRIPLE[]     = {1000UL, 1000UL, 1000UL, 1000UL, 1000UL};
const uint8_t AM_TRIPLE_LEN     = sizeof(AM_TRIPLE) / sizeof(AM_TRIPLE[0]);

// Profile and schedule state
Profile currentProfile = PROFILE_UV_DUTY;
UvSubMode uvSubMode = UV_3_MIN;
bool isOutputOn = false;

unsigned long cycleStartMs = 0;
unsigned long cycleDurationMs = INTERVAL_3_MIN_MS;
bool hasPcSync = false;
unsigned long lastAutoTimerFireMs = 0;
bool hasFiredAutoTimer = false;

// Non-blocking pattern engine state
const unsigned long *activePattern = nullptr;
uint8_t patternLength = 0;
uint8_t patternStep = 0;
unsigned long stepStartTime = 0;
bool patternActive = false;
bool patternCouplesOutput = false;
const char* currentPatternName = "IDLE";

// Button debounce state
bool lastButtonReading = HIGH;
bool stableButtonState = HIGH;
unsigned long lastDebounceTime = 0;

// Serial command buffer for multi-char commands (e.g., SYNC:180000)
char cmdBuffer[32];
uint8_t cmdBufferIdx = 0;
unsigned long cmdBufferStartMs = 0;

bool hasElapsed(unsigned long now, unsigned long start, unsigned long duration) {
  long delta = static_cast<long>(now - start);
  return delta >= 0 && static_cast<unsigned long>(delta) >= duration;
}

void setOutputHardware(bool active) {
  isOutputOn = active;
  digitalWrite(OUTPUT_PIN, active ? HIGH : LOW);
  digitalWrite(LED_BUILTIN, active ? HIGH : LOW);
}

void setBuzzerHardware(bool active) {
  if (active) {
    tone(BUZZER_PIN, BUZZER_FREQ_HZ);
  } else {
    noTone(BUZZER_PIN);
    digitalWrite(BUZZER_PIN, LOW);
  }
}

unsigned long getActiveIntervalMs() {
  if (currentProfile == PROFILE_AUDIOMOTH) {
    return INTERVAL_30_MIN_MS;
  }
  return (uvSubMode == UV_3_MIN) ? INTERVAL_3_MIN_MS : INTERVAL_15_SEC_MS;
}

void resetCycleTimer(unsigned long nowMs) {
  cycleStartMs = nowMs;
  cycleDurationMs = getActiveIntervalMs();
  hasFiredAutoTimer = false;
}

void logEvent(const char* reason) {
  Serial.print(F("STATE: "));
  Serial.print(isOutputOn ? F("ON ") : F("OFF"));
  Serial.print(F(" | PROFILE: "));
  Serial.print(currentProfile == PROFILE_UV_DUTY ? F("UV_DUTY") : F("AUDIOMOTH"));
  Serial.print(F(" | MODE: "));
  if (currentProfile == PROFILE_UV_DUTY) {
    Serial.print(uvSubMode == UV_3_MIN ? F("3-MIN") : F("15-SEC"));
    Serial.print(F(" | STEP: 0/0"));
  } else {
    Serial.print(currentPatternName);
    Serial.print(F(" | STEP: "));
    if (patternActive && patternCouplesOutput) {
      Serial.print(patternStep + 1);
      Serial.print(F("/"));
      Serial.print(patternLength);
    } else {
      Serial.print(F("0/0"));
    }
  }
  Serial.print(F(" | UPTIME_MS: "));
  Serial.print(millis());
  Serial.print(F(" | EVENT: "));
  Serial.println(reason);
}

void printStatusQuery() {
  logEvent("STATUS_QUERY");
  unsigned long intervalMs = getActiveIntervalMs();
  long delta = static_cast<long>(millis() - cycleStartMs);
  unsigned long elapsed = (delta > 0) ? static_cast<unsigned long>(delta) : 0UL;
  unsigned long remaining = (elapsed < cycleDurationMs) ? (cycleDurationMs - elapsed) : 0UL;

  Serial.print(F("[INFO] PROFILE: "));
  Serial.print(currentProfile == PROFILE_UV_DUTY ? F("UV_DUTY") : F("AUDIOMOTH"));
  Serial.print(F(" | SUBMODE: "));
  if (currentProfile == PROFILE_AUDIOMOTH) {
    Serial.print(F("30-MIN"));
  } else {
    Serial.print(uvSubMode == UV_3_MIN ? F("3-MIN") : F("15-SEC"));
  }
  Serial.print(F(" | PC_SYNC: "));
  Serial.print(hasPcSync ? F("ACTIVE") : F("STANDALONE"));
  Serial.print(F(" | INTERVAL_MS: "));
  Serial.print(intervalMs);
  Serial.print(F(" | FALLBACK_REMAINING_MS: "));
  Serial.println(remaining);
}

void stopPattern() {
  bool wasCoupled = patternCouplesOutput;
  patternActive = false;
  patternCouplesOutput = false;
  currentPatternName = "IDLE";
  setBuzzerHardware(false);
  if (wasCoupled) {
    setOutputHardware(false);
  }
}

void startPattern(const unsigned long *p, uint8_t length, const char* patternName,
                  bool couplesOutput, const char* reason) {
  stopPattern();
  activePattern = p;
  patternLength = length;
  patternStep = 0;
  stepStartTime = millis();
  patternActive = true;
  patternCouplesOutput = couplesOutput;
  currentPatternName = patternName;

  setBuzzerHardware(true);
  if (couplesOutput) {
    setOutputHardware(true);
  }
  if (reason != nullptr) {
    logEvent(reason);
  }
}

void enterProfile(Profile newProfile, bool saveToEeprom, const char* reason) {
  stopPattern();
  currentProfile = newProfile;
  if (saveToEeprom) {
    EEPROM.update(EEPROM_PROFILE_ADDR, static_cast<uint8_t>(newProfile));
  }

  resetCycleTimer(millis());
  hasPcSync = false;
  lastAutoTimerFireMs = 0;

  if (currentProfile == PROFILE_UV_DUTY) {
    uvSubMode = UV_3_MIN;
    setOutputHardware(true);
    logEvent(reason);
    startPattern(UV_CHIRP_3MIN, UV_CHIRP_3MIN_LEN, "CHIRP_3M", false, nullptr);
  } else {
    setOutputHardware(false);
    startPattern(AM_TRIPLE, AM_TRIPLE_LEN, "TRIPLE", true, reason);
  }
}

void toggleUvSubMode(const char* reason) {
  stopPattern();
  uvSubMode = (uvSubMode == UV_3_MIN) ? UV_15_SEC : UV_3_MIN;
  setOutputHardware(true);
  resetCycleTimer(millis());
  hasPcSync = false;

  logEvent(reason);
  if (uvSubMode == UV_3_MIN) {
    startPattern(UV_CHIRP_3MIN, UV_CHIRP_3MIN_LEN, "CHIRP_3M", false, nullptr);
  } else {
    startPattern(UV_CHIRP_15S, UV_CHIRP_15S_LEN, "CHIRP_15S", false, nullptr);
  }
}

void triggerPeriodicAction(const char* reason) {
  if (currentProfile == PROFILE_UV_DUTY) {
    setOutputHardware(!isOutputOn);
    logEvent(reason);
  } else {
    if (!patternActive) {
      startPattern(AM_SINGLE, AM_SINGLE_LEN, "SINGLE", true, reason);
    }
  }
}

void processMultiCharCommand(char *cmd) {
  if (cmd[0] == 'S' || cmd[0] == 's') {
    char *ptr = cmd + 1;
    // Match optional "YNC" prefix (case-insensitive)
    if ((ptr[0] == 'Y' || ptr[0] == 'y') &&
        (ptr[1] == 'N' || ptr[1] == 'n') &&
        (ptr[2] == 'C' || ptr[2] == 'c')) {
      ptr += 3;
    }
    if (*ptr == ':') {
      ptr++;
    }
    if (*ptr == '\0') {
      printStatusQuery();
      return;
    }

    char *endPtr = nullptr;
    unsigned long msUntilNext = strtoul(ptr, &endPtr, 10);
    if (endPtr != ptr && msUntilNext > 0) {
      unsigned long intervalMs = getActiveIntervalMs();
      unsigned long maxSyncMs = intervalMs + 1000UL;
      if (msUntilNext > maxSyncMs) {
        msUntilNext = maxSyncMs;
      }
      cycleStartMs = millis();
      cycleDurationMs = msUntilNext;
      hasPcSync = true;
      hasFiredAutoTimer = false;
      Serial.print(F("[INFO] PC_PHASE_SYNC | NEXT_MS: "));
      Serial.print(msUntilNext);
      Serial.print(F(" | UPTIME_MS: "));
      Serial.println(millis());
    }
  }
}

bool isValidSyncContinuationChar(char c) {
  if (c >= '0' && c <= '9') return true;
  return c == 'Y' || c == 'y' || c == 'N' || c == 'n' || c == 'C' || c == 'c' || c == ':';
}

void handleSerialCommands() {
  if (cmdBufferIdx > 0 && hasElapsed(millis(), cmdBufferStartMs, CMD_TIMEOUT_MS)) {
    cmdBufferIdx = 0;
  }

  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());

    if (c == '\r' || c == '\n') {
      if (cmdBufferIdx > 0) {
        cmdBuffer[cmdBufferIdx] = '\0';
        processMultiCharCommand(cmdBuffer);
        cmdBufferIdx = 0;
      }
      continue;
    }

    if (cmdBufferIdx > 0) {
      if (isValidSyncContinuationChar(c)) {
        if (cmdBufferIdx < sizeof(cmdBuffer) - 1) {
          cmdBuffer[cmdBufferIdx++] = c;
        }
        continue;
      }
      // Stray or non-SYNC byte: drop stale prefix and fall through to single-char handling
      cmdBufferIdx = 0;
    }

    if (cmdBufferIdx == 0) {
      if (c == 'u' || c == 'U') {
        enterProfile(PROFILE_UV_DUTY, true, "SERIAL_PROFILE_UV");
        continue;
      } else if (c == 'a' || c == 'A') {
        enterProfile(PROFILE_AUDIOMOTH, true, "SERIAL_PROFILE_AUDIOMOTH");
        continue;
      } else if (c == 'm' || c == 'M') {
        Profile nextProfile = (currentProfile == PROFILE_UV_DUTY) ? PROFILE_AUDIOMOTH : PROFILE_UV_DUTY;
        enterProfile(nextProfile, true, "SERIAL_PROFILE_TOGGLE");
        continue;
      } else if (c == 't' || c == 'T') {
        if (currentProfile == PROFILE_UV_DUTY) {
          toggleUvSubMode("SERIAL_SUBMODE_TOGGLE");
        } else if (!patternActive) {
          startPattern(AM_DOUBLE, AM_DOUBLE_LEN, "DOUBLE", true, "SERIAL_TRIGGER");
        }
        continue;
      } else if (c == 'b' || c == 'B') {
        if (!patternActive) {
          if (currentProfile == PROFILE_AUDIOMOTH) {
            startPattern(AM_DOUBLE, AM_DOUBLE_LEN, "DOUBLE", true, "SERIAL_TRIGGER");
          } else {
            startPattern(AM_DOUBLE, AM_DOUBLE_LEN, "DOUBLE", false, "SERIAL_MANUAL_BEEP");
          }
        }
        continue;
      } else if (c == 'p' || c == 'P') {
        unsigned long now = millis();
        if (hasFiredAutoTimer && !hasElapsed(now, lastAutoTimerFireMs, PC_RACE_GUARD_MS)) {
          // Fallback timer fired right before PC command arrived; re-anchor without double-firing
          resetCycleTimer(now);
          hasPcSync = true;
          logEvent("PC_SYNC_ACK");
        } else {
          resetCycleTimer(now);
          hasPcSync = true;
          triggerPeriodicAction("PC_TRIGGER");
        }
        continue;
      } else if (c == 'f' || c == 'F') {
        resetCycleTimer(millis());
        hasPcSync = true;
        triggerPeriodicAction("PC_TRIGGER");
        continue;
      } else if (c == 'r' || c == 'R') {
        enterProfile(currentProfile, false, "SCRIPT_STARTUP");
        continue;
      } else if (c == '?') {
        printStatusQuery();
        continue;
      } else if (c == 'S' || c == 's') {
        cmdBufferStartMs = millis();
        cmdBuffer[cmdBufferIdx++] = c;
      }
    }
  }
}

Profile loadProfileFromEeprom() {
  if (EEPROM.read(EEPROM_MAGIC_ADDR) != EEPROM_MAGIC_VAL) {
    EEPROM.update(EEPROM_MAGIC_ADDR, EEPROM_MAGIC_VAL);
    EEPROM.update(EEPROM_PROFILE_ADDR, static_cast<uint8_t>(PROFILE_UV_DUTY));
    return PROFILE_UV_DUTY;
  }
  uint8_t stored = EEPROM.read(EEPROM_PROFILE_ADDR);
  return (stored == static_cast<uint8_t>(PROFILE_AUDIOMOTH)) ? PROFILE_AUDIOMOTH : PROFILE_UV_DUTY;
}

void setup() {
  Serial.begin(115200);

  pinMode(OUTPUT_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  setOutputHardware(false);
  setBuzzerHardware(false);

  Serial.println(F("--- BLINKFYR UNIFIED FIRMWARE READY ---"));
  Serial.println(F("Baud: 115200 | Profiles: 'u' (UV_DUTY), 'a' (AUDIOMOTH), 'm' (toggle) | 't'/'b'/'p'/'r'/'?'"));

  Profile bootProfile = loadProfileFromEeprom();
  enterProfile(bootProfile, false, "BOOT_INIT");
}

void loop() {
  // 1. Process incoming USB serial commands (non-blocking)
  handleSerialCommands();

  // 2. Drift-free periodic schedule (re-sample millis() after serial IO to avoid underflow)
  unsigned long now = millis();
  if (hasElapsed(now, cycleStartMs, cycleDurationMs)) {
    cycleStartMs += cycleDurationMs;
    cycleDurationMs = getActiveIntervalMs();
    if (hasElapsed(now, cycleStartMs, cycleDurationMs)) {
      cycleStartMs = now;
    }
    lastAutoTimerFireMs = now;
    hasFiredAutoTimer = true;
    const char* eventReason = hasPcSync ? "TIMER_FALLBACK" : "TIMER_TRIGGER";
    triggerPeriodicAction(eventReason);
  }

  // 3. Debounced physical button on Pin 2
  now = millis();
  bool reading = digitalRead(BUTTON_PIN);
  if (reading != lastButtonReading) {
    lastDebounceTime = now;
  }
  if (hasElapsed(now, lastDebounceTime, DEBOUNCE_MS) && reading != stableButtonState) {
    stableButtonState = reading;
    if (stableButtonState == LOW) {
      if (currentProfile == PROFILE_UV_DUTY) {
        toggleUvSubMode("BUTTON_TOGGLE");
      } else if (!patternActive) {
        startPattern(AM_DOUBLE, AM_DOUBLE_LEN, "DOUBLE", true, "BUTTON_TRIGGER");
      }
    }
  }
  lastButtonReading = reading;

  // 4. Non-blocking pulse / chirp pattern engine
  now = millis();
  if (patternActive && hasElapsed(now, stepStartTime, activePattern[patternStep])) {
    patternStep++;
    stepStartTime = now;

    if (patternStep >= patternLength) {
      bool wasCoupled = patternCouplesOutput;
      patternActive = false;
      patternCouplesOutput = false;
      currentPatternName = "IDLE";
      setBuzzerHardware(false);
      if (wasCoupled) {
        setOutputHardware(false);
        logEvent("PATTERN_COMPLETE");
      }
    } else {
      bool stepOn = (patternStep % 2 == 0);
      setBuzzerHardware(stepOn);
      if (patternCouplesOutput) {
        setOutputHardware(stepOn);
        logEvent("PATTERN_STEP");
      }
    }
  }
}
