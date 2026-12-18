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
  const char *name = c.state == RUNNING ? "RUN" : c.fault ? "ERROR" : c.state == DONE ? "DONE" : "WAIT";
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
  Serial.println(F("18650 capacity tester, MOSFET + LCD"));
  setupLcd();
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
    ch[i].volts = readVolts(PIN_CELL[i]);
    if (ch[i].state == WAITING) updateWaiting(i);
    else if (ch[i].state == RUNNING) updateRunning(i);
    if (ch[i].state != DONE) allDone = false;
    if (logNow) printStatus(i);
    if (lcd) lcdChannel(i);
  }
  digitalWrite(LED_BUILTIN, allDone ? HIGH : LOW);  // L lights when every channel is done
}
