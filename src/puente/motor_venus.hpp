#pragma once
// Motor 3D real de reverseGPU: Venus (virglrenderer) sobre el Vulkan del anfitrión.
// En el teléfono el Vulkan es Turnip sobre el Adreno 730; en el banco de pruebas, lavapipe.
#include "puente/reverse_gpu.hpp"

#ifndef VIRGL_RENDERER_UNSTABLE_APIS
#define VIRGL_RENDERER_UNSTABLE_APIS 1
#endif
extern "C" {
#include <virglrenderer.h>
}

#include <map>
#include <mutex>
#include <sys/uio.h>

namespace reverse_windows::puente {

class MotorVenus final : public Motor3D {
 public:
  MotorVenus() {
    callbacks_.version = 3;
    callbacks_.write_fence = [](void*, uint32_t) {};
    callbacks_.write_context_fence = [](void* cookie, uint32_t ctx, uint32_t ring, uint64_t id) {
      static_cast<MotorVenus*>(cookie)->signaled(ctx, ring, id);
    };
    const int flags = VIRGL_RENDERER_VENUS | VIRGL_RENDERER_NO_VIRGL | VIRGL_RENDERER_RENDER_SERVER;
    ready_ = virgl_renderer_init(this, flags, &callbacks_) == 0;
  }
  ~MotorVenus() override { if (ready_) virgl_renderer_cleanup(this); }
  bool ready() const noexcept { return ready_; }

  std::vector<Capset> capsets() override {
    if (!ready_) return {};
    std::uint32_t version = 0, size = 0;
    virgl_renderer_get_cap_set(vgpu::CAPSET_VENUS, &version, &size);
    if (!size) return {};
    return {{vgpu::CAPSET_VENUS, version, size}};
  }
  std::vector<std::uint8_t> capset(std::uint32_t id, std::uint32_t version) override {
    std::uint32_t max_version = 0, size = 0;
    virgl_renderer_get_cap_set(id, &max_version, &size);
    std::vector<std::uint8_t> out(size);
    if (size) virgl_renderer_fill_caps(id, version, out.data());
    return out;
  }
  bool create_context(std::uint32_t ctx, std::uint32_t capset, const std::string& name) override {
    return ready_ && virgl_renderer_context_create_with_flags(ctx, capset & vgpu::CONTEXT_INIT_CAPSET_MASK,
                                                               std::uint32_t(name.size()), name.c_str()) == 0;
  }
  void destroy_context(std::uint32_t ctx) override { virgl_renderer_context_destroy(ctx); }
  bool submit(std::uint32_t ctx, const std::uint8_t* commands, std::size_t bytes) override {
    if (bytes % 4) return false;
    std::vector<std::uint32_t> words(bytes / 4);
    if (bytes) std::memcpy(words.data(), commands, bytes);
    const bool ok = virgl_renderer_submit_cmd(words.data(), int(ctx), int(words.size())) == 0;
    virgl_renderer_context_poll(ctx);
    return ok;
  }
  bool create_blob(std::uint32_t ctx, std::uint32_t resource, std::uint32_t mem, std::uint32_t flags,
                   std::uint64_t blob_id, std::uint64_t size,
                   const std::vector<std::pair<std::uint64_t, std::uint32_t>>& guest_pages,
                   std::uint8_t** host_pointer) override {
    // Los blobs con páginas del invitado viven en QRAM (no son memoria contigua del teléfono):
    // la tarjeta los sirve sin el motor. El motor atiende la memoria del dispositivo (HOST3D).
    if (mem != vgpu::BLOB_MEM_HOST3D || !guest_pages.empty()) return false;
    virgl_renderer_resource_create_blob_args args{};
    args.res_handle = resource; args.ctx_id = ctx; args.blob_mem = mem; args.blob_flags = flags;
    args.blob_id = blob_id; args.size = size;
    if (virgl_renderer_resource_create_blob(&args)) return false;
    void* map = nullptr; std::uint64_t mapped = 0;
    *host_pointer = (flags & 1) && virgl_renderer_resource_map(resource, &map, &mapped) == 0
                        ? static_cast<std::uint8_t*>(map) : nullptr;
    return true;
  }
  void destroy_resource(std::uint32_t resource) override {
    virgl_renderer_resource_unmap(resource);
    virgl_renderer_resource_unref(resource);
  }
  void fence(std::uint32_t ctx, unsigned ring, std::uint64_t id, std::function<void()> done) override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      waiting_[{ctx, ring, id}] = std::move(done);
    }
    virgl_renderer_context_create_fence(ctx, 0, ring, id);
    virgl_renderer_context_poll(ctx);
  }
  // Espera a que el carril termine sus fences (la tarjeta lo usa al cerrar un cuadro).
  void poll(std::uint32_t ctx) { virgl_renderer_context_poll(ctx); }
  std::uint64_t completed() const noexcept { return completed_; }

 private:
  void signaled(std::uint32_t ctx, std::uint32_t ring, std::uint64_t id) {
    std::function<void()> done;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = waiting_.find({ctx, ring, id});
      if (it == waiting_.end()) return;
      done = std::move(it->second);
      waiting_.erase(it);
      ++completed_;
    }
    if (done) done();
  }
  struct Key {
    std::uint32_t ctx, ring; std::uint64_t id;
    bool operator<(const Key& o) const { return std::tie(ctx, ring, id) < std::tie(o.ctx, o.ring, o.id); }
  };
  virgl_renderer_callbacks callbacks_{};
  bool ready_ = false;
  std::mutex mutex_;
  std::map<Key, std::function<void()>> waiting_;
  std::uint64_t completed_ = 0;
};

}  // namespace reverse_windows::puente
