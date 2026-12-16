// Wiring check for the 18650 capacity tester, channel 1 only (A0, A1, D9).
// Switches the load OFF 5 s / ON 5 s, prints both voltages and a verdict.
// Stays OFF if the cell is below 3.2 V. Remove the cell when finished.

const float VCC_VOLTS = 5.23;  // measured voltage on the Nano 5V pin

const byte PIN_CELL  = A0;
const byte PIN_DRAIN = A1;
const byte PIN_GATE  = 9;
const float MIN_CELL_VOLTS = 3.20;

float readVolts(byte pin) {
  analogRead(pin);  // discard the first reading after switching channel
  unsigned long sum = 0;
  for (byte i = 0; i < 64; i++) sum += analogRead(pin);
  return (sum / 64.0) * VCC_VOLTS / 1024.0;
}

void show(const __FlashStringHelper *name, float a0, float a1) {
  Serial.print(name);
  Serial.print(F("  A0="));
  Serial.print(a0, 2);
  Serial.print(F(" V  A1="));
  Serial.print(a1, 2);
  Serial.println(F(" V"));
}

void setup() {
  digitalWrite(PIN_GATE, LOW);
  pinMode(PIN_GATE, OUTPUT);
  Serial.begin(115200);
  Serial.println(F("Wiring check, channel 1"));
}

void loop() {
  digitalWrite(PIN_GATE, LOW);
  delay(5000);
  float off0 = readVolts(PIN_CELL);
  float off1 = readVolts(PIN_DRAIN);
  show(F("OFF"), off0, off1);

  if (off0 < MIN_CELL_VOLTS) {
    Serial.println(F("=> [1] A0 sees no usable cell: check polarity, holder, A0, cell(-) to GND"));
    Serial.println();
    return;
  }

  digitalWrite(PIN_GATE, HIGH);
  delay(5000);
  float on0 = readVolts(PIN_CELL);
  float on1 = readVolts(PIN_DRAIN);
  digitalWrite(PIN_GATE, LOW);
  show(F("ON "), on0, on1);

  if (off0 > 4.35 || on0 < MIN_CELL_VOLTS) {
    Serial.println(F("=> [1] no cell, or bad contact: check holder, polarity, A0, VCC_VOLTS"));
  } else if (off1 < 0.8 * off0) {
    Serial.println(F("=> [2] A1 is low while OFF: check 10 ohm resistor, A1 wire, LOAD and - terminals"));
  } else if (on1 < 0.2) {
    Serial.println(F("=> [OK] switch and A1 work"));
  } else if (on1 > 0.9 * on0) {
    Serial.println(F("=> [3] A1 does not drop: MOSFET is not on, or A1 is not on the LOAD side"));
  } else {
    Serial.println(F("=> [4] A1 drops only partly: MOSFET is half on (low gate voltage) or bad contact"));
  }
  Serial.println();
}
