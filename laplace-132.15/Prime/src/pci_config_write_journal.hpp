#pragma once
#include "host_media.hpp"

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <new>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

namespace reverse_windows {

enum class PciWriteTarget : std::size_t { Gpu, Nvme, Xhci, Other, Count };
using PciWriteAttempts = std::array<std::uint64_t, static_cast<std::size_t>(PciWriteTarget::Count)>;

class PciConfigWriteJournal {
 public:
  // Keep the native-order 64-bit fields in sync with VmProgressJournal.java.
  static constexpr std::uint64_t kMagic = 0x5257504349573031ULL; // RWPCIW01
  struct Record {
    std::uint64_t magic, session_started_ms, pid;
    PciWriteAttempts attempts;
  };
  static_assert(sizeof(Record) == 7 * sizeof(std::uint64_t));

  PciConfigWriteJournal() = default;
  PciConfigWriteJournal(const PciConfigWriteJournal&) = delete;
  PciConfigWriteJournal& operator=(const PciConfigWriteJournal&) = delete;
  ~PciConfigWriteJournal() { if (record_) munmap(record_, sizeof(Record)); }

  // One shared mapping preserves the latest attempt at process death. Stage
  // the file so a new run never truncates the inode of a prior mapping.
  bool attach(const std::string& path, std::uint64_t session_started_ms) {
    if (record_ || path.empty() || !session_started_ms) return false;
    if (!host_media::replaceable(path.c_str())) return false;
    auto pending = path + ".new.XXXXXX";
    const auto fd = ::mkostemp(pending.data(), O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (!host_media::regular(fd,st)) {
      ::close(fd); ::unlink(pending.c_str()); return false;
    }
    const Record initial{kMagic, session_started_ms, static_cast<std::uint64_t>(getpid()), attempts_};
    const auto* bytes = reinterpret_cast<const char*>(&initial);
    std::size_t written = 0;
    while (written < sizeof(initial)) {
      const auto count = ::write(fd, bytes + written, sizeof(initial) - written);
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) break;
      written += static_cast<std::size_t>(count);
    }
    void* mapping = written == sizeof(initial)
        ? mmap(nullptr, sizeof(Record), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    ::close(fd);
    if (mapping != MAP_FAILED) ::new (mapping) Record(initial);
    if (mapping == MAP_FAILED || !host_media::replaceable(path.c_str()) || std::rename(pending.c_str(), path.c_str()) != 0) {
      if (mapping != MAP_FAILED) munmap(mapping, sizeof(Record));
      ::unlink(pending.c_str());
      return false;
    }
    record_ = static_cast<Record*>(mapping);
    return true;
  }

  // The motherboard serializes PCI accesses on the guest bus. Publish one
  // complete counter before device handling, without a syscall or heap work.
  void record(PciWriteTarget target) noexcept {
    const auto index = static_cast<std::size_t>(target);
    const auto value = ++attempts_[index];
    if (record_) __atomic_store_n(&record_->attempts[index], value, __ATOMIC_RELAXED);
  }

  const PciWriteAttempts& attempts() const noexcept { return attempts_; }
  bool attached() const noexcept { return record_ != nullptr; }

 private:
  PciWriteAttempts attempts_{};
  Record* record_ = nullptr;
};
}
