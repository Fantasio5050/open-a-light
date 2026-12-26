// Module WLED de l'Open A-Light Rev-B candidate. Il possède seul GPIO7 (LED_EN, marche de l'eFuse du ruban).
// Toute la décision est dans porte_securite.h ; ce fichier ne fait que lire et écrire les broches.
#include "wled.h"
#include <nvs.h>
#include "voyant.h"

// Une chute plus courte qu'un tour de boucle resterait invisible à la seule lecture des niveaux : ces interruptions la notent.
// Elles ne coupent rien, la coupure est matérielle et mémorisée par U106.
static std::atomic<uint32_t> fronts{0};
static void IRAM_ATTR tombe(void *front) { fronts.fetch_or((uint32_t)(uintptr_t)front); }

class OpenALightUsermod : public Usermod {
 public:
  // Vérifié contre le schéma par hardware/tools/check_values.py
  static constexpr uint8_t SONDE_CARTE = 4, SONDE_RUBAN = 5, BOUTON = 6, LED_EN = 7, LED_IMON = 8, VIN_OK = 9, OV = 10, AUX = 17, FLT = 18, THERM_OK = 21;
  static constexpr uint8_t VOYANT_ROUGE = 11, VOYANT_VERT = 12;   // allumé à 0 : éteint tant que les broches sont libres

  void setup() override {
    turnOnAtBoot = false;                                   // premier démarrage : readFromConfig n'est pas encore appelé
    prendre();
    // Historique pour le diagnostic : il n'autorise jamais rien et n'interdit rien
    if (nvs_open("openalight", NVS_READWRITE, &nvs_) != ESP_OK) nvs_ = 0;
    else if (nvs_get_u8(nvs_, "dernier", &dernier_) != ESP_OK) dernier_ = 0;
    // Le ruban vaut 129 mV à 50 °C : en 11 dB, les +/-50 mV de l'ADC feraient accepter un ruban à 70 °C (calculs/sondes.py)
    analogSetPinAttenuation(SONDE_RUBAN, ADC_0db);          // 0 à 850 mV, +/-5 mV
    analogSetPinAttenuation(LED_IMON, ADC_0db);
    analogSetPinAttenuation(SONDE_CARTE, ADC_2_5db);        // 0 à 1100 mV, +/-6 mV
    lireSondes();
    static const struct { uint8_t broche; uint32_t front; } SURVEILLES[] = {{AUX, oal::F_AUX}, {VIN_OK, oal::F_VIN}, {FLT, oal::F_FLT}, {OV, oal::F_OV}, {THERM_OK, oal::F_THERM}};
    for (const auto &x : SURVEILLES) attachInterruptArg(digitalPinToInterrupt(x.broche), tombe, (void *)(uintptr_t)x.front, FALLING);
    initialise_ = true;
  }

  // Appelé pendant la lecture de la configuration, avant l'ouverture des sorties de WLED.
  bool readFromConfig(JsonObject &) override {
    turnOnAtBoot = false;                                   // démarrage éteint, quel que soit le réglage enregistré
    prendre();
    return true;
  }

  void loop() override {
    if (!initialise_) return;
    const uint32_t ms = millis();
    if (ms - tSondes_ >= 50) { tSondes_ = ms; lireSondes(); }

    oal::Entrees e;
    e.ms = ms;
    broches_ = prendre();
    e.reglage = broches_ && limiter();
    e.fronts = fronts.exchange(0);                          // avant les niveaux : une chute entre les deux est vue deux fois plutôt qu'aucune
    e.therm = digitalRead(THERM_OK);
    e.flt = digitalRead(FLT);
    e.ov = digitalRead(OV);
    e.vin = digitalRead(VIN_OK);
    e.aux = digitalRead(AUX);
    e.bouton = !digitalRead(BOUTON);                        // 0 = enfoncé, à travers R306
    e.ruban = ruban_;
    e.carte = carte_;
    e.veut = !offMode;

    const bool avant = porte_.armee();
    const bool marche = porte_.maj(e);
    digitalWrite(LED_EN, marche);
    // Le front de GPIO7 arme U106. Un défaut arrivé pendant le calcul serait effacé par ce front : on le relit après l'écriture
    if (marche && !marche_ && (fronts.load() & oal::F_GRAVES)) digitalWrite(LED_EN, LOW);

    if (porte_.armee() && !avant && !bri) { toggleOnOff(); stateUpdated(CALL_MODE_BUTTON); }    // l'appui qui autorise allume aussi WLED
    if (marche && e.aux && !alimente_) strip.trigger();     // le ruban vient d'être alimenté : renvoyer l'image
    marche_ = marche;
    alimente_ = marche && e.aux;
    montrer(oal::voyant(porte_, !e.reglage, apActive, WLED_CONNECTED, ms));
    const uint8_t c = (uint8_t)porte_.cause();
    if (oal::estDefaut(porte_.cause()) && c != dernier_) {  // GPIO7 est déjà à 0 : l'écriture peut bloquer quelques dizaines de ms
      dernier_ = c;
      if (nvs_ && nvs_set_u8(nvs_, "dernier", c) == ESP_OK) nvs_commit(nvs_);
    }
  }

  // Verrouillé : le bouton sert à autoriser, WLED ne le voit pas. L'autorisation vient au relâchement : WLED n'a rien à rejouer.
  bool handleButton(uint8_t b) override {
    return b < buttons.size() && buttons[b].pin == BOUTON && !porte_.armee();
  }

  void addToJsonInfo(JsonObject &root) override {
    JsonObject u = root["u"];
    if (u.isNull()) u = root.createNestedObject("u");
    JsonArray l = u.createNestedArray(F("Ruban"));
    if (!broches_) l.add(F("ERREUR : une broche de la carte (GPIO4 à 10, 17, 18, 21) est prise par un autre réglage"));
    else if (!limiter()) l.add(F("ERREUR : limite de courant coupée dans les réglages des LED (mA par LED à 0)"));
    else if (porte_.armee()) l.add(F("autorisé"));
    else {
      String t = String(F("coupé (")) + oal::texte(porte_.cause());
      t += porte_.prete() ? F(") : tenir le bouton 2 secondes, puis relâcher") : F(") : attendre");
      l.add(t);
    }
    if (dernier_) u.createNestedArray(F("Dernier défaut enregistré")).add(oal::texte((oal::Cause)dernier_));
    mesure(u, F("Sonde du ruban"), ruban_, F(" °C"));
    mesure(u, F("Sonde de la carte"), carte_, F(" °C"));
    mesure(u, F("Courant du ruban"), courant_, F(" A"));
  }

 private:
  static void mesure(JsonObject &u, const __FlashStringHelper *nom, float v, const __FlashStringHelper *unite) {
    JsonArray a = u.createNestedArray(nom);
    if (isnan(v)) { a.add(F("invraisemblable")); return; }
    a.add(roundf(v * 10) / 10);
    a.add(unite);
  }

  // Vrai si TOUTES les broches de sécurité étaient déjà à nous, et le bouton à WLED. Une seule prise par un autre réglage, même un instant : pas de ruban.
  // Une sortie LED réglée sur GPIO6 imiterait un appui ; une sortie sur GPIO18 masquerait un défaut.
  bool prendre() {
    if (rlyPin == LED_EN) { PinManager::deallocatePin(LED_EN, PinOwner::Relay); rlyPin = -1; }
    bool tout = PinManager::isPinAllocated(BOUTON, PinOwner::Button);
    for (uint8_t p : {LED_EN, SONDE_CARTE, SONDE_RUBAN, LED_IMON, VIN_OK, OV, AUX, FLT, THERM_OK}) {
      if (PinManager::isPinAllocated(p, MOI)) continue;
      tout = false;
      if (!PinManager::allocatePin(p, p == LED_EN, MOI)) continue;
      if (p == LED_EN) digitalWrite(p, LOW);
      if (p == LED_EN || p >= VIN_OK) pinMode(p, p == LED_EN ? OUTPUT : INPUT);
    }
    return tout;
  }

  // Le voyant ne compte pas dans prendre() : une de ses broches prise par un autre réglage ne doit ni couper le ruban, ni être pilotée par nous.
  static void montrer(oal::Couleur c) {
    for (uint8_t p : {VOYANT_ROUGE, VOYANT_VERT}) {
      if (!PinManager::isPinAllocated(p, MOI)) {
        if (!PinManager::allocatePin(p, true, MOI)) continue;
        digitalWrite(p, HIGH);
        pinMode(p, OUTPUT);
      }
      digitalWrite(p, !(c & (p == VOYANT_ROUGE ? oal::ROUGE : oal::VERT)));
    }
  }

  // La limite de WLED est une ESTIMATION, pas une protection : U101 limite à 3,92 A au moins, 4,89 A au plus.
  // 0 la désactiverait ; un réglage enregistré avant une baisse ne doit pas survivre. Appelé avant chaque image de la même boucle.
  static bool limiter() {
    const uint16_t max = BusManager::ablMilliampsMax();
    if (max == 0 || max > ABL_MILLIAMPS_DEFAULT) { BusManager::setMilliampsMax(ABL_MILLIAMPS_DEFAULT); BusManager::initializeABL(); }
    for (size_t i = 0; i < BusManager::getNumBusses(); i++) {
      const Bus *b = BusManager::getBus(i);
      if (b && b->isDigital() && b->getLEDCurrent() == 0) return false;    // WLED ne compte pas cette sortie
    }
    return true;
  }

  static float millivolts(uint8_t p) {                      // étalonnage eFuse de l'ESP32-S3 compris
    uint32_t somme = 0;
    for (uint8_t i = 0; i < 8; i++) somme += analogReadMilliVolts(p);
    return somme / 8.f;
  }
  void lireSondes() {
    ruban_ = oal::tempRuban(millivolts(SONDE_RUBAN) * 1e-3f);
    carte_ = oal::tempCarte(millivolts(SONDE_CARTE) * 1e-3f);
    courant_ = millivolts(LED_IMON) / 136.5f;                // 182 uA/A x 750 ohm, typique ; à étalonner
  }

  static constexpr PinOwner MOI = static_cast<PinOwner>(0x7E);      // à nous seuls : UM_Unspecified est partagé entre modules

  oal::Porte porte_;
  nvs_handle_t nvs_ = 0;
  uint8_t dernier_ = 0;                                     // dernier défaut connu, pour l'affichage seul
  bool initialise_ = false, broches_ = false, marche_ = false, alimente_ = false;
  uint32_t tSondes_ = 0;
  float ruban_ = NAN, carte_ = NAN, courant_ = 0;
};

static OpenALightUsermod open_a_light;
REGISTER_USERMOD(open_a_light);
