// Two-colour front LED: what the user sees, described in the README. It only informs: it never allows or cuts anything.
// No Arduino dependency, so this file can also be compiled and tested on a PC.
#pragma once
#include "safety_gate.h"

namespace oal {

enum LedColor : uint8_t { LED_OFF = 0, LED_RED = 1, LED_GREEN = 2, LED_AMBER = 3 };   // one bit per die, amber (orange) = both

// `error`: pins taken or current limit disabled. `ap`: WLED opened its own setup network. `network`: WLED is connected to the router.
inline LedColor statusLed(const Gate &p, bool error, bool ap, bool network, uint32_t ms) {
  const bool blink = ms % 1000 < 500;
  if (error) return LED_RED;
  if (!p.armed()) {
    if (p.canRelease(ms)) return LED_GREEN;                               // held long enough: can be released
    const LedColor c = isFault(p.cause()) ? LED_RED : LED_AMBER;
    return p.ready() ? (blink ? c : LED_OFF) : c;                         // blinking: the press will be accepted; steady: wait
  }
  if (ap) return blink ? LED_GREEN : LED_AMBER;
  return network || blink ? LED_GREEN : LED_OFF;
}

}  // namespace oal
