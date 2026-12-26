// Strip safety gate: the only authority over GPIO7 (LED_EN).
// No Arduino dependency, so this file can also be compiled and tested on a PC.
// Policy: no permission is ever stored. After a boot, a reset, a 5 V loss or any fault, GPIO7 stays at 0
// until a healthy period has passed and the button has been fully pressed (released, held 1 to 3 s, released).
#pragma once
#include <atomic>
#include <math.h>
#include <stdint.h>

namespace oal {

// Schematic values. If a resistor changes in the schematic, change it here too.
constexpr float VREF = 3.3f, R401 = 33e3f, R413 = 330e3f, R420 = 220e3f, R403 = 10e3f, R414 = 100e3f, R415 = 68e3f;

constexpr uint32_t T_HEALTHY = 3000;    // time without any fault before the button is listened to (supervisor U302: 280 ms at most)
constexpr uint32_t T_DEBOUNCE = 50;     // stable button
constexpr uint32_t T_PRESS_MIN = 1000;  // shorter: could be a glitch, never a press
constexpr uint32_t T_PRESS_MAX = 3000;  // longer: not a press (WLED keeps 10 s for the factory reset)
constexpr uint32_t T_BLIND = 200;       // WLED loop blocked for longer: that time was not watched, so the wait and the press start over
constexpr uint32_t T_AUX = 250;         // turn-on: 19 ms typ., 56 ms calculated worst case (DVDT at 0.81 uA, C105 at +10 %)
constexpr uint32_t T_PROBE = 500;       // an implausible or too hot reading is tolerated for this long
constexpr float STRIP_REARM = 50, BOARD_REARM = 65;   // °C, 15 °C below the hardware trips (65 and 80 °C)
constexpr float STRIP_MAX = 75, BOARD_MAX = 90;       // °C as read, strip on: backup in case the U401 comparators did not trip

enum class Cause : uint8_t { NO_CAUSE, STARTUP, CONFIG, SUPPLY, THERMAL, EFUSE, OVERVOLTAGE, STRIP, PROBE };
inline bool isFault(Cause c) { return c >= Cause::THERMAL; }

inline const char *text(Cause c) {
  switch (c) {
    case Cause::NO_CAUSE: return "none";
    case Cause::STARTUP: return "startup";
    case Cause::CONFIG: return "WLED setting incompatible with the board";
    case Cause::SUPPLY: return "input 5 V missing or too low";
    case Cause::THERMAL: return "overheating, or board probe missing";
    case Cause::EFUSE: return "overload";
    case Cause::OVERVOLTAGE: return "input 5 V too high";
    case Cause::STRIP: return "strip 5 V collapsed: short circuit, or 5 V dip";
    case Cause::PROBE: return "strip probe missing or implausible";
  }
  return "unknown";
}

// Falling edges recorded by the interrupts. A single word: read and clear is one operation, so nothing is lost in between.
enum Edge : uint32_t { F_AUX = 1, F_VIN = 2, F_FLT = 4, F_OV = 8, F_THERM = 16, F_SERIOUS = F_VIN | F_FLT | F_OV | F_THERM };

// 10k B3950 NTC resistance to °C; NAN outside -10 to 100 °C (probe open, shorted or missing).
inline float celsius(float r) {
  if (!(r > 0)) return NAN;
  float t = 1.f / (1.f / 298.15f + logf(r / 10e3f) / 3950.f) - 273.15f;
  return t >= -10 && t <= 100 ? t : NAN;
}
// `load`: resistance that the sensing divider adds in parallel with the NTC.
inline float resistance(float v, float pullup, float load) {
  if (!(v > 0.02f && v < VREF)) return NAN;
  float g = (VREF - v) / (v * pullup) - 1.f / load;
  return g > 0 ? 1.f / g : NAN;
}
inline float tempStrip(float volts) { return celsius(resistance(volts * (R413 + R420) / R420, R401, R413 + R420)); }
inline float tempBoard(float volts) { return celsius(resistance(volts * (R414 + R415) / R415, R403, R414 + R415)); }

struct Inputs {
  uint32_t ms;                       // microcontroller clock
  uint32_t edges;                    // Edge: falls since the previous call, taken BEFORE the levels below
  bool therm, flt, aux, vin, ov;     // levels of GPIO21, 18, 17, 9 and 10: 1 when all is well (aux: strip on)
  bool button;                       // true = pressed
  float strip, board;                // °C, NAN if implausible
  bool configOk;                     // the usermod owns every safety pin and WLED limits the current
  bool wanted;                       // WLED wants the strip on (network, Hyperion, preset, button...): never sufficient
};

class Gate {
 public:
  // Returns the level to apply to GPIO7.
  bool update(const Inputs &e) {
    if (!seen_) { seen_ = true; tBad_ = tBtn_ = tProbe_ = tAux_ = tLoop_ = e.ms; raw_ = btn_ = e.button; }
    const bool probesOk = !isnan(e.strip) && !isnan(e.board), tooHot = e.strip >= STRIP_MAX || e.board >= BOARD_MAX;
    if (probesOk && !tooHot) tProbe_ = e.ms;
    if (e.button != raw_) { raw_ = e.button; tBtn_ = e.ms; }
    if (e.ms - tBtn_ >= T_DEBOUNCE) btn_ = raw_;

    Cause c = Cause::NO_CAUSE;
    if (!e.flt || e.edges & F_FLT) c = Cause::EFUSE;
    else if (!e.ov || e.edges & F_OV) c = Cause::OVERVOLTAGE;
    else if (!e.therm || e.edges & F_THERM) c = isnan(e.strip) ? Cause::PROBE : Cause::THERMAL;    // the same line also trips on a missing probe
    else if (!e.vin) c = Cause::SUPPLY;
    else if (e.edges & F_VIN) c = Cause::STRIP;                              // already back: U104 channel 4, or a very short dip
    else if (!e.configOk) c = Cause::CONFIG;
    else if (e.ms - tProbe_ > T_PROBE) c = tooHot ? Cause::THERMAL : Cause::PROBE;
    else if (out_) {                                                         // AUXOFF rises at the end of turn-on and must not fall again
      if (e.aux) auxSeen_ = true;
      if (auxSeen_ ? !e.aux || e.edges & F_AUX : e.ms - tAux_ > T_AUX) c = Cause::STRIP;
    }

    if (c != Cause::NO_CAUSE) { armed_ = false; cause_ = c; tBad_ = e.ms; }
    if (!armed_ && !(probesOk && e.strip < STRIP_REARM && e.board < BOARD_REARM && e.ms - tLoop_ <= T_BLIND)) tBad_ = e.ms;
    tLoop_ = e.ms;

    // Full press, started and finished after the healthy period: no stuck button, no grounded button line, no stale press
    ready_ = !armed_ && e.ms - tBad_ >= T_HEALTHY;
    if (!ready_) step_ = 0;
    else if (step_ == 0) { if (!btn_ && !raw_) step_ = 1; }
    else if (step_ == 1) { if (btn_) { step_ = 2; tPress_ = e.ms; } }
    else if (!btn_) {
      step_ = 0;
      if (e.ms - tPress_ <= T_PRESS_MAX && e.ms - tPress_ >= T_PRESS_MIN) { armed_ = true; ready_ = false; cause_ = Cause::NO_CAUSE; }
    }

    const bool out = armed_ && e.wanted;
    if (out && !out_) { tAux_ = e.ms; auxSeen_ = false; }
    return out_ = out;
  }
  bool armed() const { return armed_; }
  bool ready() const { return ready_; }                        // the press will be accepted
  Cause cause() const { return cause_; }
  bool canRelease(uint32_t ms) const { return step_ == 2 && btn_ && ms - tPress_ >= T_PRESS_MIN && ms - tPress_ <= T_PRESS_MAX; }   // for the status LED only

 private:
  bool seen_ = false, armed_ = false, ready_ = false, out_ = false, btn_ = false, raw_ = false, auxSeen_ = false;
  uint8_t step_ = 0;
  uint32_t tBad_ = 0, tBtn_ = 0, tProbe_ = 0, tAux_ = 0, tPress_ = 0, tLoop_ = 0;
  Cause cause_ = Cause::STARTUP;
};

}  // namespace oal
