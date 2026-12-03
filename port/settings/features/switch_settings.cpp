// The Switch's own settings (port/include/port/horizon.h, docs/SWITCH.md): the clock profile and each mode's
// resolution. Compiled everywhere, added only on Switch (they land on General > More, as any setting
// settings_layout.cpp doesn't list).
#include "port/settings.h"

namespace {

#if defined(__SWITCH__)
const bool sAdded = [] {
  portSettingsDeclare("switch_clocks", 1, 0, 2);
  static const char* const kClocks[] = {"System", "Fastest (stock)", "Fastest CPU only"};
  portSettingsAddChoice("Graphics", "Console clocks",
                        "How fast the console runs while you play. Fastest: the highest clocks the Switch gives its "
                        "own games (no overclock), docked and in handheld mode. System: homebrew's slower defaults, "
                        "for longer battery life.",
                        0, "switch_clocks", kClocks, 3, "switch clocks cpu gpu speed performance battery overclock");
  static const char* const kRes[] = {"Screen's own", "1x (480p)", "2x (960p)", "3x (1440p)", "4x (1920p)"};
  portSettingsDeclare("switch_res_docked", 2, 0, 4);
  portSettingsAddChoice("Graphics", "Resolution when docked",
                        "The game's resolution on a TV. Higher is sharper and costs more of the console's graphics.",
                        0, "switch_res_docked", kRes, 5, "switch docked tv resolution internal scale");
  portSettingsDeclare("switch_res_handheld", 1, 0, 4);
  portSettingsAddChoice("Graphics", "Resolution in handheld mode",
                        "The game's resolution on the console's own screen.", 0, "switch_res_handheld", kRes, 5,
                        "switch handheld portable resolution internal scale");
  return true;
}();
#endif

} // namespace
