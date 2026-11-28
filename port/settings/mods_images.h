// Mods that come as a whole disc: a patch for the player's disc image (xdelta/VCDIFF, BPS, IPS, PPF: TTYD+ and
// the like) or a modded plain disc image the player made or has. Either way only the files it changes are kept,
// as a disc-file mod's overlay/ (port/settings/features/mods_images.cpp); the patched or modded image itself is
// never kept, and nothing is downloaded: the player's own patch, image and disc are read where they are.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace modimg {

// A plain GameCube image of the game (.iso/.gcm: the GameCube mark and a G8M ID) at path: its ID (6 characters)
// and size; false for anything else (a compressed image's bytes aren't the disc's).
bool plainGameImage(const std::string& path, std::string* id, uint64_t* size);

// A compressed or Wii-style disc image by its name (.rvz, .wia, .ciso, .gcz, .wbfs, .nfs, .tgc).
bool compressedImageName(const std::string& name);

// A patch file by its first bytes (VCDIFF, BPS, IPS, PPF); its PORT_PATCH_* format in *format.
bool patchFile(const std::string& path, int* format);

// The player's plain disc images of the game (last_disc.txt, then library.txt; TTYD_MOD_DISC in tests).
struct Disc {
  std::string path, id;
  uint64_t size = 0;
};
std::vector<Disc> playerDiscs(const std::string& userDir);

// What was kept: the files it changes, written to <out>/overlay/<disc path>.
struct Overlay {
  bool ok = false;
  std::string why;      // not ok: why (English, through portTr)
  std::string gameId;   // the disc it's for (G8ME01...)
  std::string disc;     // the player's disc image it was compared with
  int files = 0;        // files kept
  int code = 0;         // code files it changed (.rel, .dol, .map): not kept, Paper Cut doesn't run them
  int removed = 0;      // files it removes (they stay as the disc has them)
  unsigned system = 0;  // PORT_DISC_* outside the file system it changed
  uint64_t bytes = 0;
};

// done/total in bytes of the step running (the patch applied, the image compared)
using Progress = std::function<void(uint64_t done, uint64_t total)>;

// A patch applied to each of the player's discs in turn into a temporary image in temp/ (deleted again), the
// files it changes kept.
Overlay fromPatch(const std::string& patch, const std::string& userDir, const std::string& temp,
                  const std::string& out, const Progress& progress);

// A modded plain image compared with the player's disc of the same release.
Overlay fromImage(const std::string& image, const std::string& userDir, const std::string& out,
                  const Progress& progress);

} // namespace modimg
