#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <ostream>
#include <string>

namespace reverse_windows {

struct PrimeAtaSetFeaturesTrace {
    std::uint8_t feature, feature_exp, device;
    std::uint16_t count;
    std::uint64_t lba;
};

struct PrimeStorageTraceEvent {
    struct NvmeLogRequest {
        std::uint32_t lid;
        std::uint64_t bytes, offset;
        std::uint32_t namespace_id, command_flags;
    };
    struct NvmeSecurityRequest {
        std::uint32_t namespace_id, bytes;
        std::uint16_t page;
        std::uint8_t protocol, nvme_specific;
    };
    struct NvmeIoRequest {
        std::uint64_t lba;
        std::uint32_t sectors, namespace_id;
    };
    struct NvmeFeatureCommand {
        std::uint32_t cdw10, cdw11, namespace_id;
        std::uint16_t cid;
        std::uint8_t opcode;
        std::optional<unsigned> status;
        std::optional<std::uint32_t> completion_dw0;
        void write_operands(std::ostream& out) const {
            out << ",\"nsid\":" << namespace_id << ",\"cdw10\":" << cdw10
                << ",\"cdw11\":" << cdw11 << ",\"completion_dw0\":";
            if (completion_dw0) out << *completion_dw0;
            else out << "null";
        }
    };
    struct UsbControlRequest { std::uint16_t value, index, length; };
    struct ScsiReadRequest { std::uint64_t lba, blocks; };

    const char* device;
    const char* phase;
    std::uint32_t unit;
    std::uint32_t tag;
    std::optional<std::uint32_t> opcode;
    std::optional<std::uint32_t> status;
    bool rejected;
    std::optional<std::uint32_t> detail = std::nullopt;
    std::optional<NvmeLogRequest> nvme_log = std::nullopt;
    std::optional<PrimeAtaSetFeaturesTrace> ata_set_features = std::nullopt;
    std::optional<UsbControlRequest> usb_control = std::nullopt;
    std::optional<ScsiReadRequest> scsi_read = std::nullopt;
    std::optional<std::uint16_t> xhci_buffer_offset = std::nullopt;
    std::optional<NvmeSecurityRequest> nvme_security = std::nullopt;
    std::optional<NvmeIoRequest> nvme_io = std::nullopt;
    std::optional<NvmeFeatureCommand> nvme_feature = std::nullopt;
};
using PrimeStorageTrace = std::function<void(const PrimeStorageTraceEvent&)>;

struct PrimeUefiTraceEvent {
    using Guid = std::array<std::uint8_t,16>;
    struct PageAllocation {
        std::uint64_t mode, type, pages;
        std::optional<std::uint64_t> requested_address, allocated_address;
    };
    struct StorageSecurityRequest {
        std::uint32_t media_id;
        std::uint8_t protocol;
        std::uint16_t page;
    };
    std::uint32_t service = 0;
    std::uint64_t status = 0, rip = 0;
    bool runtime = false, secure_boot = false;
    std::optional<Guid> guid;
    std::u16string variable;
    std::u16string file_path;
    std::optional<std::uint64_t> handle, size_requested, size_returned;
    std::optional<std::uint64_t> device_handle;
    std::optional<std::uint32_t> attributes;
    std::optional<bool> data_buffer, attributes_buffer;
    std::optional<PageAllocation> page_allocation;
    std::optional<StorageSecurityRequest> storage_security;
    unsigned apic_id = 0;
};
using PrimeUefiTrace = std::function<void(const PrimeUefiTraceEvent&)>;

inline void emit_prime_storage_trace(const PrimeStorageTrace& trace,const PrimeStorageTraceEvent& event) noexcept {
    if (trace) try { trace(event); } catch (...) {}
}
inline void emit_prime_uefi_trace(const PrimeUefiTrace& trace,const PrimeUefiTraceEvent& event) noexcept {
    if (trace) try { trace(event); } catch (...) {}
}

}
