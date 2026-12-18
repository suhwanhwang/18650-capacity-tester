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

// 20x4 LCD with a PCF8574T I2C backpack: GND, VCC -> Nano GND, 5V;  SDA -> A4;  SCL -> A5
// Needs the "LiquidCrystal I2C" library by Frank de Brabander.
// The tester also works without the LCD (Serial only).

#include <EEPROM.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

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

// ---- Resume after power loss ----
// The running total is saved to EEPROM every minute and at the end. After a reset or a power cut
// the tester waits for a cell: the same, partly discharged cell resumes the saved measurement,
// a freshly charged cell starts a new one. Nothing is discharged while the Nano has no power,
// so at most the last minute (up to about 20 mAh at 1 A) is missed.
const unsigned long SAVE_EVERY_MS = 60000;
const float RESUME_MARGIN   = 0.40;  // a resting cell recovers about 0.3 V above its last loaded voltage
const float MIN_RESUME_MAH  = 50;    // smaller saved totals are dropped: just start again

enum State { WAITING, RUNNING, DONE, PAUSED };   // PAUSED = restored from EEPROM, waiting for the cell

struct Channel {
  State state;
  bool fault;
  bool loadSeen;  // true once normal load current was measured
  bool resumed;   // resumed from EEPROM and no load current seen yet
  byte count;     // consecutive samples: good voltage (WAITING) or low current (RUNNING)
  float volts, amps, mAh, mWh;
  unsigned long startMs, lastMs, savedMs;
};

struct Saved {          // one record per channel in EEPROM
  uint16_t magic;
  uint8_t state, fault;
  float mAh, mWh, lastVolts;
  uint32_t elapsedMs;
  uint8_t check;
};
const uint16_t SAVED_MAGIC = 0x1865;
const int SAVED_SIZE = 32;
Channel ch[2];
LiquidCrystal_I2C *lcd = NULL;  // stays NULL when no LCD answers
const unsigned long LCD_REINIT_MS = 60000;  // re-initialise the LCD every minute

float readVolts(byte pin) {
  analogRead(pin);  // discard the first reading after switching channel
  unsigned long sum = 0;
  for (byte i = 0; i < 32; i++) sum += analogRead(pin);
  return (sum / 32.0) * VCC_VOLTS / 1024.0;
}

bool i2cAnswers(byte address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

void setupLcd() {
  Wire.begin();
  Wire.setWireTimeout(5000, true);  // a loose LCD wire must never block the 3.0 V cutoff
  byte address = i2cAnswers(0x27) ? 0x27 : i2cAnswers(0x3F) ? 0x3F : 0;
  if (address == 0) {
    Serial.println(F("LCD not found, Serial only"));
    return;
  }
  lcd = new LiquidCrystal_I2C(address, 20, 4);
  lcd->init();
  lcd->backlight();
  Wire.setWireTimeout(5000, true);
}

void lcdRow(byte row, const char *text) {
  char buf[21];
  snprintf(buf, sizeof(buf), "%-20s", text);  // pad to erase old characters
  lcd->setCursor(0, row);
  lcd->print(buf);
}

// Two rows per channel:  "1 RUN   3.72V  689mA"
//                        "1234mAh  4.56Wh 1:23"
void lcdChannel(byte i) {
  Channel &c = ch[i];
  char line[32], v[8], wh[8];
  dtostrf(c.volts, 4, 2, v);
  const char *name = c.state == RUNNING ? "RUN" : c.state == PAUSED ? "PAUSE" : c.fault ? "ERROR" : c.state == DONE ? "DONE" : "WAIT";
  int mA = c.state == RUNNING ? (int)(c.amps * 1000.0 + 0.5) : 0;
  snprintf(line, sizeof(line), "%d %-5s %sV %4dmA", i + 1, name, v, mA);
  lcdRow(i * 2, line);

  if (c.state == WAITING) {
    lcdRow(i * 2 + 1, "Insert charged cell");
    return;
  }
  unsigned long minutes = (c.lastMs - c.startMs) / 60000UL;
  dtostrf(c.mWh / 1000.0, 5, 2, wh);
  snprintf(line, sizeof(line), "%4dmAh %sWh %d:%02d", (int)(c.mAh + 0.5), wh,
           (int)(minutes / 60), (int)(minutes % 60));
  lcdRow(i * 2 + 1, line);
}

void printName(byte i);

uint8_t checkByte(const Saved &s) {
  const uint8_t *p = (const uint8_t *)&s;
  uint8_t x = 0x5A;
  for (byte k = 0; k < offsetof(Saved, check); k++) x = (x << 1 | x >> 7) ^ p[k];
  return x;
}

void saveChannel(byte i) {
  Channel &c = ch[i];
  Saved s;
  s.magic = SAVED_MAGIC;
  s.state = c.state;
  s.fault = c.fault;
  s.mAh = c.mAh;
  s.mWh = c.mWh;
  s.lastVolts = c.volts;
  s.elapsedMs = c.lastMs - c.startMs;
  s.check = checkByte(s);
  EEPROM.put(i * SAVED_SIZE, s);   // put() only rewrites bytes that changed
  c.savedMs = millis();
}

void clearSaved(byte i) {
  Saved s;
  EEPROM.get(i * SAVED_SIZE, s);
  if (s.magic == SAVED_MAGIC) EEPROM.put(i * SAVED_SIZE, (uint16_t)0);
}

void restoreChannel(byte i) {
  Channel &c = ch[i];
  Saved s;
  EEPROM.get(i * SAVED_SIZE, s);
  if (s.magic != SAVED_MAGIC || s.check != checkByte(s)) return;
  if (s.state != RUNNING && s.state != DONE) return;
  if (s.state == RUNNING && s.mAh < MIN_RESUME_MAH) return;
  c.state = s.state == RUNNING ? PAUSED : DONE;
  c.fault = s.fault;
  c.mAh = s.mAh;
  c.mWh = s.mWh;
  c.volts = s.lastVolts;
  c.lastMs = millis();
  c.startMs = c.lastMs - s.elapsedMs;
  printName(i);
  Serial.print(c.state == PAUSED ? F("restored, insert the same cell to resume: ") : F("restored result: "));
  Serial.print(c.mAh, 0);
  Serial.println(F(" mAh"));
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
  } else if (c.state == PAUSED) {
    Serial.print(F("paused, insert the same cell to resume. Saved: "));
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

bool chargedCell(const Channel &c) {
  return c.volts >= MIN_START_VOLTS && c.volts <= MAX_SAFE_VOLTS;
}

void startNew(byte i) {
  Channel &c = ch[i];
  c.count = 0;
  c.loadSeen = false;
  c.resumed = false;
  c.fault = false;
  c.mAh = c.mWh = 0;
  c.startMs = c.lastMs = millis();
  c.state = RUNNING;
  digitalWrite(PIN_GATE[i], HIGH);
  saveChannel(i);
  printName(i);
  Serial.println(F("start"));
}

void updateWaiting(byte i) {
  Channel &c = ch[i];
  if (!chargedCell(c)) {
    c.count = 0;
    return;
  }
  if (++c.count >= STABLE_SAMPLES) startNew(i);
}

// DONE: the result stays on screen until a freshly charged cell is inserted.
// PAUSED: the same cell (no higher than its last voltage plus the rest recovery) resumes.
void updateRestored(byte i, float lastVolts) {
  Channel &c = ch[i];
  bool fresh = chargedCell(c) && c.volts > lastVolts + RESUME_MARGIN;
  bool same = c.state == PAUSED && c.volts > CUTOFF_VOLTS && c.volts <= lastVolts + RESUME_MARGIN;
  if (!fresh && !same) {
    c.count = 0;
    return;
  }
  if (++c.count < STABLE_SAMPLES) return;
  if (fresh) {
    startNew(i);
    return;
  }
  c.count = 0;
  c.loadSeen = false;
  c.resumed = true;
  c.state = RUNNING;
  unsigned long elapsed = c.lastMs - c.startMs;
  c.lastMs = millis();
  c.startMs = c.lastMs - elapsed;
  digitalWrite(PIN_GATE[i], HIGH);
  printName(i);
  Serial.println(F("resume"));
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
    c.resumed = false;
  }
  bool noLoad = c.count >= STABLE_SAMPLES;
  if (c.volts > CUTOFF_VOLTS && !noLoad) {
    if (now - c.savedMs >= SAVE_EVERY_MS) saveChannel(i);
    return;
  }

  digitalWrite(PIN_GATE[i], LOW);
  c.count = 0;
  if (!c.loadSeen && c.resumed) {  // resumed, but no current: keep the saved total and wait again
    c.resumed = false;
    c.state = PAUSED;
    printName(i);
    Serial.println(F("no load current, still paused"));
    return;
  }
  if (!c.loadSeen) {  // never really started: no cell, or wiring problem
    c.state = WAITING;
    clearSaved(i);
    printName(i);
    Serial.println(F("no load current, check cell and wiring"));
    return;
  }
  c.fault = noLoad;
  c.state = DONE;
  saveChannel(i);
  printStatus(i);
}

void setup() {
  for (byte i = 0; i < 2; i++) {
    digitalWrite(PIN_GATE[i], LOW);
    pinMode(PIN_GATE[i], OUTPUT);
  }
  pinMode(LED_BUILTIN, OUTPUT);
  Serial.begin(115200);
  Serial.println(F("18650 capacity tester, MOSFET + LCD"));
  setupLcd();
  for (byte i = 0; i < CHANNELS; i++) restoreChannel(i);
}

void loop() {
  static unsigned long tick = 0;
  static byte seconds = 0;
  if (millis() - tick < SAMPLE_MS) return;
  tick = millis();
  bool logNow = ++seconds >= LOG_EVERY;
  if (logNow) seconds = 0;

  // Noise (touching wires, a multimeter probe) can make the LCD lose sync and show garbage.
  // Re-initialising it every minute brings it back; the measurement itself is not affected.
  static unsigned long lastLcdInit = 0;
  if (lcd && millis() - lastLcdInit >= LCD_REINIT_MS) {
    lastLcdInit = millis();
    lcd->init();
    lcd->backlight();
  }

  bool allDone = true;
  for (byte i = 0; i < CHANNELS; i++) {
    float lastVolts = ch[i].volts;  // DONE and PAUSED keep the last voltage under load
    if (ch[i].state == DONE || ch[i].state == PAUSED) {
      Saved s;
      EEPROM.get(i * SAVED_SIZE, s);
      if (s.magic == SAVED_MAGIC) lastVolts = s.lastVolts;
    }
    ch[i].volts = readVolts(PIN_CELL[i]);
    if (ch[i].state == WAITING) updateWaiting(i);
    else if (ch[i].state == DONE || ch[i].state == PAUSED) updateRestored(i, lastVolts);
    else if (ch[i].state == RUNNING) updateRunning(i);
    if (ch[i].state != DONE) allDone = false;
    if (logNow) printStatus(i);
    if (lcd) lcdChannel(i);
  }
  digitalWrite(LED_BUILTIN, allDone ? HIGH : LOW);  // L lights when every channel is done
}
