// Smart Water Conservation System - ESP32 firmware
// Control logic runs here, so the tap and leak protection work even without Wi-Fi.
#include <WiFi.h>
#include <HTTPClient.h>

// ---- EDIT THESE THREE LINES ----
const char* WIFI_SSID  = "Bilal";
const char* WIFI_PASS  = "WIFI_PASSWORD";
const char* SERVER_URL = "http://172.20.10.3:8000/api/telemetry";  // laptop IP printed by server.py
// --------------------------------

const int PIN_FLOW = 25, PIN_VALVE = 33, PIN_IR = 27, PIN_PUMP = 26;
const int RELAY_ON = HIGH;          // relay jumpers on H. Use LOW if the module is low-level trigger.
const int IR_DETECTED = LOW;        // common IR obstacle modules pull OUT low when they see something

const unsigned long HOLD_MS = 1000;       // keep running this long after the hand leaves
const unsigned long MAX_RUN_MS = 60000;   // automatic shut-off
const unsigned long NO_FLOW_MS = 5000;    // dry-run protection
const unsigned long SETTLE_MS = 1500;     // ignore pressure ripple after switching
const unsigned long WINDOW_MS = 2000;     // leak measuring window
const uint32_t LEAK_PULSES = 8;           // pulses per window that count as a leak

volatile uint32_t pulses = 0;
void IRAM_ATTR onPulse() { pulses++; }

enum Mode { AUTO, MANUAL, TEST };
volatile Mode mode = AUTO;
volatile bool valve = false, pump = false, irSeen = false;
const char* volatile alarmState = "none";
const char* volatile testResult = "none";
volatile int pendingCmd = 0;          // set by the network task, consumed by loop()
volatile unsigned long lastServerOk = 0;

const char* CMDS[] = {"", "auto", "manual", "valve_on", "valve_off", "pump_on", "pump_off",
                      "stop", "leak_test", "reset"};

unsigned long runStart = 0, lastFlow = 0, lastHand = 0, closedAt = 0, windowStart = 0, testStart = 0;
uint32_t lastPulses = 0, windowPulses = 0;
uint32_t bootId;

bool alarmed() { return strcmp(alarmState, "none") != 0; }

void setOutputs(bool v, bool p) {
  if (alarmed()) { v = false; p = false; }
  if (!p && pump) digitalWrite(PIN_PUMP, !RELAY_ON);          // stop pump before closing valve
  if (v != valve) {
    digitalWrite(PIN_VALVE, v ? RELAY_ON : !RELAY_ON);
    if (!v) closedAt = millis();
    delay(80);
  }
  if (p) digitalWrite(PIN_PUMP, RELAY_ON);
  valve = v;
  pump = p;
}

void raiseAlarm(const char* a) {
  alarmState = a;
  runStart = 0; windowStart = 0;     // restart the timers after a reset
  if (mode == TEST) mode = AUTO;
  setOutputs(false, false);
}

void handleCommand(int c) {
  String cmd = CMDS[c];
  if (cmd == "reset") { alarmState = "none"; testResult = "none"; mode = AUTO; closedAt = millis(); }
  else if (cmd == "stop") { mode = MANUAL; setOutputs(false, false); }
  else if (alarmed()) return;
  else if (cmd == "auto") { mode = AUTO; setOutputs(false, false); }
  else if (cmd == "manual") { mode = MANUAL; setOutputs(false, false); }
  else if (cmd == "leak_test") {
    mode = TEST; testResult = "running"; testStart = millis(); windowStart = 0;
    setOutputs(false, true);
  }
  else {                                  // manual switching
    mode = MANUAL;
    if (cmd == "valve_on") setOutputs(true, pump);
    if (cmd == "valve_off") setOutputs(false, false);
    if (cmd == "pump_on") setOutputs(true, true);   // never pump against a closed valve
    if (cmd == "pump_off") setOutputs(valve, false);
  }
}

void control() {
  unsigned long now = millis();
  uint32_t p = pulses;
  if (p != lastPulses) { lastFlow = now; lastPulses = p; }
  irSeen = digitalRead(PIN_IR) == IR_DETECTED;

  if (pendingCmd) { int c = pendingCmd; pendingCmd = 0; handleCommand(c); }
  if (alarmed()) return;

  // Lost the dashboard while in manual mode: fall back to the safe automatic mode.
  if (mode == MANUAL && millis() - lastServerOk > 5000) { mode = AUTO; setOutputs(false, false); }

  if (mode == AUTO) {
    if (irSeen) lastHand = millis();
    bool want = irSeen || (pump && millis() - lastHand < HOLD_MS);
    setOutputs(want, want);
  }

  now = millis();
  if (mode == TEST) {                       // pump against the closed valve: nothing should flow
    if (now - testStart >= SETTLE_MS && windowStart == 0) { windowStart = now; windowPulses = pulses; }
    if (windowStart && now - windowStart >= WINDOW_MS) {
      bool leak = pulses - windowPulses >= LEAK_PULSES;
      testResult = leak ? "fail" : "pass";
      mode = AUTO;
      setOutputs(false, false);
      if (leak) raiseAlarm("leak");
      windowStart = 0;
    }
    return;
  }

  if (!valve) {                             // passive leak watch while closed
    runStart = 0;
    if (now - closedAt < SETTLE_MS || windowStart == 0) { windowStart = now; windowPulses = pulses; }
    else if (now - windowStart >= WINDOW_MS) {
      if (pulses - windowPulses >= LEAK_PULSES) raiseAlarm("leak");
      windowStart = now; windowPulses = pulses;
    }
    return;
  }

  windowStart = 0;
  if (pump) {
    if (runStart == 0) { runStart = now; lastFlow = now; }
    if (now - lastFlow > NO_FLOW_MS) raiseAlarm("no_flow");
    else if (now - runStart > MAX_RUN_MS) raiseAlarm("max_run");
  } else runStart = 0;
}

// Networking runs on the other core so a slow request never delays the tap.
void network(void*) {
  for (;;) {
    if (WiFi.status() == WL_CONNECTED) {
      HTTPClient http;
      http.setConnectTimeout(1000);
      http.setTimeout(1500);
      if (http.begin(SERVER_URL)) {
        const char* modeName = mode == AUTO ? "auto" : mode == MANUAL ? "manual" : "test";
        char body[240];
        snprintf(body, sizeof(body),
          "{\"boot\":%lu,\"total_pulses\":%lu,\"ir\":%d,\"valve\":%d,\"pump\":%d,"
          "\"mode\":\"%s\",\"alarm\":\"%s\",\"test\":\"%s\"}",
          (unsigned long)bootId, (unsigned long)pulses, irSeen, valve, pump,
          modeName, alarmState, testResult);
        http.addHeader("Content-Type", "application/json");
        int code = http.POST(String(body));
        if (code == 200) {
          lastServerOk = millis();
          String reply = http.getString();
          for (int i = 1; i < 10; i++)
            if (reply == CMDS[i]) pendingCmd = i;
        } else {
          Serial.printf("Server error %d\n", code);
        }
        http.end();
      }
    } else {
      Serial.println("Waiting for Wi-Fi...");
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
    vTaskDelay(pdMS_TO_TICKS(400));
  }
}

void setup() {
  Serial.begin(115200);
  digitalWrite(PIN_VALVE, !RELAY_ON);
  digitalWrite(PIN_PUMP, !RELAY_ON);
  pinMode(PIN_VALVE, OUTPUT);
  pinMode(PIN_PUMP, OUTPUT);
  pinMode(PIN_IR, INPUT);
  pinMode(PIN_FLOW, INPUT);               // the 10k/20k divider already defines the level
  attachInterrupt(digitalPinToInterrupt(PIN_FLOW), onPulse, RISING);
  bootId = esp_random();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  xTaskCreatePinnedToCore(network, "net", 8192, nullptr, 1, nullptr, 0);
}

void loop() {
  control();
  static unsigned long lastPrint = 0;
  if (millis() - lastPrint > 1000) {      // Serial Monitor at 115200 for debugging
    lastPrint = millis();
    Serial.printf("IR=%d valve=%d pump=%d pulses=%lu alarm=%s IP=%s\n", irSeen, valve, pump,
                  (unsigned long)pulses, alarmState, WiFi.localIP().toString().c_str());
  }
  delay(20);
}
