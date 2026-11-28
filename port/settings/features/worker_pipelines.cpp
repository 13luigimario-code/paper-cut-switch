// Custom draws' pipelines built on the main thread (port/include/port/worker_pipelines.h)

#include "port/worker_pipelines.h"

#include <SDL3/SDL_log.h>

#include <string>
#include <utility>
#include <vector>

namespace wpipe {
namespace {

std::mutex& registryMutex() {
  static std::mutex m;
  return m;
}

std::vector<Cache*>& registry() {
  static std::vector<Cache*> r;
  return r;
}

uint64_t keyOf(uint64_t layoutKey, int variant) {
  return layoutKey ^ (static_cast<uint64_t>(static_cast<uint32_t>(variant)) * 0x9E3779B97F4A7C15ull);
}

// one error scope's answer for a pipeline just built
struct ScopeWait {
  Cache* cache;
  uint64_t key;
};

void popInto(const wgpu::Device& dev, Cache* cache, uint64_t key) {
  dev.PopErrorScope(
      wgpu::CallbackMode::AllowSpontaneous,
      [](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message, ScopeWait* w) {
        if (status == wgpu::PopErrorScopeStatus::Success && type != wgpu::ErrorType::NoError) {
          std::string why(message.data != nullptr ? message.data : "",
                          message.data == nullptr || message.length == WGPU_STRLEN ? 0 : message.length);
          why = why.substr(0, why.find('\n')); // (the first line: Dawn's own, then its long context)
          w->cache->refuse(w->key, why.c_str());
        }
        delete w;
      },
      new ScopeWait{cache, key});
}

} // namespace

Cache::Cache(const char* name, Build build) : mName(name), mBuild(build) {
  std::lock_guard lock{registryMutex()};
  registry().push_back(this);
}

wgpu::RenderPipeline Cache::get(const aurora::gfx::DrawContext& ctx, int variant) {
  const uint64_t key = keyOf(ctx.layout.key, variant);
  std::lock_guard lock{mMutex};
  const auto it = mEntries.find(key);
  if (it == mEntries.end()) {
    Entry e;
    e.variant = variant;
    e.layout = ctx.layout;
    mEntries.emplace(key, std::move(e));
    return {};
  }
  return it->second.state == State::Ready ? it->second.pipeline : wgpu::RenderPipeline{};
}

void Cache::refuse(uint64_t key, const char* why) {
  std::lock_guard lock{mMutex};
  const auto it = mEntries.find(key);
  if (it == mEntries.end() || it->second.state == State::Refused) {
    return;
  }
  it->second.state = State::Refused;
  it->second.pipeline = nullptr;
  if (!mRefused) {
    SDL_Log("[pipelines] %s: the device refused a pipeline, that draw is off: %s", mName, why);
  }
  mRefused = true;
}

bool Cache::refused() const {
  std::lock_guard lock{mMutex};
  return mRefused;
}

void Cache::pump(const wgpu::Device& dev) {
  std::vector<std::pair<uint64_t, Entry>> todo;
  {
    std::lock_guard lock{mMutex};
    for (const auto& [key, e] : mEntries) {
      if (e.state == State::Queued && !e.pipeline) {
        todo.emplace_back(key, e);
      }
    }
  }
  for (auto& [key, e] : todo) {
    // (three scopes: a validation error, running out of memory, or the driver failing the compile)
    dev.PushErrorScope(wgpu::ErrorFilter::Internal);
    dev.PushErrorScope(wgpu::ErrorFilter::OutOfMemory);
    dev.PushErrorScope(wgpu::ErrorFilter::Validation);
    wgpu::RenderPipeline p = mBuild(dev, e.layout, e.variant);
    {
      std::lock_guard lock{mMutex};
      const auto it = mEntries.find(key);
      if (it != mEntries.end() && it->second.state == State::Queued) {
        if (p) {
          it->second.pipeline = p;
          it->second.state = State::Ready;
        } else {
          it->second.state = State::Refused;
          if (!mRefused) {
            SDL_Log("[pipelines] %s: no pipeline made, that draw is off", mName);
          }
          mRefused = true;
        }
      }
    }
    popInto(dev, this, key);
    popInto(dev, this, key);
    popInto(dev, this, key);
  }
}

} // namespace wpipe

extern "C" void portWorkerPipelinesPump(void) {
  std::vector<wpipe::Cache*> caches;
  {
    std::lock_guard lock{wpipe::registryMutex()};
    caches = wpipe::registry();
  }
  wgpu::Device dev;
  for (wpipe::Cache* c : caches) {
    if (!dev) {
      dev = aurora::gfx::device();
      if (!dev) {
        return;
      }
    }
    c->pump(dev);
  }
}
