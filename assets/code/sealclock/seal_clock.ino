// Seal shadow clock - final (ESP32 Feather V2)
//
// Face: north = 12 o'clock, south = 6 o'clock. The magnet/pin shows how far and which way the seal has swum
// since ITS midnight (UTC), on a log scale. The marked ring = one average day (~43 km).
// One LED lights so that the pin's shadow points at the hour.
//
// Serial Monitor 115200, line ending "Newline":
//   (nothing)          live: current time, seal played back LAG days late
//   15:40              show 15:40 today            2026-12-03 09:15   show that date+time
//   now                back to live time
//   km 20 45           put the magnet at "20 km toward 45 deg (NE)"   (manual, seal units)
//   30 90              put the magnet at r = 30 mm, theta = 90 deg      (manual, mm)
//   auto               leave manual mode (magnet follows the seal again)
//   3                  test: magnet to the centre, clock shows 3:00 (any 0..12)
//   play               made-up demo path (not real data), 24 h -> 20 s, over and over (type anything to stop)
//   play today | play 11-25 | play 2026-11-25 3    replay a REAL seal day (UTC), optional minutes per day
//   clock [sec]        sweep the shadow once around from 12 o'clock (cross-fading LEDs)
//   s 21 | c 23.5 | a -45 | z | l 0 | ?     calibration (servo raw / set SERVO_AT_0 / plate only / zero / ring LED / ranges)
//
// Libraries: ESP32Servo, Adafruit NeoPixel (Stepper.h, WiFi, HTTPClient come with Arduino/ESP32)

#include <WiFi.h>
#include <secrets.h>              // #define SECRET_SSID "..." / #define SECRET_PASSWORD "..."
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Stepper.h>
#include <ESP32Servo.h>
#include <Adafruit_NeoPixel.h>
#include <time.h>
#include <math.h>

// ================= settings =================
const char* TZ_LOCAL = "PST8PDT,M3.2.0,M11.1.0";
const char* PLATFORM = "9902368";                 // the seal
const long  LAG_S    = 25L * 86400;               // play back ~a month late (data is complete by then)

// pins
const int ST_IN1 = 27, ST_IN2 = 33, ST_IN3 = 15, ST_IN4 = 32;
const int SERVO_PIN = 13, LED_PIN = 14;
const int  NUM_LEDS = 36;          // LEDs on the ring
const int  LED_OFFSET = 0;         // the first 3 LEDs on the strip are not on the ring
const int  LED_AT_12 = 14;          // ring LED (0 = 4th LED on the strip) at 12 o'clock
const bool STRIP_IS_CW = false;    // ring LED numbers increase clockwise?

// geometry / mechanism
const float LED_RING_R   = 94.5;   // mm
const float R_MAX_MM     = 50.0;   // furthest the pin goes
const float D0_KM        = 2.0;    // log scale knee
const float D_MAX_KM     = 60.0;   // distance at R_MAX_MM
const float AVG_DAY_KM   = 43.0;   // average distance from midnight to next midnight (data 11/21-11/27)
const float R_MECH_MAX   = 78.0;
const float GEAR_R_MM    = 30.0;
float       SERVO_AT_0   = 20.0;    // magnet at the centre (s 20)
const float SERVO_AT_MAX = 180.0;   // magnet at the outermost point (s 180)
const float R_AT_MAX     = 78.0;    // <- measured: centre to magnet at s 180 (mm)
const float RING_RATIO   = 100.0 / 16.0;
const long  STEPS_PER_REV = 2048;
const float STEPPER_RPM  = 12;
const int   SERVO_MS_PER_DEG = 25;

Stepper stepper(STEPS_PER_REV, ST_IN1, ST_IN3, ST_IN2, ST_IN4);
Servo servo;
Adafruit_NeoPixel strip(NUM_LEDS + LED_OFFSET, LED_PIN, NEO_GRB + NEO_KHZ800);

// ================= state =================
bool liveTime = true;   time_t setTime0 = 0; unsigned long setMillis0 = 0;
bool manualPos = false; float manR = 0, manTheta = 0;
long stepPos = 0; float servoDeg = 0;
float pinR = 0, pinTheta = 0;
float hourAngleNow = 0;            // hour hand angle the LEDs are aiming the shadow at
void showShadowBlend(float hourAngle);
float rForServo(float deg);

// ================= helpers =================
float rFromKm(float d) { return min(R_MAX_MM, R_MAX_MM * logf(1 + d / D0_KM) / logf(1 + D_MAX_KM / D0_KM)); }
float kmFromR(float r) { return D0_KM * (expf(r / R_MAX_MM * logf(1 + D_MAX_KM / D0_KM)) - 1); }
float servoForR(float r) { return SERVO_AT_0 + r * (SERVO_AT_MAX - SERVO_AT_0) / R_AT_MAX; }
float rForServo(float deg) { return max(0.0f, (deg - SERVO_AT_0) * R_AT_MAX / (SERVO_AT_MAX - SERVO_AT_0)); }
const char* compass(float b) {
  static const char* N[] = {"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
  return N[(int)floor(fmod(b + 22.5, 360.0) / 45.0)];
}
time_t displayTime() { return liveTime ? time(nullptr) : setTime0 + (millis() - setMillis0) / 1000; }
void releaseCoils() { digitalWrite(ST_IN1, LOW); digitalWrite(ST_IN2, LOW); digitalWrite(ST_IN3, LOW); digitalWrite(ST_IN4, LOW); }
void servoWriteF(float deg) { servo.writeMicroseconds(500 + deg / 180.0 * 1900.0); }

void moveServoSlow(float target) {
  target = constrain(target, 0, 180);
  float s0 = servoDeg; int n = max(1, (int)(fabs(target - s0) * 4));
  for (int i = 1; i <= n; i++) {
    float d = s0 + (target - s0) * i / n;
    servoWriteF(d);
    pinR = rForServo(d); showShadowBlend(hourAngleNow);          // LEDs follow the pin
    delay(SERVO_MS_PER_DEG / 4);
  }
  servoDeg = target;
}

// stepper + servo start and finish together
void moveBoth(float phi, float servoTarget) {
  servoTarget = constrain(servoTarget, 0, 180);
  long target = lround(phi / 360.0 * RING_RATIO * STEPS_PER_REV);
  long n = labs(target - stepPos); int dir = target >= stepPos ? 1 : -1;
  float s0 = servoDeg, ds = servoTarget - s0;
  if (n == 0) { moveServoSlow(servoTarget); return; }
  float stepMs = 60000.0 / (STEPS_PER_REV * STEPPER_RPM);
  float extra = max(n * stepMs, fabs(ds) * SERVO_MS_PER_DEG) / n - stepMs;
  float phi0 = stepPos * 360.0 / (RING_RATIO * STEPS_PER_REV);
  unsigned long lastLed = 0;
  for (long i = 1; i <= n; i++) {
    stepper.step(-dir);
    float sd = s0 + ds * (float)i / n;
    servoWriteF(sd);
    if (millis() - lastLed >= 20) {                                // LEDs follow the pin while it moves
      lastLed = millis();
      pinTheta = fmod(phi0 + (phi - phi0) * (float)i / n + 360.0, 360.0);
      pinR = rForServo(sd);
      showShadowBlend(hourAngleNow);
    }
    if (extra > 0) delayMicroseconds((unsigned int)(extra * 1000));
    if ((i & 255) == 0) yield();
  }
  stepPos = target; servoDeg = servoTarget; releaseCoils();
}

void movePin(float r, float theta) {           // theta: clockwise from 12 o'clock = compass bearing
  theta = fmod(fmod(theta, 360.0) + 360.0, 360.0);
  float phi = theta > 180 ? theta - 360 : theta; // keep the servo cable within +-180
  moveBoth(phi, servoForR(r));
  pinR = r; pinTheta = theta;
}

// ================= seal data =================
const int MAXFIX = 300;
time_t fixT[MAXFIX]; float fixLat[MAXFIX], fixLon[MAXFIX]; int nFix = 0;

time_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2; long era = (y >= 0 ? y : y - 399) / 400; unsigned yoe = y - era * 400;
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (time_t)(era * 146097 + (long)doe - 719468);
}
bool parseFix(const char* s, time_t& t, float& la, float& lo) {
  int Y, M, D, h, mi, se;
  if (sscanf(s, "%d-%d-%dT%d:%d:%dZ,%f,%f", &Y, &M, &D, &h, &mi, &se, &la, &lo) != 8) return false;
  t = daysFromCivil(Y, M, D) * 86400 + h * 3600 + mi * 60 + se; return true;
}

// backup: 2026-11-20 .. 11-28 (used if OSMC can't be reached)
const char* EMB[] = {"2026-11-20T15:42:00Z,57.41,-7.56","2026-11-21T11:27:00Z,57.44,-7.70","2026-11-21T12:13:00Z,57.44,-7.71",
  "2026-11-21T12:59:00Z,57.44,-7.72","2026-11-21T14:27:00Z,57.44,-7.73","2026-11-23T13:52:00Z,58.24,-8.13","2026-11-24T11:44:00Z,58.81,-7.54",
  "2026-11-24T17:50:00Z,58.85,-7.32","2026-11-24T18:22:00Z,58.85,-7.29","2026-11-25T13:07:00Z,58.82,-6.56","2026-11-25T15:48:00Z,58.82,-6.48",
  "2026-11-25T18:51:00Z,58.83,-6.35","2026-11-26T12:25:00Z,59.05,-5.88","2026-11-26T13:53:00Z,59.06,-5.89","2026-11-26T15:29:00Z,59.07,-5.86",
  "2026-11-26T18:47:00Z,59.08,-5.76","2026-11-27T12:05:00Z,59.13,-5.35","2026-11-27T19:14:00Z,59.02,-5.30","2026-11-28T16:04:00Z,58.89,-4.87",
  "2026-11-28T19:05:00Z,58.89,-4.90"};
bool usingBackup = false;
String srcStatus = "not fetched yet";   // what happened on the last OSMC attempt
time_t srcFetchedAt = 0;                // when the data in memory was loaded
bool lastReplay = false;                // true if the last refresh had to replay another day
void loadBackup() {
  nFix = 0;
  for (auto s : EMB) if (parseFix(s, fixT[nFix], fixLat[nFix], fixLon[nFix])) nFix++;
  usingBackup = true; srcFetchedAt = time(nullptr);
  Serial.printf("Using backup seal data (%d fixes, 11/20-11/28)\n", nFix);
}

bool fetchFixes() {
  if (WiFi.status() != WL_CONNECTED) { srcStatus = "no WiFi"; return false; }
  String url = String("https://osmc.noaa.gov/erddap/tabledap/OSMC_30day.csv?time,latitude,longitude&platform_code=%22")
             + PLATFORM + "%22&time%3E=now-30days&distinct()&orderBy(%22time%22)";
  WiFiClientSecure client; client.setInsecure();
  HTTPClient http; http.setTimeout(20000);
  if (!http.begin(client, url)) { srcStatus = "could not start HTTPS"; return false; }
  int code = http.GET();
  if (code != 200) {
    srcStatus = code < 0 ? String("connection failed (") + http.errorToString(code) + ")"
                         : String("HTTP ") + code + (code == 404 ? " (no recent fixes for this seal?)" : "");
    Serial.printf("OSMC: %s\n", srcStatus.c_str()); http.end(); return false;
  }
  String body = http.getString(); http.end();
  int n = 0, start = 0, lineNo = 0;
  while (start < (int)body.length() && n < MAXFIX) {
    int end = body.indexOf('\n', start); if (end < 0) end = body.length();
    String line = body.substring(start, end); start = end + 1;
    if (lineNo++ < 2) continue;
    if (parseFix(line.c_str(), fixT[n], fixLat[n], fixLon[n])) n++;
  }
  if (n < 2) { srcStatus = "too few fixes in reply"; Serial.println("OSMC: too few fixes"); return false; }
  nFix = n; usingBackup = false; srcFetchedAt = time(nullptr); srcStatus = "ok";
  Serial.printf("OSMC: %d fixes\n", nFix); return true;
}

bool sealAt(time_t t, float& la, float& lo) {
  if (nFix < 2 || t < fixT[0]) return false;
  if (t >= fixT[nFix - 1]) { la = fixLat[nFix - 1]; lo = fixLon[nFix - 1]; return true; }
  for (int i = 0; i < nFix - 1; i++) if (t <= fixT[i + 1]) {
    float f = (float)(t - fixT[i]) / (float)(fixT[i + 1] - fixT[i]);
    la = fixLat[i] + f * (fixLat[i + 1] - fixLat[i]); lo = fixLon[i] + f * (fixLon[i + 1] - fixLon[i]); return true;
  }
  return false;
}

// distance (km) + bearing (deg) from where the seal was at dayStart (UTC midnight) to where it is at t
bool sealFromMidnight(time_t dayStart, time_t t, float& dKm, float& bearing) {
  float la0, lo0, la, lo;
  if (!sealAt(dayStart, la0, lo0) || !sealAt(t, la, lo)) return false;
  float east = (lo - lo0) * 111.32 * cos(radians((la0 + la) / 2)), north = (la - la0) * 110.57;
  dKm = sqrt(east * east + north * north);
  bearing = fmod(degrees(atan2(east, north)) + 360.0, 360.0);
  return true;
}

// distance (km) + bearing (deg) of the seal since its midnight, for display time T
bool sealToday(time_t T, float& dKm, float& bearing, time_t& played) {
  if (nFix < 2) loadBackup();
  time_t t = T - LAG_S;
  bool covered = (t - t % 86400) >= fixT[0] && t <= fixT[nFix - 1] + 6 * 3600;
  lastReplay = !covered;
  if (!covered) {                                            // replay one of the full days we have
    time_t first = fixT[0] - fixT[0] % 86400 + 86400, last = fixT[nFix - 1] - fixT[nFix - 1] % 86400;
    long nDays = (last - first) / 86400;
    if (nDays < 1) return false;
    t = first + ((T / 86400) % nDays) * 86400 + t % 86400;
  }
  played = t;
  return sealFromMidnight(t - t % 86400, t, dKm, bearing);
}

void refresh();

// where the seal data comes from right now
void printSource() {
  char a[20] = "-", b[20] = "-", c[20] = "-";
  struct tm t;
  if (srcFetchedAt > 1700000000) { localtime_r(&srcFetchedAt, &t); strftime(a, sizeof a, "%m/%d %H:%M", &t); }
  if (nFix > 0) { gmtime_r(&fixT[0], &t); strftime(b, sizeof b, "%m/%d %H:%M", &t); gmtime_r(&fixT[nFix - 1], &t); strftime(c, sizeof c, "%m/%d %H:%M", &t); }
  if (usingBackup)
    Serial.printf("  DATA: BACKUP built into the code (%d fixes, %s .. %s UTC). Last OSMC try: %s\n", nFix, b, c, srcStatus.c_str());
  else
  { Serial.printf("  DATA: LIVE from NOAA OSMC ERDDAP, downloaded %s (%d fixes, %s .. %s UTC)\n", a, nFix, b, c);
    if (srcStatus != "ok") Serial.printf("        (latest OSMC try failed: %s -> still using the data downloaded above)\n", srcStatus.c_str()); }
  if (lastReplay) Serial.println("        (no data for the exact day -> replaying another day we have)");
}

// ================= shadow LED =================

// continuous LED position (0..NUM_LEDS) that makes the shadow point at hourAngle, for the current pin position
float ledPosForAngle(float hourAngle) {
  float px = pinR * sin(radians(pinTheta)), py = pinR * cos(radians(pinTheta));
  float tx = LED_RING_R * sin(radians(hourAngle)), ty = LED_RING_R * cos(radians(hourAngle));
  float ux = px - tx, uy = py - ty, L = sqrt(ux * ux + uy * uy); ux /= L; uy /= L;
  float b = px * ux + py * uy, c = px * px + py * py - LED_RING_R * LED_RING_R, s = -b + sqrt(b * b - c);
  float a = fmod(degrees(atan2(px + s * ux, py + s * uy)) + 360.0, 360.0);
  return a / (360.0 / NUM_LEDS);                     // e.g. 17.4 = between position 17 and 18
}

int ledIndex(int k) {                                // clockwise ring position k from 12 o'clock -> strip index
  int idx = STRIP_IS_CW ? LED_AT_12 + k : LED_AT_12 - k;
  return LED_OFFSET + ((idx % NUM_LEDS) + NUM_LEDS) % NUM_LEDS;
}

// light the two LEDs around the exact position, cross-faded (used while things move)
void showShadowBlend(float hourAngle) {
  float p = ledPosForAngle(hourAngle);
  int k0 = (int)floor(p); float frac = p - k0;
  float w0 = 1 - frac, w1 = frac;
  w0 *= w0; w1 *= w1;                                // gamma: looks more even to the eye
  strip.clear();
  strip.setPixelColor(ledIndex(k0),     strip.Color(255 * w0, 255 * w0, 255 * w0));
  strip.setPixelColor(ledIndex(k0 + 1), strip.Color(255 * w1, 255 * w1, 255 * w1));
  strip.show();
}

// sweep the shadow once around the clock, cross-fading between neighbouring LEDs
void clockSweep(float seconds) {
  Serial.printf("clock sweep: %.0f s, pin r=%.1f mm theta=%.0f deg\n", seconds, pinR, pinTheta);
  const int FRAME_MS = 20;
  int frames = max(1, (int)(seconds * 1000 / FRAME_MS));
  for (int f = 0; f <= frames; f++) {
    int h = 12 * f / frames;                                     // 0..12: which hour we're at
    strip.clear(); strip.setPixelColor(ledForHour(h * 30.0), strip.Color(255, 255, 255)); strip.show();
    delay(FRAME_MS);
  }
  delay(600);
  refresh();
}

// int ledForHour(float hourAngle) {                    // strip index of the LED nearest to the needed position
//   int k = (int)lround(ledPosForAngle(hourAngle)) % NUM_LEDS;
//   return ledIndex(k);
// }

int ledForHour(float hourAngle) {                    // strip index of the LED nearest to the needed position
  float p = ledPosForAngle(hourAngle);
  int k = (int)lround(p) % NUM_LEDS;
  int idx = ledIndex(k);
  Serial.printf("  [LED calc] pin r=%.1f th=%.0f | hour %.1f deg | light at %.1f deg (pos %.2f) -> k=%d -> strip #%d  (AT_12=%d CW=%d)\n",
                pinR, pinTheta, hourAngle, p * 360.0 / NUM_LEDS, p, k, idx, LED_AT_12, STRIP_IS_CW);
  return idx;
}

// ================= play: one seal day, 24 h squeezed into a few minutes, repeating =================
void printDays() {
  Serial.print("  days with data (UTC):");
  for (time_t d = fixT[0] - fixT[0] % 86400; d <= fixT[nFix - 1]; d += 86400) {
    struct tm t; gmtime_r(&d, &t); Serial.printf(" %02d-%02d", t.tm_mon + 1, t.tm_mday);
  }
  Serial.println();
}

// MADE-UP demo day (not real data): {hour, km east, km north} from the seal's midnight position.
// Swims out north-east, curves east and south, then comes back home -> the loop repeats smoothly.
const float DEMO[][3] = {
  { 0,  0,   0}, { 2,  2,   3}, { 4,  5,   9}, { 6, 12,  16}, { 8, 22,  19}, {10, 32,  14}, {12, 40,   4},
  {14, 37,  -9}, {16, 27, -15}, {18, 15, -11}, {20,  7,  -2}, {22,  2,   1}, {24,  0,   0}};
const int N_DEMO = sizeof(DEMO) / sizeof(DEMO[0]);
void demoAt(float simS, float& dKm, float& bearing) {
  float h = constrain(simS / 3600.0, 0, 24);
  int i = 0; while (i < N_DEMO - 2 && h > DEMO[i + 1][0]) i++;
  float f = (h - DEMO[i][0]) / (DEMO[i + 1][0] - DEMO[i][0]);
  float e = DEMO[i][1] + f * (DEMO[i + 1][1] - DEMO[i][1]), n = DEMO[i][2] + f * (DEMO[i + 1][2] - DEMO[i][2]);
  dKm = sqrt(e * e + n * n);
  bearing = fmod(degrees(atan2(e, n)) + 360.0, 360.0);
}

void playDay(time_t dayStart, float minutes, bool demo) {
  char name[16]; struct tm dt; gmtime_r(&dayStart, &dt); strftime(name, sizeof name, "%Y-%m-%d", &dt);
  const float speed = 86400.0 / (minutes * 60.0);         // seal seconds per real second
  const unsigned long TICK_MS = demo ? 200 : 500;        // how often the pin is updated
  if (demo) Serial.printf("\nPLAY DEMO (made-up path, not real data): 24 h -> %.0f s, repeating. Type anything to stop.\n", minutes * 60);
  else { Serial.printf("\nPLAY %s (seal's day, UTC): 24 h -> %.1f min (x%.0f), repeating. Type anything to stop.\n", name, minutes, speed); printSource(); }
  manualPos = false;
  for (int lap = 1; ; lap++) {
    Serial.printf("-- lap %d --\n", lap);
    unsigned long start = millis(); int lastHour = -1;
    while (true) {
      unsigned long tick = millis();
      float simS = (tick - start) / 1000.0 * speed;       // seconds since the seal's midnight
      if (simS > 86400) break;
      float d = 0, b = pinTheta;
      if (demo) demoAt(simS, d, b);
      else {
        time_t origin = max(dayStart, fixT[0]);           // where the seal was at midnight (or first fix that day)
        if (!sealFromMidnight(origin, dayStart + (time_t)simS, d, b)) { d = 0; b = pinTheta; }
      }
      float r = rFromKm(d), th = d > 0.5 ? b : pinTheta;  // near the centre keep the old direction (no spinning)
      hourAngleNow = fmod(simS / 3600.0, 12.0) * 30.0;    // clock shows the seal's time of day
      float dth = fabs(fmod(th - pinTheta + 540.0, 360.0) - 180.0);
      if (fabs(r - pinR) > 0.3 || dth > 0.5) movePin(r, th);
      showShadowBlend(hourAngleNow);
      int hr = (int)(simS / 3600);
      if (hr != lastHour && (!demo || hr % 3 == 0)) {
        lastHour = hr;
        Serial.printf("  %02d:00 UTC  %5.1f km toward %s (%3.0f deg)  r=%4.1f mm\n", hr, d, compass(b), b, r);
      }
      while (millis() - tick < TICK_MS) {                 // wait, but stop as soon as something is typed
        if (Serial.available()) {
          delay(50); while (Serial.available()) Serial.read();
          Serial.println("play stopped");
          refresh(); return;
        }
        delay(10);
      }
    }
    // end of the day: hold 2 s, then the next lap starts back at the centre
    unsigned long hold = millis();
    while (millis() - hold < 2000) {
      if (Serial.available()) { delay(50); while (Serial.available()) Serial.read(); Serial.println("play stopped"); refresh(); return; }
      delay(10);
    }
  }
}

// "play" = made-up 20 s demo | "play today" = the day shown now | "play 11-25" | "play 2026-11-25" | add minutes: "play 11-25 2"
const float DEMO_SECONDS = 20;
void startPlay(String arg) {
  arg.trim();
  if (arg.length() == 0) { playDay(0, DEMO_SECONDS / 60.0, true); return; }
  if (nFix < 2) loadBackup();
  float minutes = 5; int Y, M, D; time_t dayStart;
  struct tm last; gmtime_r(&fixT[nFix - 1], &last);
  if (sscanf(arg.c_str(), "%d-%d-%d %f", &Y, &M, &D, &minutes) >= 3) {
    dayStart = daysFromCivil(Y, M, D) * 86400;
  } else if (sscanf(arg.c_str(), "%d-%d %f", &M, &D, &minutes) >= 2) {
    dayStart = daysFromCivil(last.tm_year + 1900, M, D) * 86400;
  } else {                                                // "play today": the day the clock is showing now
    sscanf(arg.c_str() + (arg.startsWith("today") ? 5 : 0), "%f", &minutes);
    float d, b; time_t played;
    if (!sealToday(displayTime(), d, b, played)) { Serial.println("no seal data"); return; }
    dayStart = played - played % 86400;
  }
  minutes = constrain(minutes, 0.5, 60);
  if (dayStart + 86400 <= fixT[0] || dayStart > fixT[nFix - 1]) {
    Serial.println("no data for that day"); printDays(); return;
  }
  if (dayStart < fixT[0]) Serial.println("  (data starts later that day: the pin stays at the centre until the first fix)");
  playDay(dayStart, minutes, false);
}

// ================= main update =================
void refresh() {
  time_t T = displayTime(); struct tm lt; localtime_r(&T, &lt);
  float hourAngle = ((lt.tm_hour % 12) + lt.tm_min / 60.0) * 30.0;
  hourAngleNow = hourAngle;
  Serial.printf("\n%s %04d-%02d-%02d %02d:%02d\n", liveTime ? "[live]" : "[set] ", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);

  float r, theta;
  if (manualPos) {
    r = manR; theta = manTheta;
    Serial.printf("  manual: %.1f km toward %s (%.0f deg)  -> r = %.1f mm\n", kmFromR(r), compass(theta), theta, r);
  } else {
    float d, bearing; time_t played;
    if (sealToday(T, d, bearing, played)) {
      struct tm pt; gmtime_r(&played, &pt);
      r = rFromKm(d); theta = d > 0.05 ? bearing : pinTheta;
      Serial.printf("  seal (%s %02d/%02d %02d:%02d UTC): since midnight swam %.1f km toward %s (%.0f deg) = %.0f%% of an average day\n",
                    usingBackup ? "backup" : "OSMC", pt.tm_mon + 1, pt.tm_mday, pt.tm_hour, pt.tm_min, d, compass(bearing), bearing, 100 * d / AVG_DAY_KM);
    } else { r = 0; theta = pinTheta; Serial.println("  no seal data -> centre"); }
    printSource();
  }
  if (fabs(r - pinR) > 0.3 || fabs(theta - pinTheta) > 0.5) movePin(r, theta);
  int led = ledForHour(hourAngle);
  strip.clear(); strip.setPixelColor(led, strip.Color(255, 255, 255)); strip.show();
  Serial.printf("  magnet r=%.1f mm, theta=%.0f deg | plate %.0f deg, servo %.1f deg | hour hand %.1f deg -> LED #%d\n",
                pinR, pinTheta, stepPos * 360.0 / (RING_RATIO * STEPS_PER_REV), servoDeg, hourAngle, led);
}

void printHelp() {
  Serial.println("\n---------------- commands / ranges ----------------");
  Serial.println("  now | HH:MM | YYYY-MM-DD HH:MM        time");
  Serial.printf ("  km <0..%.0f> <bearing 0..360>          magnet as seal distance (north = 0, east = 90)\n", D_MAX_KM);
  Serial.printf ("  <r 0..%.0f mm> <theta 0..360>          magnet in mm (clock uses 0..%.0f)\n", R_MECH_MAX, R_MAX_MM);
  Serial.println("  auto                                   follow the seal again");
  Serial.println("  0..12                                  test: magnet to centre, clock shows that hour");
  Serial.printf ("  s <0..180> | c <deg> | a <-180..180> | z | l <ring LED 0..%d, -1 = off> | ?\n", NUM_LEDS - 1);
  Serial.printf ("  scale: 1 km = %.1f mm, 10 km = %.1f mm, one average day (%.0f km) = %.1f mm, %.0f km = %.0f mm\n",
                 rFromKm(1), rFromKm(10), AVG_DAY_KM, rFromKm(AVG_DAY_KM), D_MAX_KM, R_MAX_MM);
  Serial.printf ("  SERVO_AT_0 = %.2f, servo range %.1f..%.1f deg\n", SERVO_AT_0, servoForR(0), servoForR(R_MECH_MAX));
  Serial.println("  clock [seconds]                        sweep the shadow once around (default 12 s)");
  Serial.println("  play                                   made-up demo path, 24 h in 20 s, repeating");
  Serial.println("  play today | MM-DD | YYYY-MM-DD [min]  replay a real seal day, 24 h in 5 min (default), repeating");
  Serial.println("  src | fetch                            show where the data comes from | try OSMC again now");
  Serial.println("---------------------------------------------------");
}

void handle(String s) {
  s.trim(); if (!s.length()) return;
  float a, b; int Y, M, D, h, mi;
  if (s == "?") { printHelp(); return; }
  if (s.equalsIgnoreCase("src")) { printSource(); return; }
  if (s.equalsIgnoreCase("fetch")) { if (!fetchFixes()) Serial.println("  OSMC failed, keeping current data"); printSource(); return; }
  if (s.equalsIgnoreCase("now")) { liveTime = true; refresh(); return; }
  if (s.startsWith("play")) { startPlay(s.substring(4)); return; }
  if (s.equalsIgnoreCase("auto")) { manualPos = false; refresh(); return; }
  if (s == "z") { stepPos = 0; pinTheta = 0; Serial.println("plate = 0 (rack at 12 o'clock)"); return; }
  if (s.startsWith("km") && sscanf(s.c_str() + 2, "%f %f", &a, &b) == 2) {
    if (a < 0 || a > D_MAX_KM) { Serial.printf("km must be 0..%.0f\n", D_MAX_KM); return; }
    manualPos = true; manR = rFromKm(a); manTheta = b; refresh(); return;
  }
  if (s.startsWith("clock")) {                       // "clock" = 12 s per lap, "clock 30" = 30 s per lap
    float sec = 12; sscanf(s.c_str() + 5, "%f", &sec);
    clockSweep(constrain(sec, 2, 120)); return;
  }
  if (s.charAt(0) == 's' && sscanf(s.c_str() + 1, "%f", &a) == 1) { if (a >= 0 && a <= 180) { moveServoSlow(a); Serial.printf("servo %.1f\n", a); } return; }
  if (s.charAt(0) == 'c' && sscanf(s.c_str() + 1, "%f", &a) == 1) { SERVO_AT_0 = a; Serial.printf("SERVO_AT_0 = %.2f (copy into the code)\n", a); return; }
  if (s.charAt(0) == 'a' && sscanf(s.c_str() + 1, "%f", &a) == 1) {
    if (a < -180 || a > 180) { Serial.println("plate must be -180..180"); return; }
    moveBoth(a, servoDeg); Serial.printf("plate %.1f\n", a); return;
  }
  if (s.charAt(0) == 'l') {
    int k; if (sscanf(s.c_str() + 1, "%d", &k) != 1) return;
    strip.clear(); if (k >= 0 && k < NUM_LEDS) strip.setPixelColor(LED_OFFSET + k, strip.Color(255, 255, 255));
    strip.show(); Serial.printf("ring LED %d (strip #%d)\n", k, LED_OFFSET + k); return;
  }
  // test: type 12, 1, 2 ... -> magnet at the centre, clock shows that hour
  if (isDigit(s.charAt(0)) && s.indexOf(' ') < 0 && s.indexOf(':') < 0 && s.indexOf('-') < 0) {
    int hh = s.toInt();
    if (hh < 0 || hh > 12) { Serial.println("hour must be 0..12"); return; }
    manualPos = true; manR = 0; manTheta = pinTheta;
    time_t base = time(nullptr); struct tm lt; localtime_r(&base, &lt);
    lt.tm_hour = hh % 12; lt.tm_min = 0; lt.tm_sec = 0; lt.tm_isdst = -1;
    setTime0 = mktime(&lt); setMillis0 = millis(); liveTime = false;
    refresh(); return;
  }
  if (sscanf(s.c_str(), "%d-%d-%d %d:%d", &Y, &M, &D, &h, &mi) == 5 || (s.indexOf(':') > 0 && sscanf(s.c_str(), "%d:%d", &h, &mi) == 2)) {
    time_t base = time(nullptr); struct tm lt; localtime_r(&base, &lt);
    if (s.indexOf('-') > 0) { lt.tm_year = Y - 1900; lt.tm_mon = M - 1; lt.tm_mday = D; }
    lt.tm_hour = h; lt.tm_min = mi; lt.tm_sec = 0; lt.tm_isdst = -1;
    setTime0 = mktime(&lt); setMillis0 = millis(); liveTime = false; refresh(); return;
  }
  if (sscanf(s.c_str(), "%f %f", &a, &b) == 2) {
    if (a < 0 || a > R_MECH_MAX) { Serial.printf("r must be 0..%.0f mm\n", R_MECH_MAX); return; }
    manualPos = true; manR = a; manTheta = b; refresh(); return;
  }
  Serial.println("unknown command, type ?");
}

void setup() {
  Serial.begin(115200);
  pinMode(ST_IN1, OUTPUT); pinMode(ST_IN2, OUTPUT); pinMode(ST_IN3, OUTPUT); pinMode(ST_IN4, OUTPUT);
  stepper.setSpeed(STEPPER_RPM);
  servo.setPeriodHertz(50); servo.attach(SERVO_PIN, 500, 2400); servoDeg = SERVO_AT_0; servoWriteF(servoDeg);
  strip.begin(); strip.setBrightness(255); strip.clear(); strip.show();
  setenv("TZ", TZ_LOCAL, 1); tzset();

  Serial.printf("\nWiFi \"%s\"", SECRET_SSID);
  WiFi.mode(WIFI_STA); WiFi.begin(SECRET_SSID, SECRET_PASSWORD);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) { delay(300); Serial.print('.'); }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(" ok");
    configTzTime(TZ_LOCAL, "pool.ntp.org");
    t0 = millis(); while (time(nullptr) < 1700000000 && millis() - t0 < 10000) delay(200);
    if (!fetchFixes()) loadBackup();
  } else { Serial.printf(" failed (status %d), offline\n", WiFi.status()); loadBackup(); }
  if (time(nullptr) < 1700000000) {                        // no internet time: use compile time
    struct tm bt = {}; char mon[4];
    sscanf(__DATE__, "%3s %d %d", mon, &bt.tm_mday, &bt.tm_year); sscanf(__TIME__, "%d:%d:%d", &bt.tm_hour, &bt.tm_min, &bt.tm_sec);
    const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    bt.tm_mon = (strstr(months, mon) - months) / 3; bt.tm_year -= 1900; bt.tm_isdst = -1;
    struct timeval tv = { mktime(&bt), 0 }; settimeofday(&tv, nullptr);
    Serial.println("clock set from compile time (type HH:MM to correct)");
  }
  Serial.println("Start with the rack pointing at 12 o'clock (north).");
  printHelp();
  refresh();
}

void loop() {
  static String line; static unsigned long lastRefresh = millis(), lastFetch = millis(), lastChar = 0;
  while (Serial.available()) {
    char ch = Serial.read(); lastChar = millis();
    if (ch == '\n' || ch == '\r') { handle(line); line = ""; } else line += ch;
  }
  if (line.length() && millis() - lastChar > 300) { handle(line); line = ""; }   // works without a line ending too
  if (millis() - lastRefresh > 60000) { lastRefresh = millis(); refresh(); }
  if (millis() - lastFetch > 3UL * 3600 * 1000) { lastFetch = millis(); fetchFixes(); }
}