// Pixls (Games and mods > Your games): one switch, "pixls", for Super Paper Mario's Pixls all
// together: in the field, as the partners and in battle. It stands for the three that were Labs of their own
// (spm_pixls, spm_pixl_partners, spm_pixl_party): portLabOn answers each from it (settings_layout.cpp, which also
// carries the old switches over once and keeps $TTYD_SET_<old id> working). Greyed until Super Paper Mario is linked.
#include "port/settings.h"
#include "port/spm.h"

namespace {

int* sOn;

const bool sAdded = [] {
  // (its row: Your games' own, in the full page's card and the Start menu's form, your_games.cpp; no row of its own
  // here, as a row placed by its own Lab would hide itself while off)
  sOn = portSettingsDeclare("pixls", 1, 0, 1); // (on once Super Paper Mario is linked; an off is kept)
  return true;
}();

} // namespace

// gameplus.cpp's portSettingWhyLocked: the row greyed until Super Paper Mario is linked
extern "C" const char* portPixlsWhyLocked(const int* value) {
  if (value != nullptr && value == sOn && !portSpmLinked()) {
    return "Needs your own Super Paper Mario: link it under Your games.";
  }
  return nullptr;
}
