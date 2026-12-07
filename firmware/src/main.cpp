// 32WBC - wireless boiler controller (ESP32)
// Copyright 2026 Farouk Majdoub
// SPDX-License-Identifier: AGPL-3.0-only
//
// main.cpp does the connectivity part: WiFi captive portal, MQTT, status LED,
// and the "set mode / set temperature" jobs. Everything about the boiler (UART
// bridge between control board and display, decoding, key injection, debug
// console on the programming port) lives in lib/BoilerLink. The bridge runs on
// its own core (BOILER_CORE, default 1); this file's work runs on core 0.
//
// MQTT topics and commands: docs/mqtt.md. Broker, credentials, topics and the
// access point password come from include/secrets.h (see secrets.example.h).
#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <string.h>

#include "boiler_config.h"
#include "boiler_link.h"
#include "secrets.h"

static const char *firm_ver = "32WBC Ver1.3 build 22nov26";

static const unsigned long STATE_SETTLE_MS = 400; // wait for mode/level/sanitary to settle, then publish once

static WiFiClient espClient;
static PubSubClient client(espClient);

static char topicRxDebug[64];
static char topicTxDebug[64];

// LED blink timing
static int ledState = LOW;
static unsigned long previousMillis = 0;
static unsigned long timerMillis = 0;
static long interval = 1000;
static int retryMQTT = 0;
static int retryWifi = 0;

// ---------------------------------------------------------------- boiler -> MQTT

static boiler_snapshot_t seenState;       // last state we looked at
static bool haveSeen = false;
static bool statePending = false;         // changed, not published yet
static unsigned long stateChangedMs = 0;

static bool same_state(const boiler_snapshot_t &a, const boiler_snapshot_t &b) {
  return a.mode == b.mode && a.heating_level == b.heating_level && a.sanitary_raw == b.sanitary_raw &&
         a.error_active == b.error_active && (!a.error_active || strcmp(a.error_code, b.error_code) == 0) &&
         a.in_boot == b.in_boot && a.ctrl_alive == b.ctrl_alive && a.disp_alive == b.disp_alive;
}

static void publish_status() {
  boiler_snapshot_t s;
  char json[900];
  if (!client.connected() || !boiler_link_snapshot(&s)) return;
  boiler_snapshot_to_json(&s, json, sizeof json);
  client.publish(Topic_Tx, json);
  seenState = s;
  haveSeen = true;
  statePending = false;
}

// publish on change only: same state = nothing sent
static void watch_boiler_state() {
  boiler_snapshot_t cur;
  boiler_event_t ev;
  while (boiler_link_next_event(&ev, 0)) {} // the event queue must be drained; events also appear in Topic_Tx/debug

  if (!boiler_link_snapshot(&cur)) return;
  unsigned long now = millis();
  if (!haveSeen || !same_state(cur, seenState)) {
    seenState = cur;
    haveSeen = true;
    statePending = true;
    stateChangedMs = now;
  }
  if (statePending && client.connected() && now - stateChangedMs >= STATE_SETTLE_MS) publish_status();
}

// ---------------------------------------------------------------- per-value topics

struct Field {
  const char *suffix;  // appended to Topic_Tx
  char topic[72];
  char pub[48];        // what was last published ("" = nothing yet)
  char cand[48];       // newest value seen
  char shown[48];      // what was last written to the console log
  unsigned long candMs;
};
static Field fields[] = {{"/Mode"}, {"/heater"}, {"/sanitaire"}, {"/Error"}, {"/Message"}, {"/Flame"}, {"/Screen"}, {"/heater/temp"}, {"/sanitaire/temp"}, {"/Temp"}};
enum { F_MODE, F_HEATER, F_SANITARY, F_ERROR, F_MESSAGE, F_FLAME, F_SCREEN, F_HEATER_TEMP, F_SANITARY_TEMP, F_TEMP, F_COUNT };
// Measured on a real boiler:
//   Tx/Temp            = actual boiler temperature in deg C (7-segment text with marker 'c'/'C'), "none" while off
//   Tx/heater/temp     = selected heating setpoint in deg C. Known only after the first heating dial click (real or ours):
//                        the display shows it for ~5 s after a click. "unknown" until then.
//   Tx/sanitaire/temp  = selected sanitary setpoint in deg C (the boiler sends it all the time on data channel 8)
// One dial click = 1 deg C on both dials.

// Level numbers (Rx/heater 1..7, Rx/sanitaire 1..7) are kept as shortcuts for the temperatures in the manual:
//   heating  : level 1..7 = 40 47 54 61 68 75 82
//   sanitary : level 1..7 = 36 40 44 48 52 56 60
static int heating_temp(int level) { return (level >= 1 && level <= 7) ? 40 + 7 * (level - 1) : -1; }
static int sanitary_temp(int level) { return (level >= 1 && level <= 7) ? 36 + 4 * (level - 1) : -1; }
static const int HEAT_MIN_C = 40, HEAT_MAX_C = 82, SAN_MIN_C = 36, SAN_MAX_C = 60;
// Flame (Tx only): off | on | 1..6. Icon = status byte 15 bit 0x01 (confirmed on a real boiler: it lit with the
// heating demand), hidden by the "no flame" cross (bit 0x02). Bar count: data channel 1 (byte 19 = 01, value in byte 20).
// Screen: what the display's dotted area shows ("info: pression circuit chauffage", "error: ...", "none").

static char topicRxMode[72];
static char topicTxModeResult[80];
static char topicTxStatus[72];

static void field_value(const boiler_snapshot_t &s, int f, char *out, size_t cap) {
  switch (f) {
    case F_MODE: snprintf(out, cap, "%s", boiler_mode_name(s.mode)); break;
    case F_HEATER:
      if (s.heating_level == 0xFF) snprintf(out, cap, "unknown"); else snprintf(out, cap, "%u", (unsigned)s.heating_level);
      break;
    case F_SANITARY:
      if (s.sanitary_raw == 0xFF) snprintf(out, cap, "unknown"); else snprintf(out, cap, "%u", (unsigned)s.sanitary_raw);
      break;
    case F_ERROR: snprintf(out, cap, "%s", s.error_active ? s.error_code : "none"); break;
    case F_MESSAGE: { // the dotted-area text the display shows for the error (byte 9 -> table)
      bool err_text = s.error_active && s.message_on_screen && !s.info_screen;
      const char *m = err_text ? boiler_describe_message(s.message_index) : NULL;
      if (!err_text) snprintf(out, cap, "none");
      else if (m) snprintf(out, cap, "%s", m);
      else snprintf(out, cap, "message 0x%02X", (unsigned)s.message_index);
      break;
    }
    case F_HEATER_TEMP:
      if (s.heat_set_c < 0) snprintf(out, cap, "unknown"); else snprintf(out, cap, "%d", (int)s.heat_set_c);
      break;
    case F_SANITARY_TEMP:
      if (s.san_set_c < 0) snprintf(out, cap, "unknown"); else snprintf(out, cap, "%d", (int)s.san_set_c);
      break;
    case F_TEMP:
      if (s.actual_c < 0) snprintf(out, cap, "none"); else snprintf(out, cap, "%d", (int)s.actual_c);
      break;
    case F_FLAME: boiler_snapshot_flame_text(&s, out, cap); break;
    case F_SCREEN: boiler_snapshot_screen_text(&s, out, cap); break;
  }
}

static void init_fields() {
  for (int f = 0; f < F_COUNT; f++) {
    snprintf(fields[f].topic, sizeof fields[f].topic, "%s%s", Topic_Tx, fields[f].suffix);
    fields[f].pub[0] = '\0';
    fields[f].cand[0] = '\0';
    fields[f].shown[0] = '\0';
  }
}

// one readable console line with every value, e.g.
//   STATE mode=winter heater=3/7 sanitaire=2/7 err=none flame=off screen=none
static void log_state_line() {
  boiler_logf("STATE mode=%s temp=%s heater_set=%s sanitaire_set=%s err=%s flame=%s screen=%s message=%s\n",
              fields[F_MODE].cand, fields[F_TEMP].cand, fields[F_HEATER_TEMP].cand, fields[F_SANITARY_TEMP].cand,
              fields[F_ERROR].cand, fields[F_FLAME].cand, fields[F_SCREEN].cand, fields[F_MESSAGE].cand);
}

// each value is logged (console) and published (MQTT) only when it changed and stayed the same for STATE_SETTLE_MS
static void publish_changed_fields() {
  boiler_snapshot_t s;
  bool logged = false;
  if (!boiler_link_snapshot(&s)) return;
  unsigned long now = millis();
  for (int f = 0; f < F_COUNT; f++) {
    char v[48];
    field_value(s, f, v, sizeof v);
    if (strcmp(v, fields[f].cand) != 0) {
      snprintf(fields[f].cand, sizeof fields[f].cand, "%s", v);
      fields[f].candMs = now;
    }
    if (strcmp(fields[f].cand, fields[f].shown) != 0 && now - fields[f].candMs >= STATE_SETTLE_MS) {
      boiler_logf("CHANGE %s: %s -> %s\n", fields[f].suffix + 1, fields[f].shown[0] ? fields[f].shown : "-", fields[f].cand);
      snprintf(fields[f].shown, sizeof fields[f].shown, "%s", fields[f].cand);
      logged = true;
    }
    if (client.connected() && strcmp(fields[f].cand, fields[f].pub) != 0 && now - fields[f].candMs >= STATE_SETTLE_MS) {
      client.publish(fields[f].topic, fields[f].cand);
      snprintf(fields[f].pub, sizeof fields[f].pub, "%s", fields[f].cand);
    }
  }
  if (logged) log_state_line();
}

static void forget_published_fields() { // after a reconnect: publish everything again
  for (int f = 0; f < F_COUNT; f++) fields[f].pub[0] = '\0';
}

// Topic_Rx = SYNC: all values again + the readable text
static void publish_sync() {
  boiler_snapshot_t s;
  char v[48], text[160], heat[8], san[8];
  if (!client.connected() || !boiler_link_snapshot(&s)) return;
  for (int f = 0; f < F_COUNT; f++) {
    field_value(s, f, v, sizeof v);
    client.publish(fields[f].topic, v);
    snprintf(fields[f].pub, sizeof fields[f].pub, "%s", v);
    snprintf(fields[f].cand, sizeof fields[f].cand, "%s", v);
  }
  if (s.heating_level == 0xFF) snprintf(heat, sizeof heat, "?"); else snprintf(heat, sizeof heat, "%u", (unsigned)s.heating_level);
  if (s.sanitary_raw == 0xFF) snprintf(san, sizeof san, "?"); else snprintf(san, sizeof san, "%u", (unsigned)s.sanitary_raw);
  snprintf(text, sizeof text, "Boiler mode is %s\nHeater : %s/7\nSanitaire : %s/7\nErr : %s", boiler_mode_name(s.mode), heat,
           san, s.error_active ? s.error_code : "none");
  client.publish(topicTxStatus, text);
}

// ---------------------------------------------------------------- Rx/Mode: press MODE until it matches

static const unsigned long MODE_PRESS_PERIOD_MS = 1000; // presses 1 s apart
static const int MODE_MAX_PRESSES = 4;                  // MODE cycles winter > summer > antifreeze > winter (3 modes)
static const unsigned long MODE_TIMEOUT_MS = 45000;     // give up after this long in total
static const unsigned long ONOFF_WAIT_MS = 8000;        // wait this long for the boiler to follow an ON/OFF press

// "off" is NOT in the MODE cycle: it is the ON/OFF key (tested on the bench: one press =
// off within about 1 s, the next press = back on in the previous mode)
static bool modeBusy = false;
static boiler_mode_t modeTarget = BOILER_MODE_UNKNOWN;
static int modePresses = 0;
static unsigned long modeLastPressMs = 0;
static unsigned long modeStartMs = 0;
static bool modeOnoffSent = false; // ON/OFF is pressed at most once per request (it toggles)

static void mode_result(const char *msg) {
  boiler_logf("MODE request: %s\n", msg);
  if (client.connected()) client.publish(topicTxModeResult, msg);
}

static bool parse_mode(const String &v, boiler_mode_t *out) {
  if (v.equalsIgnoreCase("winter")) *out = BOILER_MODE_WINTER;
  else if (v.equalsIgnoreCase("summer")) *out = BOILER_MODE_SUMMER;
  else if (v.equalsIgnoreCase("antifreeze")) *out = BOILER_MODE_ANTIFREEZE;
  else if (v.equalsIgnoreCase("off")) *out = BOILER_MODE_OFF;
  else return false;
  return true;
}

static void request_mode(const String &v) {
  boiler_mode_t t;
  boiler_snapshot_t s;
  if (!parse_mode(v, &t)) { mode_result("refused: use winter, summer, antifreeze or off"); return; }
  if (!boiler_link_snapshot(&s) || s.mode == BOILER_MODE_UNKNOWN || s.mode == BOILER_MODE_BOOT) {
    mode_result("refused: boiler mode not known yet (booting or no data)");
    return;
  }
  if (s.mode == t) { mode_result("already in that mode"); modeBusy = false; return; }
  modeTarget = t;
  modePresses = 0;
  modeOnoffSent = false;
  modeStartMs = millis();
  modeLastPressMs = modeStartMs - MODE_PRESS_PERIOD_MS; // first press at once
  modeBusy = true;
  boiler_logf("MODE request: %s -> %s\n", boiler_mode_name(s.mode), boiler_mode_name(t));
}

// called every app-task loop; presses MODE once per second until the boiler reports the target mode
static void mode_task() {
  boiler_snapshot_t s;
  unsigned long now = millis();
  if (!modeBusy) return;
  if (!boiler_link_snapshot(&s)) return;
  if (s.mode == modeTarget) {
    char msg[48];
    snprintf(msg, sizeof msg, "done: %s after %d press(es)", boiler_mode_name(s.mode), modePresses);
    mode_result(msg);
    modeBusy = false;
    return;
  }
  if (now - modeStartMs > MODE_TIMEOUT_MS) {
    mode_result("failed: timeout, target not reached");
    modeBusy = false;
    return;
  }
  if (s.mode == BOILER_MODE_BOOT || s.mode == BOILER_MODE_UNKNOWN) return; // boiler starting up: wait
  if (now - modeLastPressMs < MODE_PRESS_PERIOD_MS) return;

  if (modeTarget == BOILER_MODE_OFF || s.mode == BOILER_MODE_OFF) { // ON/OFF key, once
    if (modeOnoffSent) {
      if (now - modeLastPressMs > ONOFF_WAIT_MS) {
        mode_result("failed: boiler did not follow the ON/OFF key");
        modeBusy = false;
      }
      return;
    }
    // Real boiler: a short press (~0.25 s, 2 frames) switches both ways (no long hold needed).
    if (!boiler_link_command("onoff")) {
      mode_result("failed: key queue full");
      modeBusy = false;
      return;
    }
    modeOnoffSent = true;
    modeLastPressMs = now;
    return;
  }

  if (modePresses >= MODE_MAX_PRESSES) {
    mode_result("failed: target not reached, gave up");
    modeBusy = false;
    return;
  }
  if (!boiler_link_command("mode")) { mode_result("failed: key queue full"); modeBusy = false; return; }
  modePresses++;
  modeLastPressMs = now;
}

// ---------------------------------------------------------------- Rx/heater/temp, Rx/sanitaire/temp: set a temperature

// Real boiler: ONE dial click = 1 deg C on both dials. So a request is a temperature:
//   Rx/heater/temp = 40..82, Rx/sanitaire/temp = 36..60 (degrees C). Rx/heater and Rx/sanitaire (1..7) are shortcuts
//   for the level temperatures of the manual (heating 40 47 54 61 68 75 82, sanitary 36 40 44 48 52 56 60).
// The job sends a batch of clicks, waits, reads the setpoint the boiler reports, and repeats until it matches:
//   sanitary setpoint = data channel 8 (always available), heating setpoint = the number the display shows for ~5 s after
//   a heating click. If the heating setpoint is not known yet, ONE click is sent first to read it (setpoint moves +1).
// Results on Tx/heater/result and Tx/sanitaire/result.
static const unsigned long DIAL_CLICK_MS = 280;       // time budget per queued click (1 frame pressed + 1 released = ~0.25 s)
static const unsigned long DIAL_SETTLE_MS = 2000;     // extra wait after a batch before reading the setpoint
static const unsigned long DIAL_TIMEOUT_MS = 120000;
static const int DIAL_BATCH_MAX = 20;                 // clicks per batch (queue holds 64)

struct DialJob {
  const char *name;        // "heater" | "sanitaire"
  const char *keyUp;       // key names understood by boiler_link_command
  const char *keyDown;
  bool heating;            // true: heating setpoint, false: sanitary setpoint
  int minC, maxC;
  char topicRx[72];
  char topicRxTemp[80];    // Rx/heater/temp = degrees C
  char topicResult[80];
  bool busy;
  int target;              // deg C
  int presses;             // clicks sent so far
  int batches;
  int maxBatches;
  bool probed;             // heating: the probe click was sent
  unsigned long batchEndMs, startMs;
};
static DialJob heatJob = {"heater", "heating+", "heating-", true, 40, 82};
static DialJob sanJob = {"sanitaire", "sanitary+", "sanitary-", false, 36, 60};

static int dial_setpoint(const DialJob &j, const boiler_snapshot_t &s) { return j.heating ? s.heat_set_c : s.san_set_c; }

static void dial_result(DialJob &j, const char *msg) {
  boiler_logf("%s request: %s\n", j.name, msg);
  if (client.connected()) client.publish(j.topicResult, msg);
}

// target in deg C
static void request_dial_c(DialJob &j, int target) {
  boiler_snapshot_t s;
  int cur;
  if (target < j.minC || target > j.maxC) {
    char m[64];
    snprintf(m, sizeof m, "refused: send a temperature %d..%d", j.minC, j.maxC);
    dial_result(j, m);
    return;
  }
  if (!boiler_link_snapshot(&s) || s.mode == BOILER_MODE_UNKNOWN || s.mode == BOILER_MODE_BOOT || s.mode == BOILER_MODE_OFF) {
    dial_result(j, "refused: boiler off, booting or no data");
    return;
  }
  cur = dial_setpoint(j, s);
  if (cur == target) { dial_result(j, "already at that temperature"); j.busy = false; return; }
  j.target = target;
  j.presses = 0;
  j.batches = 0;
  j.maxBatches = (cur < 0 ? 0 : abs(target - cur) / DIAL_BATCH_MAX) + 6; // spare batches in case clicks are missed
  j.probed = false;
  j.startMs = millis();
  j.batchEndMs = j.startMs; // first batch at once
  j.busy = true;
  boiler_logf("%s request: %d -> %d C\n", j.name, cur, target);
}

// "+1" / "-1" / "+5": relative degrees, plain clicks (no waiting for the display, works while the setpoint is unknown)
static bool request_dial_relative(DialJob &j, const String &v) {
  char cmd[24], m[48];
  int d;
  if (v.length() < 2 || (v[0] != '+' && v[0] != '-')) return false;
  d = v.toInt();
  if (d == 0 || abs(d) > 20) { dial_result(j, "refused: use +1 or -1 (up to 20)"); return true; }
  snprintf(cmd, sizeof cmd, "%s %d", d > 0 ? j.keyUp : j.keyDown, abs(d));
  if (!boiler_link_command(cmd)) { dial_result(j, "failed: key queue full"); return true; }
  snprintf(m, sizeof m, "done: %+d C sent (watch %s/temp)", d, j.name);
  dial_result(j, m);
  return true;
}

// Rx/heater = 1..7, Rx/sanitaire = 1..7: the level shortcuts; "+1"/"-1" = one degree
static void request_dial(DialJob &j, const String &v) {
  int level;
  if (request_dial_relative(j, v)) return;
  level = v.toInt();
  if (v.length() == 0 || level < 1 || level > 7) {
    dial_result(j, "refused: send a level 1..7 (or use .../temp with degrees C)");
    return;
  }
  request_dial_c(j, j.heating ? heating_temp(level) : sanitary_temp(level));
}

// Rx/heater/temp = 54, Rx/sanitaire/temp = 48: degrees C
static void request_dial_temp(DialJob &j, const String &v) {
  int t;
  if (request_dial_relative(j, v)) return;
  t = v.toInt();
  if (v.length() == 0 || (t == 0 && v[0] != '0')) {
    dial_result(j, "refused: send degrees C, e.g. 54");
    return;
  }
  request_dial_c(j, t);
}

static void dial_task(DialJob &j) {
  boiler_snapshot_t s;
  unsigned long now = millis();
  int cur, delta, n;
  if (!j.busy || !boiler_link_snapshot(&s)) return;
  if (now - j.startMs > DIAL_TIMEOUT_MS || s.mode == BOILER_MODE_OFF || s.mode == BOILER_MODE_BOOT) {
    dial_result(j, "failed: timeout or boiler off");
    j.busy = false;
    return;
  }
  if ((long)(now - j.batchEndMs) < 0) return; // the last batch is still being sent / settling
  cur = dial_setpoint(j, s);
  if (cur == j.target) {
    char msg[64];
    snprintf(msg, sizeof msg, "done: %d C after %d click(s)", cur, j.presses);
    dial_result(j, msg);
    j.busy = false;
    return;
  }
  if (j.batches >= j.maxBatches) {
    dial_result(j, "failed: target not reached, gave up");
    j.busy = false;
    return;
  }
  if (cur < 0) { // heating setpoint unknown: one click up, the display then shows the new setpoint
    if (j.probed) { // already tried once and nothing was shown
      if (j.batches >= 3) { dial_result(j, "failed: could not read the heating setpoint"); j.busy = false; return; }
    }
    if (!boiler_link_command(j.keyUp)) { dial_result(j, "failed: key queue full"); j.busy = false; return; }
    j.probed = true;
    j.batches++;
    j.presses++;
    j.batchEndMs = now + DIAL_CLICK_MS + DIAL_SETTLE_MS;
    return;
  }
  delta = j.target - cur;
  n = abs(delta) > DIAL_BATCH_MAX ? DIAL_BATCH_MAX : abs(delta);
  {
    char cmd[24];
    snprintf(cmd, sizeof cmd, "%s %d", delta > 0 ? j.keyUp : j.keyDown, n);
    if (!boiler_link_command(cmd)) {
      dial_result(j, "failed: key queue full");
      j.busy = false;
      return;
    }
  }
  j.batches++;
  j.presses += n;
  j.batchEndMs = now + (unsigned long)n * DIAL_CLICK_MS + DIAL_SETTLE_MS;
}

// ---------------------------------------------------------------- debug mirror

struct DebugLine {
  char text[200];
};
static QueueHandle_t debugQ;

// called by the library from its own tasks: must not block
static void debug_tap(const char *line, size_t len) {
  DebugLine d;
  size_t n = len < sizeof d.text - 1 ? len : sizeof d.text - 1;
  memcpy(d.text, line, n);
  d.text[n] = '\0';
  xQueueSend(debugQ, &d, 0);
}

// Topic_Tx/debug is OFF after every boot. "debug on" on Topic_Rx/debug starts it, "debug off" stops it, and it
// switches itself off after DEBUG_AUTO_OFF_MS so it never runs all day by mistake. Any other command sent to
// Topic_Rx/debug (stats, press ...) still gets its answer for DEBUG_ANSWER_MS.
static const unsigned long DEBUG_AUTO_OFF_MS = 10UL * 60UL * 1000UL;
static const unsigned long DEBUG_ANSWER_MS = 3000;
static bool debugOn = false;
static unsigned long debugOnMs = 0;
static unsigned long debugAnswerUntilMs = 0;

static void set_debug(bool on) {
  debugOn = on;
  debugOnMs = millis();
  boiler_logf("debug mirror to MQTT: %s%s\n", on ? "ON (auto off in 10 min)" : "OFF", "");
  if (client.connected()) client.publish(topicTxDebug, on ? "debug on" : "debug off");
}

static void publish_debug() {
  DebugLine d;
  unsigned long now = millis();
  if (debugOn && now - debugOnMs > DEBUG_AUTO_OFF_MS) set_debug(false);
  bool sending = debugOn || (long)(debugAnswerUntilMs - now) > 0;
  for (int i = 0; i < 8 && xQueueReceive(debugQ, &d, 0) == pdTRUE; i++) {
    if (sending && client.connected()) client.publish(topicTxDebug, d.text);
  }
}

// ---------------------------------------------------------------- MQTT

static void callback(char *topic, byte *message, unsigned int length) {
  String messageTemp;
  for (unsigned int i = 0; i < length; i++) messageTemp += (char)message[i];
  messageTemp.trim();
  boiler_logf("MQTT %s: %s\n", topic, messageTemp.c_str());

  if (String(topic) == topicRxDebug) { // "debug on" | "debug off" | any console command, e.g. "press 4 02", "stats"
    if (messageTemp.equalsIgnoreCase("debug on") || messageTemp.equalsIgnoreCase("debug_on")) { set_debug(true); return; }
    if (messageTemp.equalsIgnoreCase("debug off") || messageTemp.equalsIgnoreCase("debug_off")) { set_debug(false); return; }
    debugAnswerUntilMs = millis() + DEBUG_ANSWER_MS;
    if (!boiler_link_command(messageTemp.c_str())) boiler_logf("debug command queue full, ignored\n");
    return;
  }
  if (String(topic) == topicRxMode) { // Rx/Mode = winter|summer|antifreeze|off
    request_mode(messageTemp);
    return;
  }
  if (String(topic) == heatJob.topicRxTemp) { request_dial_temp(heatJob, messageTemp); return; }
  if (String(topic) == sanJob.topicRxTemp) { request_dial_temp(sanJob, messageTemp); return; }
  if (String(topic) == heatJob.topicRx) { // Rx/heater = 0..7
    request_dial(heatJob, messageTemp);
    return;
  }
  if (String(topic) == sanJob.topicRx) { // Rx/sanitaire = 0..7
    request_dial(sanJob, messageTemp);
    return;
  }
  if (String(topic) != Topic_Rx) return;
  if (messageTemp.equalsIgnoreCase("SYNC")) {
    publish_sync();
    return;
  }

  // key presses: "mode", "heating+", "heating-", "sanitary+", "sanitary-" [+ repeat count]
  boiler_key_t key;
  int sp = messageTemp.indexOf(' ');
  String first = (sp < 0) ? messageTemp : messageTemp.substring(0, sp);
  if (boiler_key_parse(first.c_str(), &key)) {
    if (key > BOILER_KEY_SAN_DOWN) { // reset, on/off, menu... only through Rx/debug, on purpose
      boiler_logf("key '%s' is not allowed on the Rx topic (use Rx/debug)\n", first.c_str());
      return;
    }
    if (!boiler_link_command(messageTemp.c_str())) boiler_logf("key command queue full, ignored\n");
    return;
  }

  if (messageTemp == "sysinfo") {
    char info[96];
    String ip = WiFi.localIP().toString();
    snprintf(info, sizeof info, "local ip adress : %s, WLAN signal strenght : %d ", ip.c_str(), WiFi.RSSI());
    client.publish(Topic_Tx, info);
  } else if (messageTemp == "restart") {
    ESP.restart();
  } else if (messageTemp == "reset_connexion") {
    WiFiManager wm;
    wm.resetSettings();
    ESP.restart();
  } else if (messageTemp == "version") {
    client.publish(Topic_Tx, firm_ver);
  } else if (messageTemp == "OTA") {
    digitalWrite(PIN_LED, HIGH);
    client.publish(Topic_Tx, "OTA UPDATE, STARTING AP ");
    WiFiManager wm;
    wm.setConfigPortalTimeout(300); // 5 min: enough to join the AP and upload the .bin on /update
    wm.startConfigPortal(ID_Device, AP_Password);
    digitalWrite(PIN_LED, LOW);
  } else if (messageTemp == "status") {
    publish_status();
  }
}

static void reconnect() {
  if (client.connected()) return;
  boiler_logf("Attempting MQTT connection...\n");
  if (client.connect(ID_Device, Client_Num, Pass_Cli)) {
    boiler_logf("CONNECTED TO MQTT SERVER\n");
    client.subscribe(Topic_Rx);
    client.subscribe(topicRxDebug);
    client.subscribe(topicRxMode);
    client.subscribe(heatJob.topicRx);
    client.subscribe(sanJob.topicRx);
    client.subscribe(heatJob.topicRxTemp);
    client.subscribe(sanJob.topicRxTemp);
    forget_published_fields();
    publish_status();
  } else {
    retryMQTT = 10;
    boiler_logf("MQTT ERROR = %d, RETRY\n", client.state());
  }
}

// ---------------------------------------------------------------- app task (core 0)

static void app_task(void *) {
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_PAIR, INPUT_PULLDOWN);

  client.setServer(mqtt_server, 1883);
  client.setCallback(callback);
  client.setBufferSize(1024); // the status JSON is longer than the 256 byte default

  delay(1000);
  digitalWrite(PIN_LED, HIGH); // LED on while the WiFi portal / connection is being set up

  // Captive portal
  WiFiManager wm;
  delay(2000);
  WiFi.setAutoReconnect(true);
  if (digitalRead(PIN_PAIR) == HIGH) wm.resetSettings(); // reset settings if button pressed
  wm.setConfigPortalTimeout(180);
  wm.autoConnect(ID_Device, AP_Password); // password protected AP

  digitalWrite(PIN_LED, LOW);

  for (;;) {
    // --------------- keep WiFi and MQTT connected ---------------
    if (WiFi.status() != WL_CONNECTED && retryWifi == 0) {
      boiler_logf("Lost connection. Attempting reconnection...\n");
      WiFi.reconnect();
      retryWifi = 10;
    }
    if (!client.connected() && retryMQTT == 0) reconnect();
    client.loop();

    // --------------- boiler -> MQTT ---------------
    watch_boiler_state(); // Topic_Tx, only on change
    publish_changed_fields(); // Topic_Tx/Mode, /heater, /sanitaire, /Error, only on change
    mode_task();              // Rx/Mode: press MODE until the target is reached
    dial_task(heatJob);       // Rx/heater: turn the heating dial to the level
    dial_task(sanJob);        // Rx/sanitaire: turn the sanitary dial to the level
    publish_debug();      // Topic_Tx/debug

    unsigned long currentMillis = millis();

    // --------------- 1 s timer ---------------
    if (currentMillis - timerMillis > 1000) {
      timerMillis = currentMillis;
      if (retryMQTT > 0) retryMQTT--;
      if (retryWifi > 0) retryWifi--;
    }

    // --------------- LED status ---------------
    if (currentMillis - previousMillis > (unsigned long)interval) {
      previousMillis = currentMillis;
      if (!client.connected()) {
        if (ledState == LOW) { ledState = HIGH; interval = 30; }
        else { ledState = LOW; interval = 10000; }
      } else {
        if (ledState == LOW) { ledState = HIGH; interval = 30; }
        else { ledState = LOW; interval = 2000; }
      }
      digitalWrite(PIN_LED, ledState);
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void setup() {
  snprintf(topicRxDebug, sizeof topicRxDebug, "%s/debug", Topic_Rx);
  snprintf(topicTxDebug, sizeof topicTxDebug, "%s/debug", Topic_Tx);
  snprintf(topicRxMode, sizeof topicRxMode, "%s/Mode", Topic_Rx);
  snprintf(topicTxModeResult, sizeof topicTxModeResult, "%s/Mode/result", Topic_Tx);
  snprintf(topicTxStatus, sizeof topicTxStatus, "%s/Status", Topic_Tx);
  snprintf(heatJob.topicRx, sizeof heatJob.topicRx, "%s/heater", Topic_Rx);
  snprintf(heatJob.topicRxTemp, sizeof heatJob.topicRxTemp, "%s/heater/temp", Topic_Rx);
  snprintf(sanJob.topicRxTemp, sizeof sanJob.topicRxTemp, "%s/sanitaire/temp", Topic_Rx);
  snprintf(heatJob.topicResult, sizeof heatJob.topicResult, "%s/heater/result", Topic_Tx);
  snprintf(sanJob.topicRx, sizeof sanJob.topicRx, "%s/sanitaire", Topic_Rx);
  snprintf(sanJob.topicResult, sizeof sanJob.topicResult, "%s/sanitaire/result", Topic_Tx);
  init_fields();
  debugQ = xQueueCreate(24, sizeof(DebugLine));

  boiler_link_begin_arduino();                    // UART bridge + decoding + debug console (own core)
  boiler_link_set_tap(debug_tap, BOILER_RAW_CHANGED); // mirror of the debug text for Topic_Tx/debug
  boiler_logf("%s\n", firm_ver);
  xTaskCreatePinnedToCore(app_task, "app", 12288, NULL, 1, NULL, 0); // WiFi / MQTT / LED on core 0
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000)); // all work is in the two tasks
}
