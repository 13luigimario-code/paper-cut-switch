// port/archipelago/ap_native_session.h. Written from Archipelago's network
// protocol documentation and the decomp; nothing here comes from the TTYD AP
// mod (GPL), whose part this is when it's installed.
#include "ap_native_session.h"

#include "port/ap_native.h"
#include "port/tr.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <random>

extern "C" void portSaveStateNotice(const char* text); // a notice over the picture (savestate_aurora.c)

namespace port_ap_native {

namespace {

// DeathLink
bool sDeathPending;          // one came in, not shown yet
bool sDeathFromServer;       // the Game Over up now is one we were sent
bool sWasGameOver;
int sDeathWait;              // frames since Mario's HP went to 0 for one (game frames, not the clock:
                             // a slow machine's Game Over comes as many frames later as a fast one's)
// giving
uint32_t sFullAt = UINT32_MAX; // the item that had no room (said once)
int sGiveWait;                 // game frames before the next item (frames, not the clock, as sDeathWait)
// reconnecting
Uint64 sReconnectAt;
int sReconnectTries;

} // namespace

void notice(const std::string& text) {
  SDL_Log("archipelago: %s", text.c_str());
  portSaveStateNotice(text.c_str());
}

void giveItems(port_ap::Client& client, const std::vector<port_ap::NetworkItem>& items, uint32_t& index,
               const Lookups& lookups) {
  if (sGiveWait > 0) {
    sGiveWait--;
  }
  if (index >= items.size() || sGiveWait > 0 || !portApNativeCanGive()) {
    return;
  }
  // this slot's own finds the game gave already: passed over, as many as there are
  while (index < items.size() && items[index].player == client.slot() && items[index].location > 0 &&
         lookups.givenInGame(items[index].location)) {
    index++;
  }
  if (index >= items.size()) {
    return;
  }
  const port_ap::NetworkItem& item = items[index];
  const std::string name = client.itemName(item.item, client.slot());
  const int rom = lookups.romOf(item.item);
  if (rom <= 0) { // (not an item this game knows: the apworld is newer than the build's table)
    SDL_Log("archipelago: item %lld isn't one this build knows; passed over", (long long)item.item);
    index++;
    return;
  }
  if (!portApNativeGive(rom)) {
    if (sFullAt != index) {
      sFullAt = index;
      notice(portTrf("No room for %s: it comes once there's room.", name.c_str()));
    }
    sGiveWait = 120; // (2 s at 60 Hz)
    return;
  }
  sFullAt = UINT32_MAX;
  index++;
  sGiveWait = 42; // (0.7 s at 60 Hz: one notice at a time, readable)
  if (item.player != client.slot()) {
    notice(portTrf("Received %s from %s.", name.c_str(), client.playerName(item.player).c_str()));
  } else {
    notice(portTrf("Received %s.", name.c_str()));
  }
  SDL_Log("archipelago: gave item %lld (game item 0x%X), %u of %u", (long long)item.item, rom, index,
          unsigned(items.size()));
}

void deathLinkIn(const std::string& source, const std::string& cause) {
  SDL_Log("archipelago: DeathLink from %s: %s", source.c_str(), cause.c_str());
  sDeathPending = true;
}

void deathLinkFrame(port_ap::Client& client, bool enabled, bool canDie) {
  const bool over = portApNativeGameOver() != 0;
  if (over && !sWasGameOver) {
    if (sDeathFromServer) {
      sDeathFromServer = false; // (ours to take, not to send back)
      SDL_Log("archipelago: DeathLink taken: Game Over");
    } else if (enabled && canDie) {
      client.sendDeathLink(client.playerName(client.slot()) + " ran out of HP.");
      SDL_Log("archipelago: DeathLink sent");
    }
  }
  sWasGameOver = over;
  if (sDeathFromServer && !over && ++sDeathWait > 600) { // (10 s at 60 Hz)
    sDeathFromServer = false; // (the Game Over didn't come: a later one of Mario's own is sent again)
  }
  if (sDeathPending && !enabled) {
    sDeathPending = false;
  }
  if (sDeathPending && canDie && !over && portApNativeKill()) {
    sDeathPending = false;
    sDeathFromServer = true;
    sDeathWait = 0;
    SDL_Log("archipelago: DeathLink in: Mario's HP to 0");
    notice(portTr("DeathLink: another player fell, and so do you."));
  }
}

bool reconnectDue(const port_ap::Client& client) {
  if (client.status() != port_ap::Status::Failed || client.refused()) {
    return false;
  }
  const Uint64 now = SDL_GetTicks();
  if (sReconnectAt == 0) {
    static const int kWaits[] = {5, 10, 20};
    const int wait = sReconnectTries < 3 ? kWaits[sReconnectTries] : 60;
    sReconnectAt = now + Uint64(wait) * 1000;
    SDL_Log("archipelago: connecting again in %d s", wait);
    return false;
  }
  if (now < sReconnectAt) {
    return false;
  }
  sReconnectAt = 0;
  sReconnectTries++;
  return true;
}

void reconnectReset() {
  sReconnectAt = 0;
  sReconnectTries = 0;
}

std::string uuid(const std::string& userPath) {
  const std::string path = userPath + "/archipelago_uuid.txt";
  size_t size = 0;
  if (void* data = SDL_LoadFile(path.c_str(), &size)) {
    std::string id(static_cast<const char*>(data), size);
    SDL_free(data);
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r' || id.back() == ' ')) id.pop_back();
    if (id.size() == 32) return id;
  }
  std::random_device rd;
  std::string id;
  for (int i = 0; i < 32; i++) id += "0123456789abcdef"[rd() & 15];
  if (SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "wb")) {
    SDL_WriteIO(io, id.data(), id.size());
    SDL_CloseIO(io);
  }
  return id;
}

} // namespace port_ap_native
