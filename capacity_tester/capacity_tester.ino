// 18650 capacity tester, 1 or 2 independent channels
// Arduino Nano + per channel: 2 x 10 ohm 10W in parallel, D4184 opto MOSFET module, 2 x 10k
//
//               channel 1   channel 2
//   cell(+)        A0          A2       (through 10k)
//   LOAD           A1          A3       (through 10k)
//   module PWM     D9          D10
//   module +       10 V        10 V     (boost converter: Nano 5V in, 10 V out)
//   module -, module GND, cell(-), converter VIN-/VOUT-  ->  Nano GND
//
// The module halves its + voltage for the gate, so 5 V on + is not enough.
// Never connect the 10 V output to any Nano pin.
//
// Never join the two cell(+) terminals. Power the Nano from USB only.

const byte CHANNELS = 1;  // set to 2 to use both channels

// ---- Measure these with a multimeter and edit ----
const float VCC_VOLTS = 5.23;              // actual voltage on the Nano 5V pin
const float R_OHMS[2] = { 5.0, 5.0 };    // actual load resistors: channel 1, channel 2

// ---- Settings ----
const float CUTOFF_VOLTS    = 3.00;  // stop discharging at this cell voltage (under load)
const float MIN_START_VOLTS = 4.00;  // refuse to start if the cell is not charged
const float MAX_SAFE_VOLTS  = 4.35;  // above this: wrong wiring, wrong cell or wrong VCC_VOLTS
const float MIN_CURRENT_RATIO = 0.80;  // below this fraction of V/R the load is not working
const byte  STABLE_SAMPLES    = 5;     // samples needed to start, or to report a fault

const byte PIN_CELL[2]  = { A0, A2 };
const byte PIN_DRAIN[2] = { A1, A3 };
const byte PIN_GATE[2]  = { 9, 10 };
const unsigned long SAMPLE_MS = 1000;
const byte LOG_EVERY = 10;  // seconds

enum State { WAITING, RUNNING, DONE };

struct Channel {
  State state;
  bool fault;
  bool loadSeen;  // true once normal load current was measured
  byte count;     // consecutive samples: good voltage (WAITING) or low current (RUNNING)
  float volts, amps, mAh, mWh;
  unsigned long startMs, lastMs;
};
Channel ch[2];

float readVolts(byte pin) {
  analogRead(pin);  // discard the first reading after switching channel
  unsigned long sum = 0;
  for (byte i = 0; i < 32; i++) sum += analogRead(pin);
  return (sum / 32.0) * VCC_VOLTS / 1024.0;
}

void printName(byte i) {
  Serial.print(F("CH"));
  Serial.print(i + 1);
  Serial.print(F(": "));
}

void printStatus(byte i) {
  Channel &c = ch[i];
  printName(i);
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

void updateWaiting(byte i) {
  Channel &c = ch[i];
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
  digitalWrite(PIN_GATE[i], HIGH);
  printName(i);
  Serial.println(F("start"));
}

void updateRunning(byte i) {
  Channel &c = ch[i];
  c.amps = (c.volts - readVolts(PIN_DRAIN[i])) / R_OHMS[i];
  if (c.amps < 0) c.amps = 0;

  unsigned long now = millis();
  float hours = (now - c.lastMs) / 3600000.0;
  c.lastMs = now;
  c.mAh += c.amps * 1000.0 * hours;
  c.mWh += c.amps * c.volts * 1000.0 * hours;

  if (c.amps < MIN_CURRENT_RATIO * c.volts / R_OHMS[i]) {
    c.count++;
  } else {
    c.count = 0;
    c.loadSeen = true;
  }
  bool noLoad = c.count >= STABLE_SAMPLES;
  if (c.volts > CUTOFF_VOLTS && !noLoad) return;

  digitalWrite(PIN_GATE[i], LOW);
  c.count = 0;
  if (!c.loadSeen) {  // never really started: no cell, or wiring problem
    c.state = WAITING;
    printName(i);
    Serial.println(F("no load current, check cell and wiring"));
    return;
  }
  c.fault = noLoad;
  c.state = DONE;
  printStatus(i);
}

void setup() {
  for (byte i = 0; i < 2; i++) {
    digitalWrite(PIN_GATE[i], LOW);
    pinMode(PIN_GATE[i], OUTPUT);
  }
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

  bool allDone = true;
  for (byte i = 0; i < CHANNELS; i++) {
    ch[i].volts = readVolts(PIN_CELL[i]);
    if (ch[i].state == WAITING) updateWaiting(i);
    else if (ch[i].state == RUNNING) updateRunning(i);
    if (ch[i].state != DONE) allDone = false;
    if (logNow) printStatus(i);
  }
  digitalWrite(LED_BUILTIN, allDone ? HIGH : LOW);  // L lights when every channel is done
}
