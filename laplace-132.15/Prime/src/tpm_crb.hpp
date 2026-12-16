#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace reverse_windows {

// Locality-zero, polled TCG command/response buffer. The backend performs
// TPM commands; the transport owns only the guest-visible registers and RAM.
class TpmCrb final {
 public:
    static constexpr std::uint32_t base = 0xfed40000;
    static constexpr std::size_t aperture = 0x1000, data_offset = 0x80;
    static constexpr std::size_t payload_bytes = aperture - data_offset;
    static constexpr std::uint32_t control_area = base + 0x40;
    static constexpr std::uint32_t data_address = base + data_offset;
    using Submit = std::function<bool(const std::uint8_t*,std::size_t,std::vector<std::uint8_t>&)>;
    struct Evidence {
        std::uint64_t commands = 0, transport_errors = 0;
        std::uint32_t last_command = 0, last_response = 0;
    };

    explicit TpmCrb(Submit submit) : submit_(std::move(submit)) {}

    static bool owns(std::uint64_t address) noexcept {
        return address >= base && address - base < aperture;
    }
    static bool claims(std::uint64_t start,std::size_t size) noexcept {
        return size && start < base + aperture && (start >= base || size > base - start);
    }
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        local_ = false;
        state_ = State::Idle;
        data_.fill(0);
        evidence_ = {};
    }
    Evidence evidence() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return evidence_;
    }

    std::uint32_t read(std::uint64_t address,unsigned width) const {
        const auto offset = address - base;
        if ((width != 1 && width != 4) || offset >= aperture || width > aperture - offset) return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint32_t value = 0;
        for (unsigned i = 0; i < width; ++i) {
            const auto at = offset + i;
            const auto byte = at >= data_offset ? data_[at - data_offset] :
                std::uint8_t(read_register(at & ~3U) >> ((at & 3U) * 8));
            value |= std::uint32_t(byte) << (8 * i);
        }
        return value;
    }

    void write(std::uint64_t address,unsigned width,std::uint32_t value) {
        const auto offset = address - base;
        if ((width != 1 && width != 4) || offset >= aperture || width > aperture - offset) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (offset == 0x08) {
            if ((value & 3) == 2) {
                local_ = false;
                if (state_ != State::Failed) state_ = State::Idle;
                data_.fill(0);
            } else if ((value & 3) == 1) {
                local_ = true;
            }
            return;
        }
        if (!local_ || state_ == State::Failed) return;
        if (offset == 0x40) {
            if ((value & 3) == 1) {
                if (state_ == State::Idle || state_ == State::Complete) data_.fill(0);
                state_ = State::Ready;
            } else if ((value & 3) == 2) {
                data_.fill(0);
                state_ = State::Idle;
            }
        } else if (offset == 0x4c && (value & 1) && state_ == State::Ready) {
            execute();
        } else if (offset >= data_offset && (state_ == State::Ready || state_ == State::Complete)) {
            // Idle bypass permits the next command directly after a response.
            if (state_ == State::Complete) data_.fill(0);
            state_ = State::Ready;
            for (unsigned i = 0; i < width; ++i)
                data_[offset - data_offset + i] = std::uint8_t(value >> (8 * i));
        }
    }

 private:
    enum class State { Idle, Ready, Complete, Failed };
    static constexpr unsigned header_bytes = 10;
    // CRB v1, locality 0, idle bypass, fixed CRB selection, no FIFO.
    static constexpr std::uint32_t interface_id = 1U | (1U << 4) | (1U << 9) |
        (1U << 14) | (1U << 17) | (1U << 19);
    Submit submit_;
    mutable std::mutex mutex_;
    std::array<std::uint8_t,payload_bytes> data_{};
    bool local_ = false;
    State state_ = State::Idle;
    Evidence evidence_{};

    std::uint32_t read_register(std::uint64_t offset) const {
        switch (offset) {
        case 0x00: return 0x81U | (local_ ? 2U : 0U); // valid, no D-RTM establishment
        case 0x0c: return local_ ? 1U : 0U;
        case 0x30: return interface_id;
        case 0x44: return state_ == State::Failed ? 1U : state_ == State::Idle ? 2U : 0U;
        case 0x58: case 0x64: return payload_bytes;
        case 0x5c: case 0x68: return data_address;
        default: return 0;
        }
    }
    static std::uint32_t big32(const std::uint8_t* bytes) {
        return (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16) |
               (std::uint32_t(bytes[2]) << 8) | bytes[3];
    }
    void execute() {
        ++evidence_.commands;
        evidence_.last_command = big32(data_.data() + 6);
        const auto length = big32(data_.data() + 2);
        std::vector<std::uint8_t> response;
        if (length < header_bytes || length > data_.size()) {
            // A malformed transport length cannot be submitted to the TPM.
            // Return the standard TPM_RC_COMMAND_SIZE response.
            response = {0x80,0x01,0,0,0,header_bytes,0,0,0x01,0x42};
        } else if (!submit_ || !submit_(data_.data(),length,response) ||
                   response.size() < header_bytes || response.size() > data_.size() ||
                   big32(response.data() + 2) != response.size()) {
            data_.fill(0);
            ++evidence_.transport_errors;
            state_ = State::Failed;
            return;
        }
        data_.fill(0);
        std::copy(response.begin(),response.end(),data_.begin());
        evidence_.last_response = big32(response.data() + 6);
        state_ = State::Complete;
    }
};

} // namespace reverse_windows
