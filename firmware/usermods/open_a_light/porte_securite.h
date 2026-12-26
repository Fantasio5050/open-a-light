// Porte de sécurité du ruban : seule autorité sur GPIO7 (LED_EN).
// Aucune dépendance Arduino : ce fichier est compilé tel quel dans WLED et dans les essais (essais/).
// Politique B-c7, profil manuel de laboratoire : aucune autorisation n'est jamais gardée. Démarrage, RESET, perte du 5 V ou anomalie :
// GPIO7 reste à 0 jusqu'à une période saine, puis un appui complet sur le bouton (relâché, enfoncé 1 à 3 s, relâché).
#pragma once
#include <atomic>
#include <math.h>
#include <stdint.h>

namespace oal {

// Valeurs du schéma candidat. À modifier ici ET dans hardware/tools/parts.py (check_values.py compare les deux).
constexpr float VREF = 3.3f, R401 = 33e3f, R413 = 330e3f, R420 = 220e3f, R403 = 10e3f, R414 = 100e3f, R415 = 68e3f;

constexpr uint32_t T_SAIN = 3000;     // durée sans aucun défaut avant d'écouter le bouton (superviseur U302 : 280 ms au plus)
constexpr uint32_t T_REBOND = 50;     // bouton stable
constexpr uint32_t T_APPUI_MIN = 1000;  // plus court : peut-être un faux contact du fil, jamais un appui
constexpr uint32_t T_APPUI_MAX = 3000;  // plus long : pas un appui (WLED garde 10 s pour l'effacement des réglages)
constexpr uint32_t T_AVEUGLE = 200;   // boucle de WLED bloquée plus longtemps : ce temps n'a pas été surveillé, l'attente et l'appui recommencent
constexpr uint32_t T_AUX = 250;       // allumage : 19 ms typ., 56 ms au pire calculé (calculs/verrou.py : DVDT à 0,81 uA, C105 à +10 %)
constexpr uint32_t T_SONDE = 500;     // mesure invraisemblable ou trop chaude tolérée pendant ce temps
constexpr float RUBAN_REARME = 50, CARTE_REARME = 65;   // °C, 15 °C sous les coupures matérielles (65 et 80 °C)
constexpr float RUBAN_MAX = 75, CARTE_MAX = 90;         // °C lus, ruban allumé : secours si les comparateurs de U401 n'ont pas coupé

enum class Cause : uint8_t { AUCUNE, DEMARRAGE, REGLAGE, ENTREE, THERMIQUE, EFUSE, SURTENSION, RUBAN, SONDE };
inline bool estDefaut(Cause c) { return c >= Cause::THERMIQUE; }

inline const char *texte(Cause c) {
  switch (c) {
    case Cause::AUCUNE: return "aucune";
    case Cause::DEMARRAGE: return "démarrage";
    case Cause::REGLAGE: return "réglage de WLED incompatible avec la carte";
    case Cause::ENTREE: return "5 V d'entrée absent ou trop bas";
    case Cause::THERMIQUE: return "surchauffe, ou sonde de la carte absente";
    case Cause::EFUSE: return "surcharge";
    case Cause::SURTENSION: return "5 V d'entrée trop haut";
    case Cause::RUBAN: return "5 V du ruban tombé : court-circuit, ou creux du 5 V";
    case Cause::SONDE: return "sonde du ruban absente ou invraisemblable";
  }
  return "inconnue";
}

// Fronts descendants notés par les interruptions. Un seul mot : lire et effacer se fait en une opération, donc rien ne se perd entre les deux.
enum Front : uint32_t { F_AUX = 1, F_VIN = 2, F_FLT = 4, F_OV = 8, F_THERM = 16, F_GRAVES = F_VIN | F_FLT | F_OV | F_THERM };

// Résistance de CTN 10k B3950 vers °C ; NAN hors de -10 à 100 °C (sonde ouverte, en court-circuit ou absente).
inline float celsius(float r) {
  if (!(r > 0)) return NAN;
  float t = 1.f / (1.f / 298.15f + logf(r / 10e3f) / 3950.f) - 273.15f;
  return t >= -10 && t <= 100 ? t : NAN;
}
// `charge` : résistance que le pont de mesure ajoute en parallèle de la CTN.
inline float resistance(float v, float tirage, float charge) {
  if (!(v > 0.02f && v < VREF)) return NAN;
  float g = (VREF - v) / (v * tirage) - 1.f / charge;
  return g > 0 ? 1.f / g : NAN;
}
inline float tempRuban(float volts) { return celsius(resistance(volts * (R413 + R420) / R420, R401, R413 + R420)); }
inline float tempCarte(float volts) { return celsius(resistance(volts * (R414 + R415) / R415, R403, R414 + R415)); }

struct Entrees {
  uint32_t ms;                       // horloge du microcontrôleur
  uint32_t fronts;                   // Front : chutes depuis l'appel précédent, prises AVANT les niveaux ci-dessous
  bool therm, flt, aux, vin, ov;     // niveaux de GPIO21, 18, 17, 9 et 10 : à 1 quand tout va bien (aux : ruban allumé)
  bool bouton;                       // vrai = enfoncé
  float ruban, carte;                // °C, NAN si invraisemblable
  bool reglage;                      // toutes les broches de sécurité appartiennent au module et WLED limite le courant
  bool veut;                         // WLED veut allumer (réseau, Hyperion, préréglage, bouton...) : jamais suffisant
};

class Porte {
 public:
  // Rend le niveau à appliquer sur GPIO7.
  bool maj(const Entrees &e) {
    if (!vu_) { vu_ = true; tMauvais_ = tBtn_ = tSonde_ = tAux_ = tour_ = e.ms; brut_ = btn_ = e.bouton; }
    const bool sondes = !isnan(e.ruban) && !isnan(e.carte), brulant = e.ruban >= RUBAN_MAX || e.carte >= CARTE_MAX;
    if (sondes && !brulant) tSonde_ = e.ms;
    if (e.bouton != brut_) { brut_ = e.bouton; tBtn_ = e.ms; }
    if (e.ms - tBtn_ >= T_REBOND) btn_ = brut_;

    Cause c = Cause::AUCUNE;
    if (!e.flt || e.fronts & F_FLT) c = Cause::EFUSE;
    else if (!e.ov || e.fronts & F_OV) c = Cause::SURTENSION;
    else if (!e.therm || e.fronts & F_THERM) c = isnan(e.ruban) ? Cause::SONDE : Cause::THERMIQUE;    // le même fil coupe aussi sur sonde absente
    else if (!e.vin) c = Cause::ENTREE;
    else if (e.fronts & F_VIN) c = Cause::RUBAN;                             // déjà revenu : c'est la voie 4 de U104, ou un creux très court
    else if (!e.reglage) c = Cause::REGLAGE;
    else if (e.ms - tSonde_ > T_SONDE) c = brulant ? Cause::THERMIQUE : Cause::SONDE;
    else if (sortie_) {                                                      // AUXOFF monte à la fin de l'allumage et ne doit plus retomber
      if (e.aux) auxVu_ = true;
      if (auxVu_ ? !e.aux || e.fronts & F_AUX : e.ms - tAux_ > T_AUX) c = Cause::RUBAN;
    }

    if (c != Cause::AUCUNE) { armee_ = false; cause_ = c; tMauvais_ = e.ms; }
    if (!armee_ && !(sondes && e.ruban < RUBAN_REARME && e.carte < CARTE_REARME && e.ms - tour_ <= T_AVEUGLE)) tMauvais_ = e.ms;
    tour_ = e.ms;

    // Appui complet, commencé et fini après la période saine : ni bouton tenu, ni fil du bouton à la masse, ni appui oublié
    pret_ = !armee_ && e.ms - tMauvais_ >= T_SAIN;
    if (!pret_) etape_ = 0;
    else if (etape_ == 0) { if (!btn_ && !brut_) etape_ = 1; }
    else if (etape_ == 1) { if (btn_) { etape_ = 2; tAppui_ = e.ms; } }
    else if (!btn_) {
      etape_ = 0;
      if (e.ms - tAppui_ <= T_APPUI_MAX && e.ms - tAppui_ >= T_APPUI_MIN) { armee_ = true; pret_ = false; cause_ = Cause::AUCUNE; }
    }

    const bool sortie = armee_ && e.veut;
    if (sortie && !sortie_) { tAux_ = e.ms; auxVu_ = false; }
    return sortie_ = sortie;
  }
  bool armee() const { return armee_; }
  bool prete() const { return pret_; }                         // l'appui sera accepté
  Cause cause() const { return cause_; }
  bool relacher(uint32_t ms) const { return etape_ == 2 && btn_ && ms - tAppui_ >= T_APPUI_MIN && ms - tAppui_ <= T_APPUI_MAX; }   // pour le voyant seul

 private:
  bool vu_ = false, armee_ = false, pret_ = false, sortie_ = false, btn_ = false, brut_ = false, auxVu_ = false;
  uint8_t etape_ = 0;
  uint32_t tMauvais_ = 0, tBtn_ = 0, tSonde_ = 0, tAux_ = 0, tAppui_ = 0, tour_ = 0;
  Cause cause_ = Cause::DEMARRAGE;
};

}  // namespace oal
