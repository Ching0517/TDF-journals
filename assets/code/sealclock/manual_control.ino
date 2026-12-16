// Manual control: type a polar position, the clock moves the magnet there.
// Serial Monitor: 115200 baud, line ending "Newline".
//
// Commands
//   <r> <theta>   move magnet to r mm, theta deg (clockwise from 12 o'clock)     e.g.  30 90
//   s <deg>       raw servo angle (for calibration)                               e.g.  s 21
//   c <deg>       set SERVO_AT_0 = this servo angle (magnet exactly at centre)   e.g.  c 23.5
//   a <deg>       rotate the plate only (rack direction)                          e.g.  a -45
//   z             "the rack points at 12 o'clock now" -> plate angle = 0
//   l <n>         light LED n only (-1 = all off)                                 e.g.  l 0
//   ?             show ranges + current state
//
// Libraries: ESP32Servo, Adafruit NeoPixel (Stepper.h comes with Arduino)

#include <Stepper.h>
#include <ESP32Servo.h>
#include <Adafruit_NeoPixel.h>

// ---- pins (same as seal_shadow_clock) ----
const int ST_IN1 = 27, ST_IN2 = 33, ST_IN3 = 15, ST_IN4 = 32;
const int SERVO_PIN = 13;
const int LED_PIN = 14;
const int NUM_LEDS = 36;

// ---- mechanism ----
const long  STEPS_PER_REV = 2048;          // 28BYJ-48
const float RING_RATIO    = 100.0 / 16.0;  // ring gear / pinion
const float GEAR_R_MM     = 30.0;          // servo gear radius
const float R_MECH_MAX    = 72.0;          // rack can physically go this far
const float R_SAFE_MAX    = 50.0;          // what the clock uses (shadow stays clear)
const float PLATE_LIMIT   = 180.0;         // keep the servo cable from winding up
float SERVO_AT_0          = 21.25;         // servo angle with magnet at centre (calibrate with s / c)
const float STEPPER_RPM   = 12;            // motor shaft speed (28BYJ: keep <= 15)
const int   SERVO_MS_PER_DEG = 25;         // servo speed: ms per degree (bigger = slower)

Stepper stepper(STEPS_PER_REV, ST_IN1, ST_IN3, ST_IN2, ST_IN4);
Servo servo;
Adafruit_NeoPixel strip(NUM_LEDS, LED_PIN, NEO_GRB + NEO_KHZ800);

long  stepPos   = 0;      // stepper position in steps (0 = rack at 12 o'clock)
float servoDeg  = 0;
float curR = 0, curTheta = 0;

float servoForR(float r) { return SERVO_AT_0 + degrees(r / GEAR_R_MM); }

void releaseCoils() { digitalWrite(ST_IN1, LOW); digitalWrite(ST_IN2, LOW); digitalWrite(ST_IN3, LOW); digitalWrite(ST_IN4, LOW); }

// servo angle -> pulse (same 500..2400 us range as attach), smoother than whole degrees
void servoWriteF(float deg) { servo.writeMicroseconds(500 + deg / 180.0 * 1900.0); }

void moveServoSlow(float target) {
  target = constrain(target, 0, 180);
  float start = servoDeg; int n = max(1, (int)(fabs(target - start) * 4));
  for (int i = 1; i <= n; i++) { servoWriteF(start + (target - start) * i / n); delay(SERVO_MS_PER_DEG / 4); }
  servoDeg = target;
}

// Move plate (stepper) and servo together so both start and finish at the same time.
void moveBoth(float phi, float servoTarget) {
  servoTarget = constrain(servoTarget, 0, 180);
  long target = lround(phi / 360.0 * RING_RATIO * STEPS_PER_REV);
  long n = labs(target - stepPos); int dir = (target >= stepPos) ? 1 : -1;
  float s0 = servoDeg, ds = servoTarget - s0;

  float stepMs  = 60000.0 / (STEPS_PER_REV * STEPPER_RPM);       // time one step takes at full speed
  float totalMs = max(n * stepMs, fabs(ds) * SERVO_MS_PER_DEG);   // the slower of the two sets the pace
  Serial.printf("   moving %ld steps + %.1f deg servo in %.1f s\n", n, ds, totalMs / 1000.0);

  if (n == 0) { moveServoSlow(servoTarget); return; }
  float extra = totalMs / n - stepMs;                              // wait added after each step
  unsigned long t0 = millis();
  for (long i = 1; i <= n; i++) {
    stepper.step(dir);
    servoWriteF(s0 + ds * (float)i / n);
    if (extra > 0) delayMicroseconds((unsigned int)(extra * 1000));
    if ((i & 255) == 0) yield();                                   // keep the ESP32 watchdog happy
  }
  stepPos = target; servoDeg = servoTarget; releaseCoils();
  Serial.printf("   took %.1f s\n", (millis() - t0) / 1000.0);
}

void movePlate(float phi) {           // phi in -180..180, 0 = rack at 12 o'clock, clockwise positive
  long target = lround(phi / 360.0 * RING_RATIO * STEPS_PER_REV);
  stepper.step(target - stepPos);     // blocks until done
  stepPos = target; releaseCoils();
}

void printRanges() {
  Serial.println("\n------------- ranges -------------");
  Serial.printf("  r      : 0 .. %.0f mm  (clock uses 0..%.0f; mechanical max %.0f)\n", R_MECH_MAX, R_SAFE_MAX, R_MECH_MAX);
  Serial.println("  theta  : 0 .. 360 deg, clockwise from 12 o'clock (negative ok)");
  Serial.printf("  servo  : %.1f .. %.1f deg  (r = 0 .. %.0f mm)\n", servoForR(0), servoForR(R_MECH_MAX), R_MECH_MAX);
  Serial.printf("  plate  : -%.0f .. %.0f deg  (%ld steps per plate turn)\n", PLATE_LIMIT, PLATE_LIMIT, lround(RING_RATIO * STEPS_PER_REV));
  Serial.printf("  LED    : 0 .. %d\n", NUM_LEDS - 1);
  Serial.printf("now: r=%.1f mm, theta=%.1f deg | servo %.1f deg, plate %.1f deg (%ld steps), SERVO_AT_0=%.2f\n",
                curR, curTheta, servoDeg, stepPos * 360.0 / (RING_RATIO * STEPS_PER_REV), stepPos, SERVO_AT_0);
  Serial.println("----------------------------------");
}

void goPolar(float r, float theta) {
  if (r < 0 || r > R_MECH_MAX) { Serial.printf("r must be 0..%.0f mm\n", R_MECH_MAX); return; }
  if (r > R_SAFE_MAX) Serial.printf("(note: r > %.0f mm, the clock itself never goes this far)\n", R_SAFE_MAX);
  theta = fmod(fmod(theta, 360.0) + 360.0, 360.0);
  float phi = theta > 180 ? theta - 360 : theta;
  Serial.printf("-> r=%.1f mm, theta=%.1f deg : plate %.1f deg (%ld steps), servo %.1f deg\n",
                r, theta, phi, lround(phi / 360.0 * RING_RATIO * STEPS_PER_REV), servoForR(r));
  moveBoth(phi, servoForR(r));
  curR = r; curTheta = theta;
  Serial.println("done");
}

void handle(String s) {
  s.trim(); if (!s.length()) return;
  char c = s.charAt(0); float v;
  if (c == '?') { printRanges(); return; }
  if (c == 'z') { stepPos = 0; curTheta = 0; Serial.println("plate angle set to 0 (rack at 12 o'clock)"); return; }
  if (c == 's' && sscanf(s.c_str() + 1, "%f", &v) == 1) {
    if (v < 0 || v > 180) { Serial.println("servo must be 0..180"); return; }
    moveServoSlow(v); Serial.printf("servo %.1f deg\n", v); return;
  }
  if (c == 'c' && sscanf(s.c_str() + 1, "%f", &v) == 1) {
    SERVO_AT_0 = v; Serial.printf("SERVO_AT_0 = %.2f  (copy this into your clock code)\n", v); printRanges(); return;
  }
  if (c == 'a' && sscanf(s.c_str() + 1, "%f", &v) == 1) {
    if (v < -PLATE_LIMIT || v > PLATE_LIMIT) { Serial.printf("plate must be -%.0f..%.0f\n", PLATE_LIMIT, PLATE_LIMIT); return; }
    movePlate(v); Serial.printf("plate %.1f deg\n", v); return;
  }
  if (c == 'l') {
    int k; if (sscanf(s.c_str() + 1, "%d", &k) != 1) return;
    strip.clear(); if (k >= 0 && k < NUM_LEDS) strip.setPixelColor(k, strip.Color(255, 255, 255));
    strip.show(); Serial.printf("LED %d\n", k); return;
  }
  float r, th;
  if (sscanf(s.c_str(), "%f %f", &r, &th) == 2) { goPolar(r, th); return; }
  Serial.println("? commands: <r> <theta> | s <deg> | c <deg> | a <deg> | z | l <n> | ?");
}

void setup() {
  Serial.begin(115200);
  pinMode(ST_IN1, OUTPUT); pinMode(ST_IN2, OUTPUT); pinMode(ST_IN3, OUTPUT); pinMode(ST_IN4, OUTPUT);
  stepper.setSpeed(STEPPER_RPM);
  servo.setPeriodHertz(50); servo.attach(SERVO_PIN, 500, 2400);
  servoDeg = SERVO_AT_0; servoWriteF(servoDeg);
  strip.begin(); strip.setBrightness(255); strip.clear(); strip.show();
  delay(500);
  Serial.println("\nManual control. Before powering on, turn the plate so the rack points at 12 o'clock.");
  Serial.println("Commands: <r> <theta> | s <deg> | c <deg> | a <deg> | z | l <n> | ?");
  printRanges();
}

void loop() {
  static String line;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') { handle(line); line = ""; }
    else line += ch;
  }
}
