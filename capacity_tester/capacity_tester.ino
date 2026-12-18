// 18650 capacity tester, one cell, Serial output only
// Arduino Nano + 10 ohm 10W resistors in parallel, D4184 opto MOSFET module, 2 x 10k
//
//   cell(+)        A0   (through 10k)
//   LOAD           A1   (through 10k)
//   module PWM     D9
//   module +       10 V (boost converter: Nano 5V in, 10 V out)
//   module -, module GND, cell(-), converter VIN-/VOUT-  ->  Nano GND
//
// The module halves its + voltage for the gate, so 5 V on + is not enough.
// Never connect the 10 V output to any Nano pin. Power the Nano from USB only.

// ---- Measure these with a multimeter and edit ----
const float VCC_VOLTS = 5.23;  // actual voltage on the Nano 5V pin
const float R_OHMS    = 5.0;   // actual value of the load resistors joined in parallel

// ---- Settings ----
const float CUTOFF_VOLTS    = 3.00;  // stop discharging at this cell voltage (under load)
const float MIN_START_VOLTS = 4.00;  // refuse to start if the cell is not charged
const float MAX_SAFE_VOLTS  = 4.35;  // above this: wrong wiring, wrong cell or wrong VCC_VOLTS
const float MIN_CURRENT_RATIO = 0.80;  // below this fraction of V/R the load is not working
const byte  STABLE_SAMPLES    = 5;     // samples needed to start, or to report a fault

const byte PIN_CELL  = A0;
const byte PIN_DRAIN = A1;
const byte PIN_GATE  = 9;
const unsigned long SAMPLE_MS = 1000;
const byte LOG_EVERY = 10;  // seconds

enum State { WAITING, RUNNING, DONE };

struct Cell {
  State state;
  bool fault;
  bool loadSeen;  // true once normal load current was measured
  byte count;     // consecutive samples: good voltage (WAITING) or low current (RUNNING)
  float volts, amps, mAh, mWh;
  unsigned long startMs, lastMs;
};
Cell c;

float readVolts(byte pin) {
  analogRead(pin);  // discard the first reading after switching input
  unsigned long sum = 0;
  for (byte i = 0; i < 32; i++) sum += analogRead(pin);
  return (sum / 32.0) * VCC_VOLTS / 1024.0;
}

void printStatus() {
  if (c.state == WAITING) {
    Serial.print(F("waiting for a charged cell, "));
    Serial.print(c.volts, 3);
    Serial.println(F(" V"));
    return;
  }
  if (c.state == RUNNING) {
    Serial.print(c.volts, 3);
    Serial.print(F(" V, "));
    Serial.print(c.amps * 1000.0, 0);
    Serial.print(F(" mA, "));
  } else if (c.fault) {
    Serial.print(F("ERROR: load current too low. Partial: "));
  } else {
    Serial.print(F("DONE  "));
  }
  Serial.print(c.mAh, 0);
  Serial.print(F(" mAh, "));
  Serial.print(c.mWh / 1000.0, 2);
  Serial.print(F(" Wh, "));
  Serial.print((c.lastMs - c.startMs) / 60000.0, 1);
  Serial.println(F(" min"));
}

void updateWaiting() {
  if (c.volts < MIN_START_VOLTS || c.volts > MAX_SAFE_VOLTS) {
    c.count = 0;
    return;
  }
  if (++c.count < STABLE_SAMPLES) return;
  c.count = 0;
  c.loadSeen = false;
  c.mAh = c.mWh = 0;
  c.startMs = c.lastMs = millis();
  c.state = RUNNING;
  digitalWrite(PIN_GATE, HIGH);
  Serial.println(F("start"));
}

void updateRunning() {
  c.amps = (c.volts - readVolts(PIN_DRAIN)) / R_OHMS;
  if (c.amps < 0) c.amps = 0;

  unsigned long now = millis();
  float hours = (now - c.lastMs) / 3600000.0;
  c.lastMs = now;
  c.mAh += c.amps * 1000.0 * hours;
  c.mWh += c.amps * c.volts * 1000.0 * hours;

  if (c.amps < MIN_CURRENT_RATIO * c.volts / R_OHMS) {
    c.count++;
  } else {
    c.count = 0;
    c.loadSeen = true;
  }
  bool noLoad = c.count >= STABLE_SAMPLES;
  if (c.volts > CUTOFF_VOLTS && !noLoad) return;

  digitalWrite(PIN_GATE, LOW);
  c.count = 0;
  if (!c.loadSeen) {  // never really started: no cell, or wiring problem
    c.state = WAITING;
    Serial.println(F("no load current, check cell and wiring"));
    return;
  }
  c.fault = noLoad;
  c.state = DONE;
  printStatus();
}

void setup() {
  digitalWrite(PIN_GATE, LOW);
  pinMode(PIN_GATE, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);
  Serial.begin(115200);
  Serial.println(F("18650 capacity tester, MOSFET"));
}

void loop() {
  static unsigned long tick = 0;
  static byte seconds = 0;
  if (millis() - tick < SAMPLE_MS) return;
  tick = millis();
  bool logNow = ++seconds >= LOG_EVERY;
  if (logNow) seconds = 0;

  c.volts = readVolts(PIN_CELL);
  if (c.state == WAITING) updateWaiting();
  else if (c.state == RUNNING) updateRunning();
  if (logNow) printStatus();
  digitalWrite(LED_BUILTIN, c.state == DONE ? HIGH : LOW);  // L lights when the measurement is done
}
