// WLED usermod for Open A-Light Rev-B. It is the only owner of GPIO7 (LED_EN, enables the strip eFuse).
// Every decision is made in safety_gate.h; this file only reads and writes the pins.
#include "wled.h"
#include <nvs.h>
#include "status_led.h"

// A fall shorter than one loop would stay invisible if only the levels were read: these interrupts record it.
// They do not cut anything. The trip is done in hardware and latched by U106.
static std::atomic<uint32_t> edges{0};
static void IRAM_ATTR onFall(void *edge) { edges.fetch_or((uint32_t)(uintptr_t)edge); }

class OpenALightUsermod : public Usermod {
 public:
  // Must match the schematic
  static constexpr uint8_t BOARD_PROBE = 4, STRIP_PROBE = 5, BUTTON = 6, LED_EN = 7, LED_IMON = 8, VIN_OK = 9, OV = 10, AUX = 17, FLT = 18, THERM_OK = 21;
  static constexpr uint8_t STATUS_RED = 11, STATUS_GREEN = 12;   // on when low: off as long as the pins are free

  void setup() override {
    turnOnAtBoot = false;                                   // first boot: readFromConfig has not been called yet
    claimPins();
    // History for diagnosis: it never allows or forbids anything
    if (nvs_open("openalight", NVS_READWRITE, &nvs_) != ESP_OK) nvs_ = 0;
    else if (nvs_get_u8(nvs_, "last", &last_) != ESP_OK) last_ = 0;
    // The strip probe reads 129 mV at 50 °C: at 11 dB, the ADC's +/-50 mV would accept a strip at 70 °C
    analogSetPinAttenuation(STRIP_PROBE, ADC_0db);          // 0 to 850 mV, +/-5 mV
    analogSetPinAttenuation(LED_IMON, ADC_0db);
    analogSetPinAttenuation(BOARD_PROBE, ADC_2_5db);        // 0 to 1100 mV, +/-6 mV
    readProbes();
    static const struct { uint8_t pin; uint32_t edge; } WATCHED[] = {{AUX, oal::F_AUX}, {VIN_OK, oal::F_VIN}, {FLT, oal::F_FLT}, {OV, oal::F_OV}, {THERM_OK, oal::F_THERM}};
    for (const auto &x : WATCHED) attachInterruptArg(digitalPinToInterrupt(x.pin), onFall, (void *)(uintptr_t)x.edge, FALLING);
    initialised_ = true;
  }

  // Called while the configuration is read, before WLED opens its outputs.
  bool readFromConfig(JsonObject &) override {
    turnOnAtBoot = false;                                   // always boot with the strip off, whatever the saved setting
    claimPins();
    return true;
  }

  void loop() override {
    if (!initialised_) return;
    const uint32_t ms = millis();
    if (ms - tProbes_ >= 50) { tProbes_ = ms; readProbes(); }

    oal::Inputs e;
    e.ms = ms;
    pinsOk_ = claimPins();
    e.configOk = pinsOk_ && enforceLimit();
    e.edges = edges.exchange(0);                            // before the levels: a fall in between is seen twice rather than never
    e.therm = digitalRead(THERM_OK);
    e.flt = digitalRead(FLT);
    e.ov = digitalRead(OV);
    e.vin = digitalRead(VIN_OK);
    e.aux = digitalRead(AUX);
    e.button = !digitalRead(BUTTON);                        // 0 = pressed, through R306
    e.strip = strip_;
    e.board = board_;
    e.wanted = !offMode;

    const bool wasArmed = gate_.armed();
    const bool on = gate_.update(e);
    digitalWrite(LED_EN, on);
    // The GPIO7 edge sets U106. A fault that arrived during the calculation would be wiped by that edge, so it is read again after the write
    if (on && !on_ && (edges.load() & oal::F_SERIOUS)) digitalWrite(LED_EN, LOW);

    if (gate_.armed() && !wasArmed && !bri) { toggleOnOff(); stateUpdated(CALL_MODE_BUTTON); }    // the press that allows the strip also turns WLED on
    if (on && e.aux && !powered_) strip.trigger();          // the strip has just been powered: send the frame again
    on_ = on;
    powered_ = on && e.aux;
    show(oal::statusLed(gate_, !e.configOk, apActive, WLED_CONNECTED, ms));
    const uint8_t c = (uint8_t)gate_.cause();
    if (oal::isFault(gate_.cause()) && c != last_) {        // GPIO7 is already at 0: the flash write may block for a few tens of ms
      last_ = c;
      if (nvs_ && nvs_set_u8(nvs_, "last", c) == ESP_OK) nvs_commit(nvs_);
    }
  }

  // Locked: the button is used to allow the strip and WLED does not see it. Permission comes on release, so WLED has nothing to replay.
  bool handleButton(uint8_t b) override {
    return b < buttons.size() && buttons[b].pin == BUTTON && !gate_.armed();
  }

  void addToJsonInfo(JsonObject &root) override {
    JsonObject u = root["u"];
    if (u.isNull()) u = root.createNestedObject("u");
    JsonArray l = u.createNestedArray(F("Strip"));
    if (!pinsOk_) l.add(F("ERROR: a board pin (GPIO4 to 10, 17, 18, 21) is used by another setting"));
    else if (!enforceLimit()) l.add(F("ERROR: current limit disabled in the LED settings (mA per LED set to 0)"));
    else if (gate_.armed()) l.add(F("allowed"));
    else {
      String t = String(F("off (")) + oal::text(gate_.cause());
      t += gate_.ready() ? F("): hold the button for 2 seconds, then release") : F("): wait");
      l.add(t);
    }
    if (last_) u.createNestedArray(F("Last recorded fault")).add(oal::text((oal::Cause)last_));
    addReading(u, F("Strip probe"), strip_, F(" °C"));
    addReading(u, F("Board probe"), board_, F(" °C"));
    addReading(u, F("Strip current"), current_, F(" A"));
  }

 private:
  static void addReading(JsonObject &u, const __FlashStringHelper *name, float v, const __FlashStringHelper *unit) {
    JsonArray a = u.createNestedArray(name);
    if (isnan(v)) { a.add(F("implausible")); return; }
    a.add(roundf(v * 10) / 10);
    a.add(unit);
  }

  // True if ALL safety pins already belonged to us, and the button to WLED. If another setting takes even one of them, even briefly: no strip.
  // An LED output set on GPIO6 would imitate a press; an output on GPIO18 would hide a fault.
  bool claimPins() {
    if (rlyPin == LED_EN) { PinManager::deallocatePin(LED_EN, PinOwner::Relay); rlyPin = -1; }
    bool all = PinManager::isPinAllocated(BUTTON, PinOwner::Button);
    for (uint8_t p : {LED_EN, BOARD_PROBE, STRIP_PROBE, LED_IMON, VIN_OK, OV, AUX, FLT, THERM_OK}) {
      if (PinManager::isPinAllocated(p, OWNER)) continue;
      all = false;
      if (!PinManager::allocatePin(p, p == LED_EN, OWNER)) continue;
      if (p == LED_EN) digitalWrite(p, LOW);
      if (p == LED_EN || p >= VIN_OK) pinMode(p, p == LED_EN ? OUTPUT : INPUT);
    }
    return all;
  }

  // The status LED does not count in claimPins(): if another setting takes one of its pins, the strip must not be cut and we must not drive that pin.
  static void show(oal::LedColor c) {
    for (uint8_t p : {STATUS_RED, STATUS_GREEN}) {
      if (!PinManager::isPinAllocated(p, OWNER)) {
        if (!PinManager::allocatePin(p, true, OWNER)) continue;
        digitalWrite(p, HIGH);
        pinMode(p, OUTPUT);
      }
      digitalWrite(p, !(c & (p == STATUS_RED ? oal::LED_RED : oal::LED_GREEN)));
    }
  }

  // The WLED limit is an ESTIMATE, not a protection: U101 limits at 3.92 A at least, 4.89 A at most.
  // 0 would disable it, and a setting saved before the limit was lowered must not survive. Called before every frame of the same loop.
  static bool enforceLimit() {
    const uint16_t max = BusManager::ablMilliampsMax();
    if (max == 0 || max > ABL_MILLIAMPS_DEFAULT) { BusManager::setMilliampsMax(ABL_MILLIAMPS_DEFAULT); BusManager::initializeABL(); }
    for (size_t i = 0; i < BusManager::getNumBusses(); i++) {
      const Bus *b = BusManager::getBus(i);
      if (b && b->isDigital() && b->getLEDCurrent() == 0) return false;    // WLED does not count this output
    }
    return true;
  }

  static float millivolts(uint8_t p) {                      // includes the ESP32-S3 eFuse calibration
    uint32_t sum = 0;
    for (uint8_t i = 0; i < 8; i++) sum += analogReadMilliVolts(p);
    return sum / 8.f;
  }
  void readProbes() {
    strip_ = oal::tempStrip(millivolts(STRIP_PROBE) * 1e-3f);
    board_ = oal::tempBoard(millivolts(BOARD_PROBE) * 1e-3f);
    current_ = millivolts(LED_IMON) / 136.5f;                // 182 uA/A x 750 ohm, typical; to be calibrated
  }

  static constexpr PinOwner OWNER = static_cast<PinOwner>(0x7E);    // ours alone: UM_Unspecified is shared between usermods

  oal::Gate gate_;
  nvs_handle_t nvs_ = 0;
  uint8_t last_ = 0;                                        // last known fault, for display only
  bool initialised_ = false, pinsOk_ = false, on_ = false, powered_ = false;
  uint32_t tProbes_ = 0;
  float strip_ = NAN, board_ = NAN, current_ = 0;
};

static OpenALightUsermod open_a_light;
REGISTER_USERMOD(open_a_light);
