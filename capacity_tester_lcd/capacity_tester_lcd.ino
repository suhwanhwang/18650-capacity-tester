// 18650 capacity tester, one cell
// Arduino Nano + 10 ohm 10W resistors in parallel, D4184 opto MOSFET module, 2 x 10k
//
//   cell(+)        A0   (through 10k)
//   LOAD           A1   (through 10k)
//   module PWM     D9
//   module +       10 V (boost converter: Nano 5V in, 10 V out)
//   module -, module GND, cell(-), converter VIN-/VOUT-  ->  Nano GND
//   buttons        D2 MENU, D3 +, D4 -  (each to GND)
//
// The module halves its + voltage for the gate, so 5 V on + is not enough.
// Never connect the 10 V output to any Nano pin. Power the Nano from USB only.

// 20x4 LCD with a PCF8574T I2C backpack: GND, VCC -> Nano GND, 5V;  SDA -> A4;  SCL -> A5
// Needs the "LiquidCrystal I2C" library by Frank de Brabander.
// The tester also works without the LCD (Serial only).

#include <EEPROM.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ---- Defaults: all of these can be changed later in the LCD setup menu ----
const float DEFAULT_VCC_VOLTS = 5.00;  // Nano 5V pin: measure it and set it in the menu
const float DEFAULT_R_OHMS    = 5.0;   // actual value of the load resistors joined in parallel

const float DEFAULT_CUTOFF_VOLTS = 3.00;  // stop discharging at this cell voltage (under load)

// ---- Fixed settings ----
const float MIN_START_VOLTS = 4.00;  // refuse to start if the cell is not charged
const float MAX_SAFE_VOLTS  = 4.35;  // above this: wrong wiring, wrong cell or wrong VCC setting
const float MIN_CURRENT_RATIO = 0.80;  // below this fraction of V/R the load is not working
const byte  STABLE_SAMPLES    = 5;     // samples needed to start, or to report a fault

const byte PIN_CELL  = A0;
const byte PIN_DRAIN = A1;
const byte PIN_GATE  = 9;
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

struct Saved {          // the measurement, kept in EEPROM
  uint16_t magic;
  uint8_t state, fault;
  float mAh, mWh, lastVolts;
  uint32_t elapsedMs;
  uint8_t check;
};
const uint16_t SAVED_MAGIC = 0x1865;
const int SAVED_ADDR = 0;
Channel c;
LiquidCrystal_I2C *lcd = NULL;  // stays NULL when no LCD answers
const unsigned long LCD_REINIT_MS = 60000;  // re-initialise the LCD every minute

// ---- Settings, kept in EEPROM and changed with the buttons ----
struct Settings {
  uint16_t magic;
  float cutoff, vcc, r;
  uint8_t check;
};
const uint16_t SETTINGS_MAGIC = 0x5E72;
const int SETTINGS_ADDR = 64;      // after the measurement record
Settings cfg;

// ---- Buttons: tact switches from each pin to GND (internal pull-ups, no resistors) ----
const byte PIN_BTN[3] = { 2, 3, 4 };   // MENU, +, -
enum { BTN_MENU, BTN_UP, BTN_DOWN };
const unsigned long DEBOUNCE_MS = 30, LONG_PRESS_MS = 2000, MENU_TIMEOUT_MS = 30000;
// Declared before the first function: the Arduino IDE puts its generated prototypes there.
enum Event { NONE, MENU_CLICK, MENU_LONG, STEP_UP, STEP_DOWN };

float readVolts(byte pin) {
  analogRead(pin);  // discard the first reading after switching input
  unsigned long sum = 0;
  for (byte i = 0; i < 32; i++) sum += analogRead(pin);
  return (sum / 32.0) * cfg.vcc / 1024.0;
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

// "RUN     3.72V  689mA"
// "1234mAh  4.56Wh 1:23"
void lcdCell() {
  char line[32], v[8], wh[8];
  dtostrf(c.volts, 4, 2, v);
  const char *name = c.state == RUNNING ? "RUN" : c.state == PAUSED ? "PAUSE" : c.fault ? "ERROR" : c.state == DONE ? "DONE" : "WAIT";
  int mA = c.state == RUNNING ? (int)(c.amps * 1000.0 + 0.5) : 0;
  snprintf(line, sizeof(line), "%-7s %sV %4dmA", name, v, mA);
  lcdRow(0, line);

  if (c.state == WAITING) {
    lcdRow(1, "Insert charged cell");
    return;
  }
  unsigned long minutes = (c.lastMs - c.startMs) / 60000UL;
  dtostrf(c.mWh / 1000.0, 5, 2, wh);
  snprintf(line, sizeof(line), "%4dmAh %sWh %d:%02d", (int)(c.mAh + 0.5), wh,
           (int)(minutes / 60), (int)(minutes % 60));
  lcdRow(1, line);
}

uint8_t checkByte(const Saved &s) {
  const uint8_t *p = (const uint8_t *)&s;
  uint8_t x = 0x5A;
  for (byte k = 0; k < offsetof(Saved, check); k++) x = (x << 1 | x >> 7) ^ p[k];
  return x;
}

void saveCell() {
  Saved s;
  s.magic = SAVED_MAGIC;
  s.state = c.state;
  s.fault = c.fault;
  s.mAh = c.mAh;
  s.mWh = c.mWh;
  s.lastVolts = c.volts;
  s.elapsedMs = c.lastMs - c.startMs;
  s.check = checkByte(s);
  EEPROM.put(SAVED_ADDR, s);   // put() only rewrites bytes that changed
  c.savedMs = millis();
}

void clearSaved() {
  Saved s;
  EEPROM.get(SAVED_ADDR, s);
  if (s.magic == SAVED_MAGIC) EEPROM.put(SAVED_ADDR, (uint16_t)0);
}

void restoreCell() {
  Saved s;
  EEPROM.get(SAVED_ADDR, s);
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
  Serial.print(c.state == PAUSED ? F("restored, insert the same cell to resume: ") : F("restored result: "));
  Serial.print(c.mAh, 0);
  Serial.println(F(" mAh"));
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

void startNew() {
  c.count = 0;
  c.loadSeen = false;
  c.resumed = false;
  c.fault = false;
  c.mAh = c.mWh = 0;
  c.startMs = c.lastMs = millis();
  c.state = RUNNING;
  digitalWrite(PIN_GATE, HIGH);
  saveCell();
  Serial.println(F("start"));
}

void updateWaiting() {
  if (!chargedCell(c)) {
    c.count = 0;
    return;
  }
  if (++c.count >= STABLE_SAMPLES) startNew();
}

// DONE: the result stays on screen until a freshly charged cell is inserted.
// PAUSED: the same cell (no higher than its last voltage plus the rest recovery) resumes.
void updateRestored(float lastVolts) {
  bool fresh = chargedCell(c) && c.volts > lastVolts + RESUME_MARGIN;
  bool same = c.state == PAUSED && c.volts > cfg.cutoff && c.volts <= lastVolts + RESUME_MARGIN;
  if (!fresh && !same) {
    c.count = 0;
    return;
  }
  if (++c.count < STABLE_SAMPLES) return;
  if (fresh) {
    startNew();
    return;
  }
  c.count = 0;
  c.loadSeen = false;
  c.resumed = true;
  c.state = RUNNING;
  unsigned long elapsed = c.lastMs - c.startMs;
  c.lastMs = millis();
  c.startMs = c.lastMs - elapsed;
  digitalWrite(PIN_GATE, HIGH);
  Serial.println(F("resume"));
}

void updateRunning() {
  float drain = readVolts(PIN_DRAIN);
  c.amps = (c.volts - drain) / cfg.r;
  if (c.amps < 0) c.amps = 0;

  unsigned long now = millis();
  float hours = (now - c.lastMs) / 3600000.0;
  c.lastMs = now;
  c.mAh += c.amps * 1000.0 * hours;
  c.mWh += c.amps * c.volts * 1000.0 * hours;

  if (c.amps < MIN_CURRENT_RATIO * c.volts / cfg.r) {
    c.count++;
  } else {
    c.count = 0;
    c.loadSeen = true;
    c.resumed = false;
  }
  bool noLoad = c.count >= STABLE_SAMPLES;
  if (c.volts > cfg.cutoff && !noLoad) {
    if (now - c.savedMs >= SAVE_EVERY_MS) saveCell();
    return;
  }

  digitalWrite(PIN_GATE, LOW);
  c.count = 0;
  if (!c.loadSeen && c.resumed) {  // resumed, but no current: keep the saved total and wait again
    c.resumed = false;
    c.state = PAUSED;
    Serial.println(F("no load current, still paused"));
    return;
  }
  if (!c.loadSeen) {  // never really started: no cell, or wiring problem
    c.state = WAITING;
    clearSaved();
    Serial.print(F("no load current: cell "));   // the numbers show where the voltage is lost
    Serial.print(c.volts, 2);
    Serial.print(F(" V, LOAD "));
    Serial.print(drain, 2);
    Serial.print(F(" V, "));
    Serial.print(c.amps * 1000.0, 0);
    Serial.println(F(" mA. Check cell and wiring"));
    return;
  }
  c.fault = noLoad;
  c.state = DONE;
  saveCell();
  printStatus();
}

// ---------- settings ----------
uint8_t settingsCheck(const Settings &t) {
  const uint8_t *p = (const uint8_t *)&t;
  uint8_t x = 0xA5;
  for (byte k = 0; k < offsetof(Settings, check); k++) x = (x << 1 | x >> 7) ^ p[k];
  return x;
}

void defaultSettings() {
  cfg.magic = SETTINGS_MAGIC;
  cfg.cutoff = DEFAULT_CUTOFF_VOLTS;
  cfg.vcc = DEFAULT_VCC_VOLTS;
  cfg.r = DEFAULT_R_OHMS;
}

bool settingsValid(const Settings &t) {
  return t.magic == SETTINGS_MAGIC && t.check == settingsCheck(t) &&
         t.cutoff >= 2.5 && t.cutoff <= 3.4 && t.vcc >= 4.5 && t.vcc <= 5.5 && t.r >= 0.5 && t.r <= 50;
}

void loadSettings() {
  EEPROM.get(SETTINGS_ADDR, cfg);
  if (!settingsValid(cfg)) defaultSettings();
}

void saveSettings() {
  cfg.check = settingsCheck(cfg);
  EEPROM.put(SETTINGS_ADDR, cfg);
}

void printSettings() {
  Serial.print(F("settings: cutoff "));
  Serial.print(cfg.cutoff, 2);
  Serial.print(F(" V, VCC "));
  Serial.print(cfg.vcc, 2);
  Serial.print(F(" V, load "));
  Serial.print(cfg.r, 2);
  Serial.println(F(" ohm"));
}

// ---------- buttons ----------
struct Button {
  bool raw, down;
  unsigned long changedMs, downMs, repeatMs;
  bool longDone;
};
Button btn[3];

int stepSize = 1;   // grows while + or - is held

Event pollButtons() {
  unsigned long now = millis();
  Event e = NONE;
  for (byte b = 0; b < 3; b++) {
    Button &k = btn[b];
    bool raw = digitalRead(PIN_BTN[b]) == LOW;
    if (raw != k.raw) {
      k.raw = raw;
      k.changedMs = now;
    }
    if (now - k.changedMs < DEBOUNCE_MS || raw == k.down) {
      if (k.down && b == BTN_MENU && !k.longDone && now - k.downMs >= LONG_PRESS_MS) {
        k.longDone = true;
        e = MENU_LONG;
      }
      if (k.down && b != BTN_MENU && now - k.downMs >= 500 && now - k.repeatMs >= 100) {
        k.repeatMs = now;
        stepSize = now - k.downMs >= 3000 ? 10 : 1;
        e = b == BTN_UP ? STEP_UP : STEP_DOWN;
      }
      continue;
    }
    k.down = raw;
    if (raw) {                       // pressed
      k.downMs = k.repeatMs = now;
      k.longDone = false;
      if (b != BTN_MENU) {
        stepSize = 1;
        e = b == BTN_UP ? STEP_UP : STEP_DOWN;
      }
    } else if (b == BTN_MENU && !k.longDone) {
      e = MENU_CLICK;                // released before the long press
    }
  }
  return e;
}

// ---------- setup menu ----------
enum Item { IT_CUTOFF, IT_LOAD, IT_VCC, IT_DEFAULTS, IT_EXIT, IT_COUNT };
bool menuOpen = false;
byte item = 0;
unsigned long menuMs = 0;
char note[21] = "";                  // short message on the last LCD row
unsigned long noteUntil = 0;

void showNote(const char *text) {
  strncpy(note, text, 20);
  note[20] = 0;
  noteUntil = millis() + 3000;
  if (lcd && !menuOpen) lcdRow(3, note);   // show it now, not at the next 1 s tick
}

void openMenu() {
  menuOpen = true;
  item = IT_CUTOFF;
  menuMs = millis();
  Serial.println(F("setup menu"));
}

void closeMenu() {
  menuOpen = false;
  saveSettings();
  printSettings();
  showNote("Settings saved");
}

float stepped(float v, float step, int dir, float lo, float hi) {
  v += dir * step * stepSize;
  v = round(v / step) * step;        // keep values on the step grid
  return v < lo ? lo : v > hi ? hi : v;
}

void changeItem(int dir) {
  switch (item) {
    case IT_CUTOFF:   cfg.cutoff = stepped(cfg.cutoff, 0.05, dir, 2.5, 3.4); break;
    case IT_LOAD:     cfg.r = stepped(cfg.r, 0.01, dir, 0.5, 50); break;
    case IT_VCC:      cfg.vcc = stepped(cfg.vcc, 0.01, dir, 4.5, 5.5); break;
    case IT_DEFAULTS: defaultSettings(); showNote("Defaults restored"); break;
    default: break;
  }
}

void drawMenu() {
  if (!lcd) return;
  char line[32], v[8], w[8];
  snprintf(line, sizeof(line), "SETUP %d/%d", item + 1, IT_COUNT);
  lcdRow(0, line);
  const char *hint = "";
  switch (item) {
    case IT_CUTOFF:
      dtostrf(cfg.cutoff, 4, 2, v);
      snprintf(line, sizeof(line), "Cutoff      %s V", v);
      hint = "Stop at (2.50-3.40)";
      break;
    case IT_LOAD:
      dtostrf(cfg.r, 5, 2, v);
      snprintf(line, sizeof(line), "Load R     %s ohm", v);
      hint = "Measured, joined";
      break;
    case IT_VCC:
      dtostrf(cfg.vcc, 4, 2, v);
      snprintf(line, sizeof(line), "Nano 5V     %s V", v);
      dtostrf(readVolts(PIN_CELL), 4, 2, w);
      snprintf(note, sizeof(note), "Cell now    %s V", w);   // live: match a multimeter
      hint = note;
      break;
    case IT_DEFAULTS:
      snprintf(line, sizeof(line), "Restore defaults");
      hint = noteUntil > millis() ? "Done" : "+ or -: restore";
      break;
    default:
      snprintf(line, sizeof(line), "Save and exit");
      hint = "MENU: save";
      break;
  }
  lcdRow(1, line);
  lcdRow(2, hint);
  lcdRow(3, "MENU next  +/- set");
}

void stopMeasurement() {
  digitalWrite(PIN_GATE, LOW);
  c.fault = false;
  c.state = DONE;
  saveCell();
  Serial.println(F("stopped by button"));
  showNote("Stopped");
}

// returns true while the menu owns the display
bool handleUi() {
  Event e = pollButtons();
  if (!menuOpen) {
    if (e == MENU_CLICK) {
      if (c.state == RUNNING) showNote("Hold MENU 2s: stop");
      else openMenu();
    } else if (e == MENU_LONG && c.state == RUNNING) {
      stopMeasurement();
    }
    return menuOpen;
  }
  if (e != NONE) menuMs = millis();
  if (e == MENU_CLICK) {
    if (item == IT_EXIT) closeMenu();
    else item = (item + 1) % IT_COUNT;
  } else if (e == MENU_LONG || millis() - menuMs >= MENU_TIMEOUT_MS) {
    closeMenu();
  } else if (e == STEP_UP || e == STEP_DOWN) {
    changeItem(e == STEP_UP ? 1 : -1);
  }
  static unsigned long drawn = 0;
  if (menuOpen && (e != NONE || millis() - drawn >= 500)) {
    drawn = millis();
    drawMenu();
  }
  return menuOpen;
}

void setup() {
  digitalWrite(PIN_GATE, LOW);
  pinMode(PIN_GATE, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);
  for (byte b = 0; b < 3; b++) pinMode(PIN_BTN[b], INPUT_PULLUP);
  Serial.begin(115200);
  loadSettings();
  Serial.println(F("18650 capacity tester, MOSFET + LCD"));
  printSettings();
  setupLcd();
  restoreCell();
}

void loop() {
  if (handleUi()) return;   // menu open: nothing is running, nothing else to do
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

  float lastVolts = c.volts;  // DONE and PAUSED keep the last voltage under load
  if (c.state == DONE || c.state == PAUSED) {
    Saved s;
    EEPROM.get(SAVED_ADDR, s);
    if (s.magic == SAVED_MAGIC) lastVolts = s.lastVolts;
  }
  c.volts = readVolts(PIN_CELL);
  if (c.state == WAITING) updateWaiting();
  else if (c.state == DONE || c.state == PAUSED) updateRestored(lastVolts);
  else if (c.state == RUNNING) updateRunning();
  if (logNow) printStatus();
  if (lcd) {
    lcdCell();
    lcdRow(2, "");
    lcdRow(3, noteUntil > millis() ? note : "MENU: setup");
  }
  digitalWrite(LED_BUILTIN, c.state == DONE ? HIGH : LOW);  // L lights when the measurement is done
}
