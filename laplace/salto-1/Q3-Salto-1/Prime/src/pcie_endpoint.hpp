#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <stdexcept>

namespace reverse_windows {

// PCI Express capability v2 for a virtual endpoint integrated in the root complex. Register encodings follow
// Linux UAPI pci_regs.h; MPS/MRRS and the 4-KiB boundary constrain the observable
// transaction plan. The link is fixed by the virtual platform, not a model of
// physical lanes, LTSSM, credits, or host GPU/storage bandwidth. In particular
// a reported Gen5 link does not add time credit or delay a durable disk commit.
// Sources: https://github.com/torvalds/linux/blob/master/include/uapi/linux/pci_regs.h
// https://docs.amd.com/r/en-US/pg344-pcie-dma-versal/Max-Payload-Size-for-PCIe-Max-Read-Request-Size-or-4K-Page-Violated
class PcieEndpoint {
 public:
  static constexpr unsigned capability_offset = 0x80;
  static constexpr unsigned capability_bytes = 0x34;
  static constexpr unsigned generation = 5;
  static constexpr unsigned maximum_payload_encoding = 2; // 512 bytes
  // C08 and NVMe sit on bus 0, directly on the root complex (PNP0A08 with
  // ECAM), with no root port above them. A function there is a Root Complex
  // Integrated Endpoint (type 9), not an Endpoint (type 0): QEMU's
  // pcie_endpoint_cap_common_init records that Windows fails a type-0
  // function on a root complex with Code 10 and applies the same rule.
  // https://qemu.googlesource.com/qemu/+/refs/heads/master/hw/pci/pcie.c
  static constexpr unsigned device_type = 9;
  static constexpr std::uint32_t capability_header = 0x00020010U | (device_type << 20);
  enum class Direction { Read, Write };

  struct TransferPlan {
    bool valid = false;
    Direction direction = Direction::Read;
    std::uint64_t address = 0, bytes = 0, requests = 0, completions = 0;
    std::uint64_t revision = 0;
  };
  struct Stats {
    std::uint64_t read_operations = 0, read_bytes = 0, read_requests = 0, read_completions = 0;
    std::uint64_t write_operations = 0, write_bytes = 0, write_requests = 0;
    std::uint64_t config_updates = 0, rejected_config_fields = 0, fixed_link_writes = 0;
    std::uint64_t rejected_plans = 0;
    bool counter_overflow = false;
  };

  explicit PcieEndpoint(unsigned width = 16) : width_(width) {
    if (width != 1 && width != 2 && width != 4 && width != 8 && width != 12 && width != 16 && width != 32)
      throw std::invalid_argument("Unsupported virtual PCIe link width");
  }
  void reset() noexcept { control_ = 0x2000; ++revision_; stats_ = {}; }
  static bool handles(unsigned offset, unsigned bytes) noexcept {
    return (bytes == 1 || bytes == 2 || bytes == 4) && offset >= capability_offset &&
        offset - capability_offset <= capability_bytes - bytes && bytes <= 4 - (offset & 3U);
  }
  unsigned link_width() const noexcept { return width_; }
  unsigned mps_bytes() const noexcept { return 128U << ((control_ >> 5) & 7U); }
  unsigned mrrs_bytes() const noexcept { return 128U << ((control_ >> 12) & 7U); }
  const Stats& stats() const noexcept { return stats_; }

  std::uint32_t config_read(unsigned offset, unsigned bytes) const noexcept {
    if (!handles(offset, bytes)) return UINT32_MAX;
    const auto relative = offset - capability_offset;
    const auto value = word(relative & ~3U) >> ((relative & 3U) * 8);
    return bytes == 4 ? value : value & ((1U << (bytes * 8)) - 1);
  }
  bool config_write(unsigned offset, unsigned bytes, std::uint32_t value) noexcept {
    if (!handles(offset, bytes)) return false;
    const auto relative = offset - capability_offset;
    const auto reg = relative & ~3U;
    const auto shift = (relative & 3U) * 8;
    const auto mask = (bytes == 4 ? UINT32_MAX : (1U << (bytes * 8)) - 1) << shift;
    if (reg == 8) {
      // Merge the actual byte enables before validating each independent field.
      // Invalid/reserved encodings preserve that field, including byte writes.
      const auto merged = (word(reg) & ~mask) | ((value << shift) & mask);
      auto next = control_;
      if (mask & 0x00e0U) {
        if (((merged >> 5) & 7U) <= maximum_payload_encoding)
          next = std::uint16_t((next & ~0x00e0U) | (merged & 0x00e0U));
        else add(stats_.rejected_config_fields, 1);
      }
      if (mask & 0x7000U) {
        if (((merged >> 12) & 7U) <= 5)
          next = std::uint16_t((next & ~0x7000U) | (merged & 0x7000U));
        else add(stats_.rejected_config_fields, 1);
      }
      if (next != control_) { control_ = next; ++revision_; add(stats_.config_updates, 1); }
    } else if (reg == 0x30 && (mask & 0x0fU) && (value & 0x0fU) != generation) {
      // Target speed is a fixed platform property. No pretend retraining.
      add(stats_.fixed_link_writes, 1);
    }
    return true; // Read-only, reserved and unsupported feature bits stay fixed.
  }

  TransferPlan plan_read(std::uint64_t address, std::uint64_t bytes) const noexcept {
    return plan(Direction::Read, address, bytes);
  }
  TransferPlan plan_write(std::uint64_t address, std::uint64_t bytes) const noexcept {
    return plan(Direction::Write, address, bytes);
  }
  // Call only after the corresponding real DMA callback succeeds. These count
  // completed byte movement and its modeled packets, not successful commands:
  // a source read still occurred if a later disk/render operation fails.
  bool record_read(const TransferPlan& p) noexcept { return record(p, Direction::Read); }
  bool record_write(const TransferPlan& p) noexcept { return record(p, Direction::Write); }

  // Enumerate the same legal spans used by the O(1) accounting. Consumers may
  // use this for a transport with real packets; C08/NVMe keep their atomic
  // payload operations intact. Limits are aligned powers of two <= 4096, so
  // no request crosses a 4-KiB boundary or exceeds the configured limit.
  template<class Visitor>
  bool visit_requests(const TransferPlan& p, Visitor&& visit) const {
    if (!current(p)) return false;
    const auto limit = p.direction == Direction::Read ? mrrs_bytes() : mps_bytes();
    auto address = p.address, remaining = p.bytes;
    while (remaining) {
      const auto n = std::min<std::uint64_t>(remaining, limit - (address & (limit - 1U)));
      if (!visit(address, std::size_t(n))) return false;
      remaining -= n;
      if (remaining) address += n;
    }
    return true;
  }

  void write_json(std::ostream& out) const {
    out << "{\"model\":\"fixed-virtual-link-packet-accounting\",\"generation\":" << generation
        << ",\"lanes\":" << width_ << ",\"physical_bandwidth_claimed\":false,\"rate_limited\":false"
        << ",\"max_payload_bytes\":" << mps_bytes() << ",\"max_read_request_bytes\":" << mrrs_bytes()
        << ",\"dma_read_operations\":" << stats_.read_operations << ",\"dma_read_bytes\":" << stats_.read_bytes
        << ",\"modeled_read_requests\":" << stats_.read_requests
        << ",\"modeled_read_completions\":" << stats_.read_completions
        << ",\"dma_write_operations\":" << stats_.write_operations << ",\"dma_write_bytes\":" << stats_.write_bytes
        << ",\"modeled_write_requests\":" << stats_.write_requests
        << ",\"config_updates\":" << stats_.config_updates
        << ",\"rejected_config_fields\":" << stats_.rejected_config_fields
        << ",\"fixed_link_writes\":" << stats_.fixed_link_writes
        << ",\"rejected_plans\":" << stats_.rejected_plans
        << ",\"counter_overflow\":" << (stats_.counter_overflow ? "true" : "false") << '}';
  }

 private:
  unsigned width_;
  std::uint16_t control_ = 0x2000; // MPS 128 B, MRRS 512 B, no optional controls.
  std::uint64_t revision_ = 0;
  Stats stats_;
  std::uint32_t word(unsigned offset) const noexcept {
    switch (offset) {
      case 0: return capability_header; // ID PCI Express, next=0, version 2, integrated endpoint.
      // Role-based error reporting, which every function since PCIe 1.1 sets.
      case 4: return maximum_payload_encoding | 0x8000U;
      case 8: return control_;
      case 0x0c: return generation | (width_ << 4);
      case 0x10: return (generation | (width_ << 4)) << 16; // Fixed Link Status.
      case 0x2c: return 0x3eU; // Gen1..5 supported speeds, no extra features.
      case 0x30: return generation;
      default: return 0;
    }
  }
  static std::uint64_t packets(std::uint64_t address, std::uint64_t bytes, unsigned limit) noexcept {
    if (!bytes) return 0;
    // Inclusive end is already overflow-checked, and every packet carries >=1 B.
    return ((address + (bytes - 1)) / limit) - (address / limit) + 1;
  }
  TransferPlan plan(Direction direction, std::uint64_t address, std::uint64_t bytes) const noexcept {
    TransferPlan p{false, direction, address, bytes, 0, 0, revision_};
    if (bytes && address > UINT64_MAX - (bytes - 1)) return p;
    p.valid = true;
    const auto limit = direction == Direction::Read ? mrrs_bytes() : mps_bytes();
    p.requests = packets(address, bytes, limit);
    // Splitting at min(MPS, MRRS) prevents a completion from spanning requests;
    // every internal split is also on the mandatory 128/64-B completion boundary.
    if (direction == Direction::Read) p.completions = packets(address, bytes, std::min(mps_bytes(), mrrs_bytes()));
    return p;
  }
  bool current(const TransferPlan& p) const noexcept {
    if (!p.valid || p.revision != revision_) return false;
    const auto expected = plan(p.direction, p.address, p.bytes);
    return expected.valid && p.requests == expected.requests && p.completions == expected.completions;
  }
  bool record(const TransferPlan& p, Direction direction) noexcept {
    if (p.direction != direction || !current(p)) { add(stats_.rejected_plans, 1); return false; }
    if (!p.bytes) return true;
    if (direction == Direction::Read) {
      add(stats_.read_operations, 1); add(stats_.read_bytes, p.bytes);
      add(stats_.read_requests, p.requests); add(stats_.read_completions, p.completions);
    } else {
      add(stats_.write_operations, 1); add(stats_.write_bytes, p.bytes); add(stats_.write_requests, p.requests);
    }
    return true;
  }
  void add(std::uint64_t& counter, std::uint64_t amount) noexcept {
    if (counter > UINT64_MAX - amount) { counter = UINT64_MAX; stats_.counter_overflow = true; }
    else counter += amount;
  }
};

} // namespace reverse_windows
