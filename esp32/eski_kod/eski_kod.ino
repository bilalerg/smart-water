#include <Arduino.h>

constexpr uint8_t PUMP_PIN = 26;
constexpr uint8_t VALVE_PIN = 33;
constexpr uint8_t IR_PIN = 27;
constexpr uint8_t FLOW_PIN = 25;

constexpr bool RELAY_ACTIVE_LOW = false;
constexpr bool IR_ACTIVE_LOW = true;

constexpr uint8_t RELAY_ON =
    RELAY_ACTIVE_LOW ? LOW : HIGH;
constexpr uint8_t RELAY_OFF =
    RELAY_ACTIVE_LOW ? HIGH : LOW;

constexpr unsigned long IR_DEBOUNCE_MS = 50;
constexpr unsigned long PUMP_DELAY_MS = 10000;

constexpr unsigned long LEAK_GRACE_MS = 2000;
constexpr unsigned long LEAK_WINDOW_MS = 1000;
constexpr uint32_t LEAK_MIN_PULSES = 3;

constexpr unsigned long REPORT_MS = 1000;
constexpr double PULSES_PER_LITRE = 450.0;

portMUX_TYPE flowMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t flowPulseCount = 0;

bool pumpOn = false;
bool valveOpen = false;
bool leakLocked = false;

bool handPresent = false;
bool lastRawHand = false;
unsigned long handChangedMs = 0;

unsigned long valveClosedMs = 0;
bool leakWindowActive = false;
unsigned long leakWindowStartedMs = 0;
uint32_t leakWindowStartPulses = 0;

unsigned long previousReportMs = 0;
uint32_t previousReportPulses = 0;
double totalLitres = 0.0;
void IRAM_ATTR onFlowPulse() {
  portENTER_CRITICAL_ISR(&flowMux);
  ++flowPulseCount;
  portEXIT_CRITICAL_ISR(&flowMux);
}

uint32_t readFlowPulses() {
  portENTER_CRITICAL(&flowMux);
  uint32_t count = flowPulseCount;
  portEXIT_CRITICAL(&flowMux);
  return count;
}


void setPump(bool on) {
  digitalWrite(PUMP_PIN, on ? RELAY_ON : RELAY_OFF);
  pumpOn = on;
}

void setValve(bool open) {
  digitalWrite(VALVE_PIN, open ? RELAY_ON : RELAY_OFF);
  valveOpen = open;
}


bool rawHandDetected() {
  return digitalRead(IR_PIN) ==
         (IR_ACTIVE_LOW ? LOW : HIGH);
}

void updateHandSensor(unsigned long now) {
  bool raw = rawHandDetected();

  if (raw != lastRawHand) {
    lastRawHand = raw;
    handChangedMs = now;
  }

  if (now - handChangedMs >= IR_DEBOUNCE_MS) {
    handPresent = raw;
  }
}
void emergencyShutdown() {
  leakLocked = true;
  setPump(false);
  setValve(false);
  leakWindowActive = false;

  Serial.println(
      "LEAK ALERT: Flow detected while valve is closed!");
  Serial.println(
      "LOCKED: Pump OFF, valve CLOSED. Fix leak, then reset.");
}

void monitorClosedValve(unsigned long now) {
  if (leakLocked || valveOpen) {
    return;
  }

  if (now - valveClosedMs < LEAK_GRACE_MS) {
    return;
  }

  if (!leakWindowActive) {
    leakWindowActive = true;
    leakWindowStartedMs = now;
    leakWindowStartPulses = readFlowPulses();
    return;
  }

  if (now - leakWindowStartedMs >= LEAK_WINDOW_MS) {
    uint32_t current = readFlowPulses();
    uint32_t pulses = current - leakWindowStartPulses;

    if (pulses >= LEAK_MIN_PULSES) {
      emergencyShutdown();
      return;
    }

    leakWindowStartedMs = now;
    leakWindowStartPulses = current;
  }
}
void controlFaucet(unsigned long now) {
  if (leakLocked) {
    return;
  }

  if (handPresent) {
    if (!valveOpen) {
      setValve(true);
      setPump(true);
      leakWindowActive = false;

      Serial.println("HAND: Valve OPEN, pump ON.");
    }
    return;
  }

  if (valveOpen) {
    setValve(false);
    valveClosedMs = now;
    leakWindowActive = false;

    Serial.println(
        "NO HAND: Valve CLOSED. Pump stops after 10 seconds.");
  }

  if (pumpOn && now - valveClosedMs >= PUMP_DELAY_MS) {
    setPump(false);
    Serial.println("Pump OFF: 10-second delay completed.");
  }
}


void resetSystem() {
  if (rawHandDetected() || handPresent) {
    Serial.println("RESET: Remove your hand first, then send R.");
    return;
  }

  setPump(false);
  setValve(false);

  leakLocked = false;
  leakWindowActive = false;
  valveClosedMs = millis();

  Serial.println("RESET: Ready. Waiting for a hand.");
}
void reportStatus(unsigned long now) {
  unsigned long elapsed = now - previousReportMs;

  if (elapsed < REPORT_MS) {
    return;
  }

  uint32_t current = readFlowPulses();
  uint32_t pulses = current - previousReportPulses;

  double litres = pulses / PULSES_PER_LITRE;
  double flowRate = litres * 60000.0 / elapsed;
  totalLitres += litres;

  previousReportMs = now;
  previousReportPulses = current;

  Serial.printf(
      "[%s] Hand=%s | Pump=%s | Valve=%s | "
      "Flow=%.2f L/min | Total=%.3f L | Pulses=%lu\n",
      leakLocked ? "LEAK LOCKED" : "READY",
      handPresent ? "YES" : "NO",
      pumpOn ? "ON" : "OFF",
      valveOpen ? "OPEN" : "CLOSED",
      flowRate,
      totalLitres,
      static_cast<unsigned long>(pulses));
}
void setup() {
  digitalWrite(PUMP_PIN, RELAY_OFF);
  digitalWrite(VALVE_PIN, RELAY_OFF);

  pinMode(PUMP_PIN, OUTPUT);
  pinMode(VALVE_PIN, OUTPUT);

  setPump(false);
  setValve(false);

  pinMode(IR_PIN, INPUT_PULLUP);

  pinMode(FLOW_PIN, INPUT);

  Serial.begin(115200);

  attachInterrupt(
      digitalPinToInterrupt(FLOW_PIN),
      onFlowPulse,
      RISING);

  unsigned long now = millis();
  lastRawHand = rawHandDetected();
  handChangedMs = now;
  valveClosedMs = now;
  previousReportMs = now;

  Serial.println("BOOT: Smart faucet ready.");
  Serial.println("Place hand near IR sensor to start water.");
  Serial.println("Send R to reset after fixing a leak.");
}


void loop() {
  unsigned long now = millis();

  updateHandSensor(now);

  monitorClosedValve(now);

  if (Serial.available() > 0) {
    char command = static_cast<char>(Serial.read());

    if (command == 'R' || command == 'r') {
      resetSystem();
    }
  }

  now = millis();
  controlFaucet(now);
  reportStatus(now);
}
