// Flip to 3D (port/include/port/flip3d.h; Experimental, the TAG "flip_3d"): its switch, flip_3d (on by default;
// its rows are Your games' own, under Pixls: your_games.cpp), and the Flip button's presses: the mouse's left
// click and a finger's tap on it (it stands over the field with no menu up, where a click is the field's and a tap
// the touch controls'), handed over at the window point as pou_pointer.cpp does.
#include "port/flip3d.h"
#include "port/settings.h"
#include <SDL3/SDL.h>
#include <imgui.h>

extern "C" int portSettingsOwnsPoint(float x, float y); // settings_ui.cpp

namespace {

int event(const void* sdlEvent) {
  const SDL_Event* e = static_cast<const SDL_Event*>(sdlEvent);
  float x = 0.f, y = 0.f;
  if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
    // (a touch's mouse is the finger's below)
    if (e->button.button != SDL_BUTTON_LEFT || e->button.which == SDL_TOUCH_MOUSEID ||
        (ImGui::GetCurrentContext() != nullptr && ImGui::GetIO().WantCaptureMouse)) {
      return 0;
    }
    x = e->button.x;
    y = e->button.y;
  } else if (e->type == SDL_EVENT_FINGER_DOWN) {
    SDL_Window* w = SDL_GetWindowFromID(e->tfinger.windowID);
    int ww = 0, wh = 0;
    if (w == nullptr || !SDL_GetWindowSize(w, &ww, &wh)) {
      return 0;
    }
    x = e->tfinger.x * static_cast<float>(ww);
    y = e->tfinger.y * static_cast<float>(wh);
  } else {
    return 0;
  }
  if (portSettingsOwnsPoint(x, y)) {
    return 0; // (the settings page's)
  }
  return portFlip3dPointerDown(x, y);
}

const bool sAdded = [] {
  portSettingsDeclare("flip_3d", 1, 0, 1);
  portSettingsAddOverlay(nullptr, event);
  return true;
}();

} // namespace
