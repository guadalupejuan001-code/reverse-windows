#pragma once

#include "c08_gpu_protocol.h"
#include "regraphics/guest_renderer.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace reverse_windows {

struct EffectFieldStats {
  std::uint64_t population = 0;
  unsigned anchors = 0, projected = 0, merged = 0, preserved = 0;
};

struct EffectFieldPlan {
  EffectFieldStats stats;
  std::vector<regraphics::GuestEffect> effects;
};

namespace effect_field {
constexpr std::size_t max_merge_members = 8;
constexpr double cell_pixels = 12;

struct Projection {
  regraphics::GuestEffect effect;
  double x, y, depth;
  unsigned cell;
};

inline double opacity(std::uint32_t rgba) noexcept { return (rgba >> 24) / 255.0; }

// The X Gaming Lab field uses a sampled radial alpha error budget. Keep
// neighboring splats separate if their footprint, depth or color differs.
inline bool mergeable(const Projection* group, std::size_t count, std::uint32_t& rgba) noexcept {
  const auto& first = group[0];
  double center_transmission = 1;
  for (std::size_t i = 0; i < count; ++i) {
    const auto& next = group[i];
    if (std::abs(next.x - first.x) > .125 || std::abs(next.y - first.y) > .125 ||
        std::abs(next.effect.diameter - first.effect.diameter) > .125 ||
        std::abs(next.depth - first.depth) > .0001) return false;
    for (unsigned shift : {0U, 8U, 16U}) {
      const auto a = int((first.effect.rgba >> shift) & 255U);
      const auto b = int((next.effect.rgba >> shift) & 255U);
      if (std::abs(a - b) > 1) return false;
    }
    center_transmission *= 1 - opacity(next.effect.rgba);
  }
  const auto alpha_byte = static_cast<std::uint32_t>(std::lround(255 * (1 - center_transmission)));
  const auto merged_alpha = alpha_byte / 255.0;
  for (unsigned i = 0; i <= 16; ++i) {
    const auto glow = i / 16.0;
    double transmission = 1;
    for (std::size_t j = 0; j < count; ++j)
      transmission *= 1 - opacity(group[j].effect.rgba) * glow;
    if (std::abs((1 - transmission) - merged_alpha * glow) > .004) return false;
  }
  rgba = (first.effect.rgba & 0xffffffU) | (alpha_byte << 24);
  return true;
}

// Project only explicitly supplied anchors. Validate the logical spans
// independently, so logical capacity never controls allocation or draw count.
inline EffectFieldPlan project(const std::uint8_t* input, std::size_t bytes,
                               unsigned width, unsigned height, bool adaptive) {
  static_assert(sizeof(RwGpuEffectField) == 80 && sizeof(RwGpuEffectAnchor) == 32);
  static_assert(sizeof(RwGpuEffectField) + RWGPU_EFFECTS_MAX_ANCHORS * sizeof(RwGpuEffectAnchor) <= RWGPU_STAGE_BYTES);
  RwGpuEffectField field{};
  if (bytes < sizeof(field) || !width || !height || width > RWGPU_MAX_WIDTH || height > RWGPU_MAX_HEIGHT)
    throw std::invalid_argument("Invalid PrimeVGC effect field dimensions or header");
  std::memcpy(&field, input, sizeof(field));
  if (field.version != RWGPU_EFFECTS_ABI || field.anchor_count > RWGPU_EFFECTS_MAX_ANCHORS ||
      bytes != sizeof(field) + field.anchor_count * sizeof(RwGpuEffectAnchor))
    throw std::invalid_argument("Invalid PrimeVGC effect field records");
  const auto& m = field.clip_from_world;
  for (auto value : m)
    if (!std::isfinite(value)) throw std::invalid_argument("Invalid PrimeVGC effect projection");

  EffectFieldPlan plan;
  plan.stats.population = field.logical_population;
  plan.stats.anchors = field.anchor_count;
  std::vector<Projection> projected;
  projected.reserve(field.anchor_count);
  const auto columns = static_cast<unsigned>(std::ceil(width / cell_pixels));
  std::uint64_t population = 0;
  for (unsigned i = 0; i < field.anchor_count; ++i) {
    RwGpuEffectAnchor a{};
    std::memcpy(&a, input + sizeof(field) + i * sizeof(a), sizeof(a));
    if (a.reserved || !a.represented || a.represented > field.logical_population - population ||
        !std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
        !std::isfinite(a.extent) || a.extent <= 0)
      throw std::invalid_argument("Invalid PrimeVGC effect anchor");
    population += a.represented;
    const auto clip = [&](unsigned j) {
      return double(m[j]) * a.x + double(m[j + 4]) * a.y + double(m[j + 8]) * a.z + m[j + 12];
    };
    const auto w = clip(3);
    if (w <= 1.e-5 || !(a.rgba >> 24)) continue;
    const auto nx = clip(0) / w, ny = clip(1) / w, z = clip(2) / w;
    if (z < -1 || z > 1) continue;
    const auto diameter = std::clamp(std::abs(double(m[5])) * a.extent * height / std::max(w, .02), 1., 96.);
    const auto x = (nx * .5 + .5) * width, y = (ny * .5 + .5) * height;
    const auto radius = diameter * .5;
    if (x + radius <= 0 || x - radius >= width || y + radius <= 0 || y - radius >= height) continue;
    const auto cx = static_cast<unsigned>(std::clamp(x, 0., width - 1.) / cell_pixels);
    const auto cy = static_cast<unsigned>(std::clamp(y, 0., height - 1.) / cell_pixels);
    projected.push_back({{float(nx), float(ny), float(diameter), a.rgba}, x, y, (z + 1) * .5, cy * columns + cx});
  }
  if (population != field.logical_population) throw std::invalid_argument("Incomplete PrimeVGC logical effect spans");

  std::stable_sort(projected.begin(), projected.end(), [](const Projection& a, const Projection& b) {
    return a.depth > b.depth;
  });
  plan.stats.projected = static_cast<unsigned>(projected.size());
  plan.effects.reserve(projected.size());
  for (std::size_t first = 0; first < projected.size();) {
    // Merge only consecutive layers. Pulling an effect across another
    // overlapping cell would change its composition order.
    auto end = first + 1;
    if (adaptive) {
      while (end < projected.size() && projected[end].cell == projected[first].cell) ++end;
    }
    auto merged = projected[first].effect;
    const auto count = end - first;
    if (count >= 2 && count <= max_merge_members && mergeable(projected.data() + first, count, merged.rgba)) {
      plan.effects.push_back(merged);
      plan.stats.merged += static_cast<unsigned>(count - 1);
    } else {
      for (auto i = first; i < end; ++i) plan.effects.push_back(projected[i].effect);
      plan.stats.preserved += static_cast<unsigned>(count);
    }
    first = end;
  }
  return plan;
}
} // namespace effect_field

} // namespace reverse_windows
