// Voyant de façade bicolore : ce que voit l'utilisateur, décrit dans NOTICE-VOYANT.md. Il informe, il n'autorise et ne coupe rien.
// Aucune dépendance Arduino : compilé tel quel dans WLED et dans essais/voyant.cpp.
#pragma once
#include "porte_securite.h"

namespace oal {

enum Couleur : uint8_t { ETEINT = 0, ROUGE = 1, VERT = 2, AMBRE = 3 };   // un bit par puce, ambre (orange) = les deux ; WLED a déjà une macro de ce nom

// `erreur` : broches prises ou limite de courant coupée. `ap` : WLED ouvre son propre réseau pour le réglage. `reseau` : WLED est sur la box.
inline Couleur voyant(const Porte &p, bool erreur, bool ap, bool reseau, uint32_t ms) {
  const bool un = ms % 1000 < 500;
  if (erreur) return ROUGE;
  if (!p.armee()) {
    if (p.relacher(ms)) return VERT;                                      // appui assez long : on peut lâcher
    const Couleur c = estDefaut(p.cause()) ? ROUGE : AMBRE;
    return p.prete() ? (un ? c : ETEINT) : c;                             // clignote : l'appui sera accepté ; fixe : attendre
  }
  if (ap) return un ? VERT : AMBRE;
  return reseau || un ? VERT : ETEINT;
}

}  // namespace oal
