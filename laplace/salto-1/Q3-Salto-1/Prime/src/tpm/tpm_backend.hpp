#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

#if defined(PRIME_HAVE_LIBTPMS) && PRIME_HAVE_LIBTPMS
#include "../host_media.hpp"
#include <libtpms/tpm_error.h>
#include <libtpms/tpm_library.h>
#include <openssl/evp.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace reverse_windows {

class PrimeTpm {
public:
  using Digest = std::array<std::uint8_t, 32>;
  static constexpr std::size_t max_command = 3968;
  static constexpr std::size_t max_response = 3968;

#if defined(PRIME_HAVE_LIBTPMS) && PRIME_HAVE_LIBTPMS
  explicit PrimeTpm(const std::filesystem::path& sidecar) : sidecar_(sidecar) {
    std::lock_guard guard(mutex_);
    if (active_ || sidecar_.empty())
      return;

    try {
      if (!open_state())
        return;
      active_ = this;
      const bool fresh = state_.empty();
      if (!start() || !read_manufacturer()) {
        stop();
        return;
      }
      sha256_only_ = get_sha256_only();
      if (fresh && !sha256_only_ && !set_initial_bank()) {
        stop();
        return;
      }
      available_ = true;
    } catch (...) {
      stop();
    }
  }

  ~PrimeTpm() {
    std::lock_guard guard(mutex_);
    stop();
    if (lock_fd_ >= 0)
      close(lock_fd_);
  }

  bool available() const noexcept { return available_.load(); }
  bool ready() const noexcept { return available(); }
  bool sha256_only() const noexcept { return available() && sha256_only_.load(); }
  std::uint32_t manufacturer() const noexcept { return manufacturer_; }

  bool submit(const std::uint8_t* command, std::size_t size,
              std::vector<std::uint8_t>& response, unsigned locality = 0) {
    std::lock_guard guard(mutex_);
    if (!available_) {
      response.clear();
      return false;
    }
    return submit_unlocked(command, size, response, locality);
  }

  bool power_cycle() {
    std::lock_guard guard(mutex_);
    if (!available())
      return false;
    try {
      auto shutdown = command_header(0x8001, 0x145); // Shutdown(CLEAR)
      append(shutdown, 0, 2);
      execute(shutdown);
      TPMLIB_Terminate();
      initialized_ = false;
      if (start()) {
        sha256_only_ = get_sha256_only();
        return true;
      }
    } catch (...) {
    }
    stop();
    available_ = false;
    return false;
  }

  static std::optional<Digest> sha256(const std::uint8_t* bytes, std::size_t size) {
    Digest result{};
    unsigned written = 0;
    if (EVP_Digest(bytes, size, result.data(), &written, EVP_sha256(), nullptr) != 1 ||
        written != result.size())
      return std::nullopt;
    return result;
  }

  bool pcr_extend(std::uint32_t pcr, const Digest& digest) {
    if (pcr >= 24 || !sha256_only())
      return false;
    std::vector<std::uint8_t> command = command_header(0x8002, 0x182); // PCR_Extend
    append_password_session(command, pcr);
    append(command, 1, 4); // TPML_DIGEST_VALUES
    append(command, 0x000b, 2); // TPM_ALG_SHA256
    command.insert(command.end(), digest.begin(), digest.end());
    finish(command);
    std::vector<std::uint8_t> response;
    return submit(command.data(), command.size(), response) && succeeded(response);
  }

private:
  static constexpr std::size_t max_state = 4 * 1024 * 1024;
  static constexpr const char* permanent_name = "permall";
  static inline std::mutex mutex_;
  static inline PrimeTpm* active_ = nullptr;
  std::filesystem::path sidecar_;
  std::vector<std::uint8_t> state_;
  int lock_fd_ = -1;
  unsigned locality_ = 0;
  std::uint32_t manufacturer_ = 0;
  bool initialized_ = false;
  std::atomic_bool available_{false};
  std::atomic_bool sha256_only_{false};

  bool open_state() {
    auto lock_name = sidecar_;
    lock_name += ".lock";
    lock_fd_ = host_media::open_lock(lock_name.c_str());
    if (lock_fd_ < 0 || flock(lock_fd_, LOCK_EX | LOCK_NB) != 0)
      return false;

    const int fd = host_media::open_existing(sidecar_.c_str(),O_RDONLY);
    if (fd < 0)
      return errno == ENOENT;
    struct stat file{};
    if (fstat(fd, &file) != 0 || !S_ISREG(file.st_mode) ||
        file.st_size <= 0 || file.st_size > static_cast<off_t>(max_state)) {
      close(fd);
      return false;
    }
    try {
      state_.resize(static_cast<std::size_t>(file.st_size));
    } catch (...) {
      close(fd);
      throw;
    }
    std::size_t offset = 0;
    while (offset < state_.size()) {
      const auto amount = read(fd, state_.data() + offset, state_.size() - offset);
      if (amount < 0 && errno == EINTR)
        continue;
      if (amount <= 0)
        break;
      offset += static_cast<std::size_t>(amount);
    }
    close(fd);
    return offset == state_.size();
  }

  bool commit_state(const unsigned char* state, std::size_t length) {
    if (!state || length == 0 || length > max_state)
      return false;
    std::vector<std::uint8_t> next(state, state + length);
    auto parent = sidecar_.parent_path();
    if (parent.empty())
      parent = ".";
    auto temporary = sidecar_.native() + ".tmp.XXXXXX";
    const int dir = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0)
      return false;
    const int fd = mkostemp(temporary.data(), O_CLOEXEC);
    if (fd < 0) {
      close(dir);
      return false;
    }
    std::size_t offset = 0;
    while (offset < length) {
      const auto amount = write(fd, state + offset, length - offset);
      if (amount < 0 && errno == EINTR)
        continue;
      if (amount <= 0)
        break;
      offset += static_cast<std::size_t>(amount);
    }
    const bool synced = offset == length && fsync(fd) == 0;
    const bool closed = close(fd) == 0;
    const bool renamed = synced && closed && rename(temporary.c_str(), sidecar_.c_str()) == 0;
    const bool committed = renamed && fsync(dir) == 0;
    close(dir);
    if (renamed)
      state_ = std::move(next);
    else
      unlink(temporary.c_str());
    return committed;
  }

  static TPM_RESULT nv_init() noexcept { return active_ ? TPM_SUCCESS : TPM_FAIL; }

  static TPM_RESULT nv_load(unsigned char** bytes, std::uint32_t* size,
                            std::uint32_t device, const char* name) noexcept {
    *bytes = nullptr;
    *size = 0;
    if (!active_ || device)
      return TPM_FAIL;
    if (std::strcmp(name, permanent_name) != 0 || active_->state_.empty())
      return TPM_RETRY;
    *bytes = static_cast<unsigned char*>(std::malloc(active_->state_.size()));
    if (!*bytes)
      return TPM_FAIL;
    *size = static_cast<std::uint32_t>(active_->state_.size());
    std::memcpy(*bytes, active_->state_.data(), *size);
    return TPM_SUCCESS;
  }

  static TPM_RESULT nv_store(const unsigned char* data, std::uint32_t size,
                             std::uint32_t device, const char* name) noexcept {
    try {
      return active_ && !device && std::strcmp(name, permanent_name) == 0 &&
             active_->commit_state(data, size) ? TPM_SUCCESS : TPM_FAIL;
    } catch (...) {
      return TPM_FAIL;
    }
  }

  static TPM_RESULT get_locality(TPM_MODIFIER_INDICATOR* locality, std::uint32_t device) noexcept {
    *locality = active_ && !device ? active_->locality_ : 0;
    return TPM_SUCCESS;
  }

  static TPM_RESULT physical_presence(TPM_BOOL* present, std::uint32_t device) noexcept {
    *present = 0;
    return active_ && !device ? TPM_SUCCESS : TPM_FAIL;
  }

  void stop() noexcept {
    if (active_ != this)
      return;
    if (initialized_)
      TPMLIB_Terminate();
    initialized_ = false;
    active_ = nullptr;
  }

  bool start() {
    libtpms_callbacks callbacks{};
    callbacks.sizeOfStruct = sizeof(callbacks);
    callbacks.tpm_nvram_init = nv_init;
    callbacks.tpm_nvram_loaddata = nv_load;
    callbacks.tpm_nvram_storedata = nv_store;
    callbacks.tpm_io_getlocality = get_locality;
    callbacks.tpm_io_getphysicalpresence = physical_presence;
    if (TPMLIB_ChooseTPMVersion(TPMLIB_TPM_VERSION_2) != TPM_SUCCESS ||
        TPMLIB_RegisterCallbacks(&callbacks) != TPM_SUCCESS ||
        TPMLIB_SetBufferSize(max_command, nullptr, nullptr) != max_command)
      return false;
    if (!state_.empty() && TPMLIB_ValidateState(TPMLIB_STATE_PERMANENT, 0) != TPM_SUCCESS)
      return false;
    initialized_ = true;
    if (TPMLIB_MainInit() != TPM_SUCCESS)
      return false;
    auto command = command_header(0x8001, 0x144); // Startup(CLEAR)
    append(command, 0, 2);
    return execute(command);
  }

  static std::uint32_t read_be(const std::uint8_t* bytes, unsigned count) noexcept {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < count; ++i)
      result = (result << 8) | bytes[i];
    return result;
  }

  static bool succeeded(const std::vector<std::uint8_t>& response) noexcept {
    return response.size() >= 10 && read_be(response.data() + 6, 4) == 0;
  }

  static void append(std::vector<std::uint8_t>& bytes, std::uint32_t value, unsigned width) {
    for (unsigned i = width; i > 0; --i)
      bytes.push_back(static_cast<std::uint8_t>(value >> ((i - 1) * 8)));
  }

  static std::vector<std::uint8_t> command_header(std::uint16_t tag, std::uint32_t code) {
    std::vector<std::uint8_t> command;
    command.reserve(64);
    append(command, tag, 2);
    append(command, 0, 4);
    append(command, code, 4);
    return command;
  }

  static void finish(std::vector<std::uint8_t>& command) {
    for (unsigned i = 0; i < 4; ++i)
      command[2 + i] = static_cast<std::uint8_t>(command.size() >> ((3 - i) * 8));
  }

  static void append_password_session(std::vector<std::uint8_t>& command, std::uint32_t handle) {
    append(command, handle, 4);
    append(command, 9, 4); // TPMS_AUTH_COMMAND, empty nonce and HMAC
    append(command, 0x40000009, 4); // TPM_RS_PW
    append(command, 0, 2);
    append(command, 0, 1);
    append(command, 0, 2);
  }

  bool submit_unlocked(const std::uint8_t* command, std::size_t size,
                       std::vector<std::uint8_t>& response, unsigned locality) {
    response.clear();
    if (!command || size < 10 || size > max_command ||
        read_be(command + 2, 4) != size || locality > 4)
      return false;

    std::array<std::uint8_t, max_command> input;
    std::memcpy(input.data(), command, size);
    locality_ = locality;
    unsigned char* reply = nullptr;
    std::uint32_t written = 0, capacity = 0;
    const auto status = TPMLIB_Process(&reply, &written, &capacity, input.data(),
                                       static_cast<std::uint32_t>(size));
    const auto free_reply = [](unsigned char* ptr) { std::free(ptr); };
    std::unique_ptr<unsigned char, decltype(free_reply)> reply_guard(reply, free_reply);
    if (status != TPM_SUCCESS || !reply || written < 10 || written > max_response ||
        written > capacity || read_be(reply + 2, 4) != written)
      return false;
    response.assign(reply, reply + written);
    return true;
  }

  bool execute(std::vector<std::uint8_t>& command) {
    std::vector<std::uint8_t> response;
    finish(command);
    return submit_unlocked(command.data(), command.size(), response, 0) && succeeded(response);
  }

  bool capability(std::uint32_t cap, std::uint32_t property, std::vector<std::uint8_t>& response) {
    auto command = command_header(0x8001, 0x17a); // GetCapability
    append(command, cap, 4);
    append(command, property, 4);
    append(command, 1, 4);
    finish(command);
    return submit_unlocked(command.data(), command.size(), response, 0) && succeeded(response) &&
           response.size() >= 19 && read_be(response.data() + 11, 4) == cap;
  }

  bool read_manufacturer() {
    std::vector<std::uint8_t> response;
    if (!capability(6, 0x105, response) || response.size() != 27 ||
        read_be(response.data() + 15, 4) != 1 || read_be(response.data() + 19, 4) != 0x105)
      return false;
    manufacturer_ = read_be(response.data() + 23, 4);
    return true;
  }

  template<class Read>
  bool read_banks(Read&& read) {
    std::vector<std::uint8_t> response;
    if (!capability(5, 0, response))
      return false;
    const std::uint32_t count = read_be(response.data() + 15, 4);
    if (count == 0 || count > 32)
      return false;
    std::size_t cursor = 19;
    for (std::uint32_t i = 0; i < count; ++i) {
      if (response.size() - cursor < 3)
        return false;
      const std::uint32_t algorithm = read_be(response.data() + cursor, 2);
      const std::uint8_t select_size = response[cursor + 2];
      cursor += 3;
      if (select_size > response.size() - cursor)
        return false;
      bool active = false;
      for (unsigned n = 0; n < select_size; ++n)
        active |= response[cursor + n] != 0;
      read(count, algorithm, select_size, active);
      cursor += select_size;
    }
    return cursor == response.size();
  }

  bool get_sha256_only() {
    bool sha256_active = false, other_active = false;
    return read_banks([&](auto, auto algorithm, auto, auto active) {
      if (active && algorithm == 0x000b)
        sha256_active = true;
      else if (active)
        other_active = true;
    }) && sha256_active && !other_active;
  }

  bool set_initial_bank() {
    auto command = command_header(0x8002, 0x12b); // PCR_Allocate
    append_password_session(command, 0x4000000c); // TPM_RH_PLATFORM
    const auto count_offset = command.size();
    bool includes_sha256 = false;
    if (!read_banks([&](auto count, auto algorithm, auto select_size, auto) {
      if (command.size() == count_offset)
        append(command, count, 4);
      append(command, algorithm, 2);
      append(command, select_size, 1);
      const bool use_bank = algorithm == 0x000b;
      includes_sha256 |= use_bank;
      command.insert(command.end(), select_size, use_bank ? 0xff : 0);
    }) || !includes_sha256)
      return false;
    std::vector<std::uint8_t> response;
    finish(command);
    if (!submit_unlocked(command.data(), command.size(), response, 0) ||
        !succeeded(response) || response.size() < 15 || !response[14])
      return false;

    auto shutdown = command_header(0x8001, 0x145); // Shutdown(CLEAR)
    append(shutdown, 0, 2);
    if (!execute(shutdown))
      return false;
    TPMLIB_Terminate();
    initialized_ = false;
    return start() && (sha256_only_ = get_sha256_only());
  }
#else
  explicit PrimeTpm(const std::filesystem::path&) {}
  bool available() const noexcept { return false; }
  bool ready() const noexcept { return false; }
  bool power_cycle() { return false; }
  bool sha256_only() const noexcept { return false; }
  std::uint32_t manufacturer() const noexcept { return 0; }
  bool submit(const std::uint8_t*, std::size_t, std::vector<std::uint8_t>& response,
              unsigned = 0) {
    response.clear();
    return false;
  }
  static std::optional<Digest> sha256(const std::uint8_t*, std::size_t) { return std::nullopt; }
  bool pcr_extend(std::uint32_t, const Digest&) { return false; }
#endif

public:
  PrimeTpm(const PrimeTpm&) = delete;
  PrimeTpm& operator=(const PrimeTpm&) = delete;
};

} // namespace reverse_windows
