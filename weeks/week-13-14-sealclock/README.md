# 🦭 The Seal Clock — Weeks 13–14

[← Back to the main journal](../../README.md)

Ambient Display · Ko-Qin Mei, with Kai

*The Seal Clock* is an off-center **shadow clock**. A small pin stands on the face, and one LED
in a ring of 36 lights up so that the pin's shadow points at the hour. The pin isn't fixed: a
magnet under the face drags it around. Its position shows **how far and in which direction one
real seal has swum since its midnight**. The seal is WMO 9902368, tagged off the Outer Hebrides,
Scotland, and its positions come from NOAA's OSMC ERDDAP web API. North is 12 o'clock. Distance
is on a log scale, and a dotted ring marks one average day (43 km). The clock still tells the
time correctly wherever the pin goes.

Each entry follows the same pattern: **goal → what I did → decisions and why → problems and
iteration → next**. Each entry is tagged as fabrication and/or microelectronics.

## Entries

| Week | Date | Track | Entry |
|---|---|---|---|
| Week 13 | Nov 29 | Electronics · concept | [From "a tree that falls apart" to an off-center shadow clock](2026-11-29.md) |
| Week 13 | Nov 30 | Electronics (web API) | [What should move the pin? Finding one seal](2026-11-30.md) |
| Week 13 | Dec 1 | Fabrication | [Mechanism sketch: one motor for the angle, one for the distance](2026-12-01.md) |
| Week 13 | Dec 3 | Fabrication (laser) | [Exploded views and five rounds of laser-cut files](2026-12-03.md) |
| Week 13 | Dec 4 | Fabrication (3D print) · light | [Printing the track, shrinking to 20 cm, and looking for darkness](2026-12-04.md) |
| Week 13 | Dec 5 | Fabrication · electronics | [No glue, a rack that didn't fit, the first seal code, and raising the light](2026-12-05.md) |
| Week 14 | Dec 6 | Electronics · fabrication | [The LED strip dies, a faster build, and keeping the seal](2026-12-06.md) |
| Week 14 | Dec 7 | Electronics · fabrication | [Integration night: calibration, LED mapping, and the API going down](2026-12-07.md) |
| Week 14 | Dec 8 | Electronics · reflection | [Critique day: what broke, what I'd do differently](2026-12-08.md) |

## The decisions that shaped it

| Question | Options I tried | Decision | Why |
|---|---|---|---|
| What moves the pin? | sun/moon, crime, city centre of gravity, balloons, buoys, a sloth, campus animals | **one tagged seal** | one individual on a continuous track: it *runs*, it doesn't *jump* |
| How does the pin move? | arm, XY plotter, linkage, cable robot | **turntable + rack (polar)** | the data is "direction + distance"; strings would cast shadows |
| How does it look clean? | rod through the face | **magnet under the face** | the pin seems to move on its own |
| How far can it go? | linear, linear + soft edge | **log scale, 50 mm max** | 1 km and 60 km are both readable; it never hits the edge |
| What if the API is down? | — | **backup data + replay + 25-day lag + a LIVE/BACKUP label** | the clock must always move, and it must be honest about its source |
| How sharp is the shadow? | hour + minute hands, flat light | **hour hand only, LEDs 25 mm up, 15° tilt** | two lights wash out each other's shadow; light from above gives a crisp shadow |
| How big? | Ø24 cm | **Ø20 cm** | the groove ring prints in one piece |
| How is it held together? | glue | **M3 heat-set inserts** | no glue, and it can be taken apart |

## Diagrams

**System diagram:** what talks to what. Inputs (the OSMC web API, NTP time, backup data,
Serial commands) → what the ESP32 computes, step by step → the three outputs (stepper for the
angle, servo for the distance, LED ring for the shadow) → what a viewer reads.

![System diagram](../../assets/images/sealclock/system_diagram.png)

**Data fallback flowchart:** how start-up and each refresh decide between LIVE data, BACKUP data,
and replaying a day, so the clock always moves even when the API doesn't answer.

![Data fallback flowchart](../../assets/images/sealclock/data_fallback_diagram.png)

## Pins

| Part | ESP32 pin |
|---|---|
| ULN2003 → 28BYJ-48 (IN1–IN4) | 27, 33, 15, 32 |
| Servo (rack) | 13 |
| WS2812 ring, 36 LEDs (data) | 14 |

## Files

- **Code:** [`assets/code/sealclock`](../../assets/code/sealclock/): `seal_clock.ino` (the final
  clock, with `play`) and `manual_control.ino` (calibration). Wi-Fi details go in a separate
  `secrets.h`, which is not in this repo.
- **CAD:** [`assets/cad-files/sealclock`](../../assets/cad-files/sealclock/): 3D-print files
  (`print/`, .3mf), laser-cut files (`laser/`, .svg), and the diagram SVGs.

---

*Process note:* I used Claude (Anthropic) as a design and coding assistant during this project:
to search for APIs and analyse the seal data, generate gear, laser-cut and 3D-print geometry, write
and debug the ESP32 code, and draw the diagrams. Images labelled "CAD render" are previews of those
generated files; the photos are of our own build.
