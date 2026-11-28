#pragma once

/* Pipelines for custom draws (aurora/gfx.hpp register_draw_type), built on the main thread, never on the render
 * worker. A draw callback runs on the render worker and knows its pass's layout only there; creating a pipeline
 * from it put a whole shader compile inside the worker's replay, and on a busy room load (hundreds of texture
 * uploads in the same frame) Dawn threw from inside CreateRenderPipeline and the game aborted (the sun shadow's
 * receivers, remake_sunshadow.cpp, music review rows g1c). Now the worker only looks a pipeline up; a layout it
 * hasn't seen is queued, its draw skipped, and the main thread builds it at the end of the frame, inside error
 * scopes for validation, out-of-memory and internal errors: a refused pipeline turns that draw off (logged once)
 * instead of the game. */

#ifdef __cplusplus
#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace wpipe {

// (main thread) builds the pipeline for one layout and variant; device objects it shares with the draw (shader
// modules, bind group layouts, buffers) are made here too, before the pipeline, so the draw sees them once the
// pipeline is ready
using Build = wgpu::RenderPipeline (*)(const wgpu::Device& dev, const aurora::gfx::RenderTargetLayout& layout,
                                       int variant);

class Cache {
public:
  Cache(const char* name, Build build);
  Cache(const Cache&) = delete;
  Cache& operator=(const Cache&) = delete;

  // (render worker) the pipeline for this pass's layout, or null: a layout not seen yet is built on the main
  // thread at the end of the frame (draw nothing until then); a refused one stays null
  wgpu::RenderPipeline get(const aurora::gfx::DrawContext& ctx, int variant = 0);

  // (main thread) build what the worker asked for
  void pump(const wgpu::Device& dev);
  // a pipeline of this cache was refused (that draw is off for the run)
  bool refused() const;

  enum class State : uint8_t { Queued, Ready, Refused };
  struct Entry {
    State state = State::Queued;
    int variant = 0;
    aurora::gfx::RenderTargetLayout layout;
    wgpu::RenderPipeline pipeline;
  };
  void refuse(uint64_t key, const char* why);

private:
  const char* mName;
  Build mBuild;
  mutable std::mutex mMutex;
  std::unordered_map<uint64_t, Entry> mEntries;
  bool mRefused = false;
};

} // namespace wpipe

extern "C" {
#endif

/* (main thread, once a frame, before aurora_end_frame) every cache's queued pipelines built */
void portWorkerPipelinesPump(void);

#ifdef __cplusplus
}
#endif
