#pragma once

#include "pci_memory_bar.hpp"
#include "pcie_endpoint.hpp"
#include "block_disk.hpp"
#include "mundo_x/state/transformation.hpp"
#include "seeded_dma.hpp"
#include "prime_boot_trace.hpp"
#include "qssd_nvme_msix.hpp"
#include "qssd_storage_security.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#ifndef REVERSE_WINDOWS_NVME_PRP_SCRATCH
#define REVERSE_WINDOWS_NVME_PRP_SCRATCH 1
#endif

namespace reverse_windows {

// DMA is confined to RAM. Admin and I/O queue indices are independent.
class QssdNvme final {
public:
    using ReadRam = std::function<bool(std::uint64_t, std::uint8_t*, std::size_t)>;
    using WriteRam = std::function<bool(std::uint64_t, const std::uint8_t*, std::size_t)>;
    using Interrupt = std::function<bool(std::uint64_t, std::uint16_t)>;
    using DmaReference = std::function<void(std::uint64_t,std::uint64_t,const std::uint8_t*,std::size_t)>;
    using DmaRange = std::function<bool(std::uint64_t,std::size_t)>;
    // A region of guest RAM becomes what a rule says. false: nothing changed.
    using AssignRam = std::function<bool(std::uint64_t,const mundo_x::state::Rule&)>;
    static constexpr unsigned pci_device = 5, bar_bytes = 16 * 1024;
    static constexpr unsigned pci_class = 0x010802;
    static constexpr std::uint32_t initial_bar = 0xe1000000;
    static constexpr unsigned page = 4096, max_entries = 64, mdts = 8, max_transfer = page << mdts;
    static_assert(QssdNvmeMsix::pba_offset + sizeof(std::uint64_t) <= bar_bytes);
    static constexpr unsigned max_io_queues = 16, io_service_quantum = 4;
    // Preserve the previous worst-case payload per cooperative slice (4 x 256 KiB).
    static constexpr unsigned io_service_byte_budget = 1024 * 1024;

    struct Evidence {
        std::uint64_t commands = 0, reads = 0, bytes = 0, errors = 0;
        std::array<std::uint64_t,2> read_sectors{}, written_sectors{}, flushes{};
        std::uint64_t pci_config_reads = 0, pci_config_writes = 0, pci_id_reads = 0, bar_probes = 0;
        std::uint64_t mmio_reads = 0, mmio_writes = 0, status_reads = 0, doorbell_writes = 0;
        std::uint64_t enable_attempts = 0, enable_rejections = 0, admin_received = 0, io_received = 0;
        std::uint64_t io_completed = 0, io_service_slices = 0, io_service_max_commands = 0;
        // Requested payload reserved before execution; a failed command can consume this budget.
        std::uint64_t io_service_requested_bytes = 0, io_service_max_bytes = 0;
        std::uint64_t dma_read_calls = 0, dma_write_calls = 0, dma_read_bytes = 0, dma_write_bytes = 0;
        std::uint64_t reference_dma_merged_spans = 0, reference_dma_merged_pages = 0, reference_dma_fallbacks = 0;
        // Reads delivered as relations: the disk said what the blocks are and
        // RAM adopted it. These bytes did not cross the link and are not in dma_write_bytes.
        std::uint64_t rule_reads = 0, rule_read_bytes = 0, rule_read_spans = 0;
        // Reads that asked for a relation and went the canonical way instead:
        // no description, a target outside DMA RAM, or RAM that could not adopt it now.
        std::uint64_t rule_undescribed = 0, rule_unpublished = 0;
        // The latest commands completed with a status other than success.
        struct Rejected {
            std::uint16_t queue = 0, status = 0;
            std::uint8_t opcode = 0;
            std::uint32_t nsid = 0, cdw10 = 0, cdw11 = 0;
        };
        std::array<Rejected,8> rejected{};
        std::uint64_t rejected_total = 0;
        unsigned io_queue_depth = 0, io_queue_depth_peak = 0, io_sq_count = 0, io_cq_count = 0;
        std::uint64_t windows_polling_requests = 0, windows_polling_successes = 0;
        std::optional<unsigned> windows_polling_last_status;
        std::uint32_t windows_polling_last_result = 0;
        std::uint32_t pci_command = 0, bar0 = 0, cc = 0, csts = 0, aqa = 0;
        std::uint64_t asq = 0, acq = 0;
        const char* last_fault = "";
        bool ready = false, async_request_pending = false;
        SeedDmaStats seed_hints;
    };
    enum class Access { ReadOnly, ReadWrite };

    struct FeatureHistory {
        std::array<PrimeStorageTraceEvent::NvmeFeatureCommand, 8> entries{};
        std::size_t next = 0, count = 0;
        const auto& oldest_first(std::size_t i) const noexcept {
            return entries[(next + entries.size() - count + i) % entries.size()];
        }
        void record(const PrimeStorageTraceEvent::NvmeFeatureCommand& command) noexcept {
            entries[next] = command;
            next = (next + 1) % entries.size();
            count = std::min(count + 1, entries.size());
        }
    };
    const FeatureHistory& feature_history() const noexcept { return feature_history_; }

    static constexpr std::array<std::uint8_t,8> namespace_eui64(unsigned nsid) noexcept {
        return {0x02,0x52,0x57,0,0,0,0,static_cast<std::uint8_t>(nsid)};
    }

    QssdNvme(BlockDisk& disk,ReadRam read,WriteRam write,Interrupt irq = {},DmaReference reference = {},
             Access access = Access::ReadOnly,BlockDisk* secondary = nullptr,ReadSeedPage seed_page = {},
             DmaRange dma_range = {})
        : disks_{&disk,secondary}, access_(access), read_ram_(std::move(read)), write_ram_(std::move(write)),
          interrupt_(std::move(irq)), reference_(std::move(reference)), seed_page_(std::move(seed_page)),
          dma_range_(std::move(dma_range)), buffer_(max_transfer) {
        const auto valid = [](const BlockDisk& ns) {
            return ns.sectors() && !(ns.bytes() % 512) && ns.bytes() / 512 == ns.sectors();
        };
        if (!read_ram_ || !write_ram_ || !valid(disk) || (secondary && !valid(*secondary)))
            throw std::invalid_argument("El controlador NVMe necesita sectores de 512 bytes y DMA válido.");
    }

    Evidence evidence() const noexcept {
        auto snapshot = evidence_;
        snapshot.ready = ready_ && !failed_;
        snapshot.pci_command = pci_command_;
        snapshot.bar0 = bar_.address();
        snapshot.cc = cc_;
        snapshot.csts = reg(0x1c);
        snapshot.aqa = aqa_;
        snapshot.asq = asq_;
        snapshot.acq = acq_;
        snapshot.async_request_pending = async_request_.has_value();
        snapshot.io_queue_depth = io_queue_depth();
        for (unsigned id = 1; id <= max_io_queues; ++id) {
            snapshot.io_sq_count += submissions_[id].size != 0;
            snapshot.io_cq_count += completions_[id].size != 0;
        }
        return snapshot;
    }
    void set_storage_trace(PrimeStorageTrace trace) { storage_trace_ = std::move(trace); }
    QssdNvmeMsix::Evidence msix_evidence() const noexcept { return msix_.evidence(); }
    const PcieEndpoint& pcie() const noexcept { return pcie_; }
    bool owns(std::uint64_t addr) const noexcept {
        return claims(addr,1);
    }
    bool claims(std::uint64_t start, std::size_t length) const noexcept {
        return (pci_command_ & 2) && bar_.claims(start,length);
    }

    std::uint32_t config(std::uint8_t offset, unsigned width) const noexcept {
        if ((width != 1 && width != 2 && width != 4) || (offset & 3U) + width > 4) return UINT32_MAX;
        ++evidence_.pci_config_reads;
        if (PcieEndpoint::handles(offset,width)) return pcie_.config_read(offset,width);
        std::uint32_t word = 0;
        switch (offset & ~3U) {
        case 0x00: ++evidence_.pci_id_reads; word = 0x00015257; break;
        case 0x04: word = 0x00100000 | pci_command_; break; // capability list
        case 0x08: word = 0x01080201; break;
        case 0x10: word = bar_.config(); break;
        case 0x2c: word = 0x00015257; break;
        case 0x34: word = 0x50; break;
        case 0x50: word = 0x00800005 | (QssdNvmeMsix::capability << 8) |
                         (msi_enabled_ ? 1U << 16 : 0); break;
        case 0x54: word = msi_address_low_; break;
        case 0x58: word = msi_address_high_; break;
        case 0x5c: word = msi_data_; break;
        case QssdNvmeMsix::capability:
        case QssdNvmeMsix::capability + 4:
        case QssdNvmeMsix::capability + 8:
            word = msix_.capability_word(offset & ~3U);
            if ((offset & ~3U) == QssdNvmeMsix::capability) word |= PcieEndpoint::capability_offset << 8;
            break;
        }
        return extract(word, offset, width);
    }

    void set_config(std::uint8_t offset, unsigned width, std::uint32_t value) {
        if ((width != 1 && width != 2 && width != 4) || (offset & 3U) + width > 4) return;
        ++evidence_.pci_config_writes;
        if (PcieEndpoint::handles(offset,width)) { pcie_.config_write(offset,width,value); return; }
        switch (offset & ~3U) {
        case 0x04: {
            const auto before = pci_command_;
            pci_command_ = merge(pci_command_, offset, width, value) & 0x0406;
            if (!(before & 4U) && (pci_command_ & 4U)) signal_interrupt();
            break;
        }
        case 0x10:
            if (!(pci_command_ & 2) && bar_.write(offset,width,value)) ++evidence_.bar_probes;
            break;
        case 0x50:
            msi_enabled_ = (merge(msi_enabled_ ? 1U << 16 : 0, offset, width, value) >> 16) & 1;
            if (msi_enabled_ && !msix_.enabled()) signal_interrupt();
            break;
        case 0x54:
            msi_address_low_ = merge(msi_address_low_, offset, width, value) & ~3U;
            if (msi_enabled_ && !msix_.enabled()) signal_interrupt();
            break;
        case 0x58:
            msi_address_high_ = merge(msi_address_high_, offset, width, value);
            if (msi_enabled_ && !msix_.enabled()) signal_interrupt();
            break;
        case 0x5c:
            msi_data_ = merge(msi_data_, offset, width, value) & 0xffff;
            if (msi_enabled_ && !msix_.enabled()) signal_interrupt();
            break;
        case QssdNvmeMsix::capability:
            if (msix_.set_control(offset,width,value)) signal_interrupt();
            break;
        }
    }

    std::uint64_t read_mmio(std::uint64_t address, unsigned width) const noexcept {
        const auto offset = address - bar_.address();
        ++evidence_.mmio_reads;
        if (const auto value = msix_.read(offset,width)) return *value;
        if (offset >= 0x1c && offset < 0x20) ++evidence_.status_reads;
        if (width == 8 && !(offset & 7U))
            return reg(offset) | (std::uint64_t(reg(offset + 4)) << 32);
        if ((width != 1 && width != 2 && width != 4) || (offset & 3) + width > 4) return 0;
        return extract(reg(offset & ~3ULL), offset, width);
    }

    void write_mmio(std::uint64_t address, unsigned width, std::uint64_t value) {
        const auto offset = address - bar_.address();
        ++evidence_.mmio_writes;
        if (msix_.write(offset,width,value)) {
            if (msix_.enabled() && offset < QssdNvmeMsix::pba_offset) signal_interrupt();
            return;
        }
        // Mundo X lowers a 64-bit MMIO store to byte writes. ASQ and ACQ
        // remain programmable that way, with all doorbells still 32-bit.
        if (offset >= 0x28 && offset < 0x38 &&
            (width == 1 || width == 4 || width == 8) && !(offset & (width - 1))) {
            if (cc_ & 1) return;
            auto& queue_address = offset < 0x30 ? asq_ : acq_;
            const auto shift = (offset & 7) * 8;
            const auto mask = UINT64_MAX >> (64 - width * 8);
            queue_address = (queue_address & ~(mask << shift)) | ((value & mask) << shift);
            return;
        }
        if (width != 4 || (offset & 3)) return;
        const auto word = static_cast<std::uint32_t>(value);
        switch (offset) {
        case 0x0c: if (!msix_.enabled()) mask_ |= word; return;
        case 0x10: {
            if (msix_.enabled()) return;
            const bool unmasked = (mask_ & word & 1U) != 0;
            mask_ &= ~word;
            if (unmasked) signal_interrupt();
            return;
        }
        case 0x14: configure(word); return;
        case 0x24: if (!(cc_ & 1)) aqa_ = word & 0x0fff0fffU; return;
        }
        if (offset < 0x1000 || offset >= 0x1000 + (max_io_queues + 1) * 8) return;
        ++evidence_.doorbell_writes;
        if (!dma_ready()) return;
        const auto id = static_cast<unsigned>((offset - 0x1000) / 8);
        if (offset & 4) {
            auto& cq = completions_[id];
            if (word >= cq.size) return;
            const auto consumed = distance(cq.head,word,cq.size);
            if (consumed > cq.pending) return;
            cq.pending -= consumed;
            cq.head = word;
            if (!cq.pending) cq.notification_pending = false;
            schedule(id);
        } else {
            auto& sq = submissions_[id];
            if (word >= sq.size || distance(sq.tail,word,sq.size) >= sq.size - sq.pending()) return;
            sq.tail = word;
            if (id) evidence_.io_queue_depth_peak = std::max(evidence_.io_queue_depth_peak,io_queue_depth());
            schedule(sq.completion_id);
        }
    }

    // QSSD -> QRAM by relation. A read asks the disk what the blocks are and
    // Mundo X publishes that as the content of the guest's buffers; bytes are
    // produced only where RAM has no form for the rule. The completion and
    // its interrupt follow the publication, as they follow a DMA write.
    void enable_rule_transfer(AssignRam assign,mundo_x::state::Authority* authority = nullptr,
                              std::uint64_t ram_authority = 0,std::function<std::uint64_t()> instant = {}) {
        assign_ram_ = std::move(assign);
        authority_ = authority;
        ram_authority_ = ram_authority;
        instant_ = std::move(instant);
    }
    // The board serializes this with guest RAM and APIC delivery. Returning
    // between slices lets the guest drain its CQs and other vCPUs run.
    void set_digest_provider(DmaDigestProvider provider) { digest_provider_=std::move(provider); }
    void set_repeating_reader(ReadRepeatingPage reader) { repeated_=std::move(reader); }
    void enable_cooperative_io() noexcept { cooperative_io_ = true; }
    bool has_pending_io() const noexcept { return dma_ready() && work_.any(); }
    unsigned service_pending_io() {
        if (!has_pending_io()) return 0;
        unsigned commands = 0, remaining = io_service_byte_budget, idle = 0;
        while (commands < io_service_quantum && remaining && has_pending_io() && idle < max_io_queues) {
            const auto id = next_completion_;
            next_completion_ = id == max_io_queues ? 1 : id + 1;
            if (!work_.test(id)) { ++idle; continue; }
            bool byte_blocked = false;
            const auto serviced = service(id,1,&remaining,&byte_blocked);
            commands += serviced;
            work_.set(id,has_cq_work(id));
            if (byte_blocked) {
                // Do not let smaller requests repeatedly bypass this head.
                // Resume its CQ/SQ first with the full next-slice budget.
                next_completion_ = id;
                break;
            }
            idle = serviced ? 0 : idle + 1;
        }
        if (commands) {
            ++evidence_.io_service_slices;
            evidence_.io_service_max_commands =
                std::max(evidence_.io_service_max_commands,std::uint64_t(commands));
            const auto bytes = io_service_byte_budget - remaining;
            evidence_.io_service_requested_bytes += bytes;
            evidence_.io_service_max_bytes = std::max(evidence_.io_service_max_bytes,std::uint64_t(bytes));
            signal_interrupt();
        }
        return commands;
    }

    void reset() noexcept {
        cc_ = mask_ = aqa_ = 0;
        asq_ = acq_ = 0;
        ready_ = failed_ = shutdown_complete_ = false;
        reset_queues();
        cooperative_io_ = false;
        pci_command_ = msi_address_low_ = msi_address_high_ = msi_data_ = 0;
        bar_ = PciMemoryBar<bar_bytes>(initial_bar);
        msi_enabled_ = false;
        msix_ = {};
        pcie_.reset();
        evidence_ = {};
        feature_history_ = {};
    }

private:
    static constexpr unsigned submission_bytes = 64, completion_bytes = 16;
    struct SubmissionQueue {
        std::uint64_t address = 0;
        unsigned size = 0, head = 0, tail = 0, completion_id = 0;
        std::bitset<max_entries> aborted;
        unsigned pending() const noexcept { return size ? distance(head,tail,size) : 0; }
    };
    struct CompletionQueue {
        std::uint64_t address = 0;
        unsigned size = 0, head = 0, tail = 0, pending = 0;
        unsigned next_submission = 1, interrupt_vector = 0;
        bool phase = true, interrupt = false, notification_pending = false;
    };
    std::array<BlockDisk*,2> disks_;
    std::array<std::uint16_t,2> error_recovery_tler_{};
    Access access_;
    ReadRam read_ram_;
    WriteRam write_ram_;
    Interrupt interrupt_;
    DmaReference reference_;
    ReadSeedPage seed_page_;
    DmaRange dma_range_;
    ReadRepeatingPage repeated_;
    DmaDigestProvider digest_provider_;
    AssignRam assign_ram_;
    mundo_x::state::Authority* authority_ = nullptr;
    std::uint64_t ram_authority_ = 0;
    std::function<std::uint64_t()> instant_;
    PrimeStorageTrace storage_trace_;
    std::vector<std::uint8_t> buffer_;
    std::array<SubmissionQueue,max_io_queues + 1> submissions_{};
    std::array<CompletionQueue,max_io_queues + 1> completions_{};
    unsigned io_submission_limit_ = 1, io_completion_limit_ = 1, next_completion_ = 1;
    std::bitset<max_io_queues + 1> work_;
    bool io_queues_created_ = false, cooperative_io_ = false;
    mutable Evidence evidence_{};
    FeatureHistory feature_history_;
    std::uint64_t asq_ = 0, acq_ = 0;
    PciMemoryBar<bar_bytes> bar_{initial_bar};
    std::uint32_t aqa_ = 0, cc_ = 0, mask_ = 0;
    std::uint32_t pci_command_ = 0, msi_address_low_ = 0, msi_address_high_ = 0, msi_data_ = 0;
    QssdNvmeMsix msix_;
    PcieEndpoint pcie_{4};
    std::optional<std::uint16_t> async_request_, aborted_request_;
    std::uint8_t power_workload_hint_ = 0;
    static constexpr unsigned composite_kelvin = 300, default_over_kelvin = 0x157;
    std::uint32_t arbitration_ = 0;
    std::uint16_t coalescing_ = 0, over_kelvin_ = default_over_kelvin, under_kelvin_ = 0;
    std::uint8_t smart_enables_ = 0;
    std::bitset<QssdNvmeMsix::vectors> coalescing_disabled_;
    bool temperature_event_pending_ = false, smart_event_masked_ = false;
    bool ready_ = false, failed_ = false, shutdown_complete_ = false, msi_enabled_ = false;

    static unsigned distance(unsigned head,unsigned tail,unsigned size) noexcept {
        return (tail + size - head) % size;
    }
    bool dma_ready() const noexcept {
        return ready_ && !failed_ && !shutdown_complete_ && (pci_command_ & 4);
    }
    unsigned io_queue_depth() const noexcept {
        unsigned depth = 0;
        for (unsigned id = 1; id <= max_io_queues; ++id)
            depth += submissions_[id].pending() + completions_[id].pending;
        return depth;
    }
    void reset_queues() noexcept {
        power_workload_hint_ = 0;
        error_recovery_tler_.fill(0);
        submissions_ = {};
        completions_ = {};
        msix_.clear_pending();
        work_.reset();
        io_submission_limit_ = io_completion_limit_ = next_completion_ = 1;
        io_queues_created_ = false;
        arbitration_ = coalescing_ = smart_enables_ = 0;
        coalescing_disabled_.reset();
        over_kelvin_ = default_over_kelvin;
        under_kelvin_ = 0;
        temperature_event_pending_ = smart_event_masked_ = false;
        async_request_.reset();
        aborted_request_.reset();
    }

    static std::uint32_t value_mask(unsigned width) noexcept { return UINT32_MAX >> (32 - width * 8); }
    static std::uint32_t extract(std::uint32_t value, std::uint64_t off, unsigned width) noexcept {
        return (value >> ((off & 3) * 8)) & value_mask(width);
    }
    static std::uint32_t merge(std::uint32_t old, unsigned off, unsigned width, std::uint32_t next) noexcept {
        const auto shift = (off & 3) * 8, mask = value_mask(width);
        return (old & ~(mask << shift)) | ((next & mask) << shift);
    }
    static std::uint64_t get(const std::uint8_t* p, unsigned n) noexcept {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < n; ++i) value |= std::uint64_t(p[i]) << (8 * i);
        return value;
    }
    static void put(std::uint8_t* p, std::uint64_t value, unsigned n) noexcept {
        for (unsigned i = 0; i < n; ++i) p[i] = std::uint8_t(value >> (8 * i));
    }

    bool read_dma(std::uint64_t address,std::uint8_t* target,std::size_t bytes) {
        const auto plan = pcie_.plan_read(address,bytes);
        if (!plan.valid || !read_ram_(address,target,bytes)) return false;
        pcie_.record_read(plan);
        ++evidence_.dma_read_calls;
        evidence_.dma_read_bytes += bytes;
        return true;
    }
    bool write_dma(std::uint64_t address,const std::uint8_t* source,std::size_t bytes) {
        const auto plan = pcie_.plan_write(address,bytes);
        if (!plan.valid || !write_ram_(address,source,bytes)) return false;
        pcie_.record_write(plan);
        ++evidence_.dma_write_calls;
        evidence_.dma_write_bytes += bytes;
        return true;
    }

    std::uint32_t reg(std::uint64_t offset) const noexcept {
        switch (offset) {
        case 0x00: return (1U << 24) | (1U << 16) | (max_entries - 1);
        case 0x04: return 1U << 5; // NVM command set.
        case 0x08: return 0x00010300;
        case 0x0c: case 0x10: return mask_;
        case 0x14: return cc_;
        case 0x1c: return unsigned(ready_) | (failed_ ? 2U : 0) | (shutdown_complete_ ? 8U : 0);
        case 0x24: return aqa_;
        case 0x28: return static_cast<std::uint32_t>(asq_);
        case 0x2c: return static_cast<std::uint32_t>(asq_ >> 32);
        case 0x30: return static_cast<std::uint32_t>(acq_);
        case 0x34: return static_cast<std::uint32_t>(acq_ >> 32);
        default: return 0;
        }
    }

    static bool page_pointer(std::uint64_t address) noexcept {
        return address && !(address & (page - 1)) && address <= UINT64_MAX - page;
    }

    void fail(const char* reason) noexcept {
        failed_ = true;
        evidence_.last_fault = reason;
    }

    void reject_enable(const char* reason) noexcept {
        ++evidence_.enable_rejections;
        fail(reason);
        emit_prime_storage_trace(storage_trace_,{"nvme",reason,0,UINT32_MAX,{}, {},true});
    }

    void configure(std::uint32_t cc) {
        if ((cc_ & 1) && (cc & 1)) cc = (cc & ~0x3ff0U) | (cc_ & 0x3ff0U);
        cc_ = cc;
        if (!(cc & 1)) {
            ready_ = failed_ = shutdown_complete_ = false;
            reset_queues();
            return;
        }
        if (failed_ || shutdown_complete_) return;
        if (ready_) {
            apply_shutdown_notification();
            return;
        }
        ++evidence_.enable_attempts;
        const auto sq_size = (aqa_ & 4095) + 1, cq_size = ((aqa_ >> 16) & 4095) + 1;
        if (cc & 0x3ff0) return reject_enable("unsupported_cc_configuration");
        if (sq_size < 2 || cq_size < 2) return reject_enable("invalid_admin_queue_depth");
        const auto sq_bytes = sq_size * submission_bytes, cq_bytes = cq_size * completion_bytes;
        if (!page_pointer(asq_) || !page_pointer(acq_) || asq_ > UINT64_MAX - sq_bytes ||
            acq_ > UINT64_MAX - cq_bytes || (asq_ < acq_ + cq_bytes && acq_ < asq_ + sq_bytes))
            return reject_enable("invalid_admin_queue_addresses");
        // Admin entries have fixed sizes. Hosts can select I/O entry sizes after Identify Controller.
        submissions_[0].address = asq_;
        submissions_[0].size = sq_size;
        completions_[0].address = acq_;
        completions_[0].size = cq_size;
        completions_[0].interrupt = true;
        ready_ = true;
        apply_shutdown_notification();
    }

    void apply_shutdown_notification() {
        constexpr auto normal = 1U << 14, abrupt = 2U << 14;
        const auto notification = cc_ & (normal | abrupt);
        if (notification == normal) {
            for (unsigned i = 0; i < disks_.size(); ++i) {
                if (disks_[i] && flush(i)) {
                    fail("normal_shutdown_flush");
                    return;
                }
            }
        }
        if (notification == normal || notification == abrupt) shutdown_complete_ = true;
    }

    bool accepts_interrupt_vector(unsigned vector) const noexcept {
        return vector == 0 || (msix_.enabled() && vector < QssdNvmeMsix::vectors);
    }

    void signal_interrupt() {
        if (!interrupt_ || shutdown_complete_ || !(pci_command_ & 4U)) return;
        // Keep one transport active even if software mistakenly enables both paths.
        if (msix_.enabled()) {
            for (auto& queue : completions_) {
                if (!queue.notification_pending) continue;
                msix_.raise(queue.interrupt_vector);
                queue.notification_pending = false;
            }
            msix_.deliver(interrupt_);
            return;
        }
        if (!msi_enabled_ || (mask_ & 1)) return;
        const auto pending = [](const auto& queue) { return queue.notification_pending; };
        if (!std::any_of(completions_.begin(),completions_.end(),pending)) return;
        const auto address = (std::uint64_t(msi_address_high_) << 32) | msi_address_low_;
        if (interrupt_(address,static_cast<std::uint16_t>(msi_data_)))
            for (auto& queue : completions_) queue.notification_pending = false;
    }

    bool read_prp_list(std::uint64_t address,std::uint8_t* data,std::size_t entries) {
        if (!address || (address & 7U) || address > UINT64_MAX - page) return false;
        const auto available = (page - (address & (page - 1))) / 8;
        const auto here = entries <= available ? entries : available - 1;
        if (here && !read_dma(address,data,here * 8)) return false;
        if (here == entries) return true;
        std::array<std::uint8_t,8> link{};
        if (!read_dma(address + here * 8,link.data(),link.size())) return false;
        const auto next = get(link.data(),8);
        // Even the largest transfer fits within one aligned list page.
        return page_pointer(next) && read_dma(next,data + here * 8,(entries - here) * 8);
    }

    template <class Visit>
    bool visit_prps(std::uint64_t first,std::uint64_t next,std::size_t size,bool merge,Visit visit) {
        if (!first || (first & 3) || first > UINT64_MAX - page || size > max_transfer) return false;
        const auto start = std::min<std::size_t>(size, page - (first & (page - 1)));
        const auto left = size - start;
        const auto pages = (left + page - 1) / page;
#if REVERSE_WINDOWS_NVME_PRP_SCRATCH
        // Small commands have no PRP list and need no scratch initialization.
        // Preserve the original initialized bulk-list path: removing that
        // clear had no consistent native bulk gain in the controlled run.
        std::array<std::uint8_t, (max_transfer / page) * 8> prps;
        if (pages > 1) prps.fill(0);
#else
        std::array<std::uint8_t, (max_transfer / page) * 8> prps{};
#endif
        if (pages == 1 && !page_pointer(next)) return false;
        if (pages > 1) {
            if (!read_prp_list(next,prps.data(),pages)) return false;
            for (unsigned i = 0; i < pages; ++i) if (!page_pointer(get(prps.data() + i * 8, 8))) return false;
        }
        auto span_address = first;
        std::size_t span_start = 0, span_bytes = start;
        for (std::size_t i = 0, done = 0; done < left; ++i) {
            const auto n = std::min<std::size_t>(page,left - done);
            const auto address = pages > 1 ? get(prps.data() + i * 8,8) : next;
            if (merge && address == span_address + span_bytes) {
                span_bytes += n;
            } else {
                if (!visit(span_address,span_bytes,span_start)) return false;
                span_address = address;
                span_start = start + done;
                span_bytes = n;
            }
            done += n;
        }
        return visit(span_address,span_bytes,span_start);
    }
    bool copy_to_prps(std::uint64_t first,std::uint64_t next,const std::uint8_t* source,std::size_t size,
                      std::optional<std::uint64_t> disk_offset = std::nullopt) {
        return visit_prps(first,next,size,true,
                          [&](std::uint64_t address,std::size_t count,std::size_t at) {
            const auto* data = source + at;
            if (!reference_ || !disk_offset) return write_dma(address,data,count);
            // Provenance stays page-bounded even when the byte copy is coalesced.
            // A full-span RAM check is required; otherwise retain the original
            // page-copy/reference order, including the first failing fragment.
            const auto first_bytes = std::min<std::size_t>(count,page - (address & (page - 1)));
            const bool multiple = count > first_bytes;
            const bool combined = multiple && dma_range_ && dma_range_(address,count);
            if (combined) {
                if (!write_dma(address,data,count)) return false;
                ++evidence_.reference_dma_merged_spans;
            } else if (multiple) {
                ++evidence_.reference_dma_fallbacks;
            }
            for (std::size_t done = 0; done < count;) {
                const auto here = address + done;
                const auto bytes = std::min<std::size_t>(count - done,page - (here & (page - 1)));
                if (!combined && !write_dma(here,data + done,bytes)) return false;
                reference_(here,*disk_offset + at + done,data + done,bytes);
                if (combined) ++evidence_.reference_dma_merged_pages;
                done += bytes;
            }
            return true;
        });
    }

    static constexpr std::array<std::uint8_t,8> firmware_revision{'0','.','1',' ',' ',' ',' ',' '};

    unsigned identify(const std::uint8_t* cmd) {
        auto* data = buffer_.data();
        std::fill_n(data, page, 0);
        const auto ns = get(cmd + 4, 4);
        const auto cns = cmd[40];
        if (cns == 1) {
            put(data, 0x5257, 2); put(data + 2, 0x5257, 2);
            std::fill(data + 4, data + 72, ' ');
            constexpr char serial[] = "PRIME-QSSD-000000001";
            constexpr char model[] = "REVERSE QSSD NVMe";
            std::memcpy(data + 4,serial,sizeof(serial) - 1);
            std::memcpy(data + 24,model,sizeof(model) - 1);
            std::copy(firmware_revision.begin(),firmware_revision.end(),data + 64);
            data[77] = mdts;
            put(data + 78, 1, 2);
            put(data + 80, 0x00010300, 4);
            data[256] = 1; // Security Send and Receive admin commands.
            data[260] = 0x03; // One read-only firmware slot.
            data[261] = 1U << 2; // Supports log page offsets and the extended dword count.
            data[512] = 0x66; data[513] = 0x44;
            put(data + 516,disks_[1] ? 2 : 1,4);
            put(data + 525,0,1); // Writes are durable on completion.
            constexpr char name[] = "nqn.2026-01.local.reverse:prime-qssd";
            std::memcpy(data + 768,name,sizeof(name) - 1);
        } else if (cns == 0 && ns >= 1 && ns <= disks_.size() && disks_[ns - 1]) {
            for (unsigned offset : {0U,8U,16U}) put(data + offset,disks_[ns - 1]->sectors(),8);
            data[99] = access_ == Access::ReadOnly;
            const auto eui = namespace_eui64(static_cast<unsigned>(ns));
            std::copy(eui.begin(),eui.end(),data + 120);
            data[130] = 9; // 512-byte format
        } else if (cns == 2) {
            unsigned pos = 0;
            for (unsigned i = 0; i < disks_.size(); ++i)
                if (disks_[i] && i+1 > ns) { put(data + pos,i+1,4); pos += 4; }
        } else if (cns == 3 && ns >= 1 && ns <= disks_.size() && disks_[ns - 1]) {
            data[0] = 1; data[1] = 8; // EUI-64 descriptor.
            const auto eui = namespace_eui64(static_cast<unsigned>(ns));
            std::copy(eui.begin(),eui.end(),data + 4);
        } else return 0x0b;
        return copy_to_prps(get(cmd + 24, 8), get(cmd + 32, 8), data, page) ? 0 : 4;
    }

    unsigned error_recovery(const std::uint8_t* cmd,std::uint32_t cdw10,std::uint32_t cdw11,
                            std::uint32_t& result) {
        const auto nsid = get(cmd + 4,4);
        const bool set = cmd[0] == 0x09;
        if (set && (cdw10 & (1U << 31))) return 0x10d; // Volatile feature, SV unsupported.
        if (cdw10 != 5 || (!set && cdw11)) return 2;
        const bool broadcast = nsid == UINT32_MAX && set;
        if (!broadcast && (!nsid || nsid > disks_.size() || !disks_[nsid - 1])) return 0x0b;
        if (!set) {
            result = error_recovery_tler_[nsid - 1];
            return 0;
        }
        // NSFEAT.DAE=0. Only the 16-bit timeout in 100 ms units is supported.
        // The synchronous backend returns its first error without retrying.
        if (cdw11 > UINT16_MAX) return 2;
        if (broadcast) error_recovery_tler_.fill(static_cast<std::uint16_t>(cdw11));
        else error_recovery_tler_[nsid - 1] = static_cast<std::uint16_t>(cdw11);
        return 0;
    }

    bool queue_range_available(std::uint64_t address,unsigned bytes) const noexcept {
        if (!page_pointer(address) || address > UINT64_MAX - bytes) return false;
        const auto overlaps = [&](std::uint64_t other,unsigned size) {
            return size && address < other + size && other < address + bytes;
        };
        for (const auto& sq : submissions_)
            if (overlaps(sq.address,sq.size * submission_bytes)) return false;
        for (const auto& cq : completions_)
            if (overlaps(cq.address,cq.size * completion_bytes)) return false;
        return true;
    }

    unsigned create_io_queue(bool completion,unsigned id,unsigned depth,std::uint32_t flags,std::uint64_t address) {
        if (!id || id > (completion ? io_completion_limit_ : io_submission_limit_)) return 0x101;
        if (completion ? completions_[id].size : submissions_[id].size) return 0x101;
        if (depth < 2 || depth > max_entries) return 0x102;
        const auto entry_size = completion ? completion_bytes : submission_bytes;
        if (((cc_ >> (completion ? 20 : 16)) & 15U) != (completion ? 4U : 6U) ||
            !(flags & 1U) || !queue_range_available(address,depth * entry_size)) return 2;
        const auto associated = flags >> 16;
        if (completion) {
            if (!accepts_interrupt_vector(associated)) return 0x108;
            if (flags & 0xfffcU) return 2;
            auto& cq = completions_[id];
            cq.address = address;
            cq.size = depth;
            cq.interrupt_vector = associated;
            cq.interrupt = (flags & 2U) != 0;
        } else {
            if (!associated || associated > io_completion_limit_ || !completions_[associated].size) return 0x100;
            if (flags & 0xfff8U) return 2;
            auto& sq = submissions_[id];
            sq.address = address;
            sq.size = depth;
            sq.completion_id = associated;
        }
        io_queues_created_ = true;
        return 0;
    }

    bool abort_io(unsigned id,unsigned cid) {
        if (!id || id > io_submission_limit_) return false;
        auto& sq = submissions_[id];
        for (auto slot = sq.head; slot != sq.tail; slot = (slot + 1) % sq.size) {
            std::array<std::uint8_t,4> header{};
            if (!read_dma(sq.address + slot * submission_bytes,header.data(),header.size())) return false;
            if (get(header.data() + 2,2) != cid) continue;
            sq.aborted.set(slot);
            return true;
        }
        return false;
    }

    unsigned power_management(bool set, std::uint32_t cdw11, std::uint32_t& result) {
        if (!set) {
            if (cdw11 != 0) return 2;
            result = power_workload_hint_;
            return 0;
        }
        const auto power_state = cdw11 & 0x1fU;
        const auto hint = (cdw11 >> 5) & 7U;
        if (power_state != 0 || hint > 2 || (cdw11 >> 8) != 0) return 2;
        // NPSS is zero. WH is a volatile host hint in bits 7:5, independent of PS0.
        power_workload_hint_ = static_cast<std::uint8_t>(hint << 5);
        return 0;
    }

    bool temperature_warning() const noexcept {
        return composite_kelvin >= over_kelvin_ || composite_kelvin <= under_kelvin_;
    }

    // NVMe 1.3 §§5.21.1 and 7.5. CAP.AMS exposes Round Robin only; the
    // service loop rearbitrates after one command, within every AB limit.
    // Interrupt requests are forwarded at the existing service boundary.
    // THR/TIME are host preferences, never an additional guest wake delay.
    unsigned controller_feature(const std::uint8_t* cmd, std::uint32_t cdw10,
                              std::uint32_t cdw11, std::uint32_t& result) {
        const bool set = cmd[0] == 0x09;
        const auto nsid = get(cmd + 4,4);
        if (nsid && nsid != UINT32_MAX) {
            if (nsid > disks_.size() || !disks_[nsid - 1]) return 0x0b;
            if (set) return 0x10f; // Feature Identifier Not Namespace Specific.
        }
        if (set && (cdw10 & (1U << 31))) return 0x10d; // Feature Identifier Not Saveable.
        if (cdw10 & ~0xffU) return 2; // ONCS[4]=0: no Select field.
        switch (cdw10) {
        case 1:
            if (set) {
                if (cdw11 & 0xf8U) return 2;
                arbitration_ = cdw11; // Weights only apply if WRR is selected.
            } else result = arbitration_;
            break;
        case 2:
            return power_management(set,cdw11,result);
        case 4: {
            const auto sensor = (cdw11 >> 16) & 15, type = (cdw11 >> 20) & 3;
            if ((cdw11 >> 22) || type > 1 || (sensor && !(set && sensor == 15))) return 2;
            auto& threshold = type ? under_kelvin_ : over_kelvin_;
            if (set) {
                const bool was_warning = temperature_warning();
                threshold = static_cast<std::uint16_t>(cdw11);
                if (!was_warning && temperature_warning() && (smart_enables_ & 2) && !smart_event_masked_)
                    temperature_event_pending_ = true;
            } else result = threshold;
            break;
        }
        case 7:
            if (set) {
                if (io_queues_created_) return 0x0c;
                if ((cdw11 & 0xffffU) == 0xffffU || (cdw11 >> 16) == 0xffffU) return 2;
                io_submission_limit_ = std::min(max_io_queues,(cdw11 & 0xffffU) + 1);
                io_completion_limit_ = std::min(max_io_queues,(cdw11 >> 16) + 1);
            }
            result = ((io_completion_limit_ - 1) << 16) | (io_submission_limit_ - 1);
            break;
        case 8:
            if (set) {
                if (cdw11 >> 16) return 2;
                coalescing_ = static_cast<std::uint16_t>(cdw11);
            } else result = coalescing_;
            break;
        case 9: {
            const auto vector = cdw11 & 0xffffU;
            if ((set ? cdw11 >> 17 : cdw11 >> 16) || !accepts_interrupt_vector(vector) ||
                !std::any_of(completions_.begin()+1,completions_.end(),[&](const auto& cq) {
                    return cq.size && cq.interrupt && cq.interrupt_vector == vector;
                })) return 2;
            if (set) coalescing_disabled_.set(vector,(cdw11 >> 16) & 1U);
            else result = vector | (std::uint32_t(coalescing_disabled_.test(vector)) << 16);
            break;
        }
        case 0x0b:
            if (set) {
                // OAES and controller telemetry are absent. Enable only SMART
                // critical warnings; reserved warning bits never generate events.
                if (cdw11 >> 8) return 2;
                const auto previous = smart_enables_;
                smart_enables_ = static_cast<std::uint8_t>(cdw11);
                if (!(smart_enables_ & 2)) temperature_event_pending_ = false;
                else if (!(previous & 2) && temperature_warning() && !smart_event_masked_)
                    temperature_event_pending_ = true;
            } else result = smart_enables_;
            break;
        }
        return 0;
    }

    unsigned admin(const std::uint8_t* cmd, std::uint32_t& result) {
        const auto cdw10 = static_cast<std::uint32_t>(get(cmd + 40, 4));
        const auto cdw11 = static_cast<std::uint32_t>(get(cmd + 44, 4));
        const auto id = cdw10 & 0xffff, depth = (cdw10 >> 16) + 1;
        const auto address = get(cmd + 24, 8);
        switch (cmd[0]) {
        case 0x06: return identify(cmd);
        case 0x02: return log_page(cmd);
        case 0x81: return 2; // The advertised discovery protocol accepts reads only.
        case 0x82: return receive_security(cmd);
        case 0x05: return create_io_queue(true,id,depth,cdw11,address);
        case 0x01: return create_io_queue(false,id,depth,cdw11,address);
        case 0x00:
            if (!id || id > io_submission_limit_ || !submissions_[id].size) return 0x101;
            submissions_[id] = {};
            return 0;
        case 0x04:
            if (!id || id > io_completion_limit_ || !completions_[id].size) return 0x101;
            for (const auto& sq : submissions_)
                if (sq.completion_id == id) return 0x10c;
            completions_[id] = {};
            work_.reset(id);
            return 0;
        case 0x08:
            if (!id && async_request_ && *async_request_ == (cdw10 >> 16)) {
                aborted_request_ = async_request_;
                async_request_.reset();
                return 0;
            }
            result = !abort_io(id,cdw10 >> 16);
            return 0;
        case 0x0c: return 0x105; // AERL=0 permits one outstanding request.
        case 0x09: case 0x0a:
            switch (cdw10 & 255) {
            case 1: case 2: case 4: case 7: case 8: case 9: case 0x0b:
                return controller_feature(cmd,cdw10,cdw11,result);
            case 5: return error_recovery(cmd,cdw10,cdw11,result);
            case 6: return 2; // Identify Controller.VWC=0: the QSSD commits before completion.
            case 0xd0: {
                if (cmd[0] != 0x0a || cdw10 != 0xd0 || get(cmd + 4, 4) || !address) return 2;
                // Windows device polling configuration v1.0. Zero overrides use the guest's defaults.
                constexpr std::array<std::uint8_t,12> configuration{0,1};
                if (!copy_to_prps(address,get(cmd + 32,8),configuration.data(),configuration.size())) return 4;
                result = 0x4e504345; // ECPN signature in the completion result.
                return 0;
            }
            default: return 2;
            }
        default: return 1;
        }
    }

    unsigned io(const std::uint8_t* cmd) {
        const auto ns = get(cmd + 4,4);
        if (cmd[0] == 0 && ns == UINT32_MAX) {
            for (unsigned i = 0; i < disks_.size(); ++i) {
                if (disks_[i] && flush(i)) return 4;
            }
            return 0;
        }
        if (!ns || ns > disks_.size() || !disks_[ns - 1]) return 0x0b;
        const auto index = ns - 1;
        auto& disk = *disks_[index];
        if (cmd[0] == 0) return flush(index);
        if (cmd[0] == 1 && access_ == Access::ReadOnly) return 0x20;
        if (cmd[0] != 1 && cmd[0] != 2) return 1;
        const auto lba = get(cmd + 40, 8);
        const auto count = get(cmd + 48, 2) + 1;
        if (count > max_transfer / 512 || lba >= disk.sectors() || count > disk.sectors() - lba) return 0x80;
        const auto length = count * 512;
        const auto prp1 = get(cmd + 24,8), prp2 = get(cmd + 32,8);
        if (cmd[0] == 1) {
            BlockDisk::SeedHints hints;
            std::shared_ptr<const RepeatingPage> repeat;
            const bool collect = disk.accepts_seed_hints() && seed_page_ && !(lba % (page/512)) && !(length % page);
            if (!visit_prps(prp1,prp2,length,true,[&](auto address,auto size,auto offset) {
                // visit_prps has already validated the complete PRP list.
                // A single contiguous payload is required. Fragmented data
                // stays on the ordinary path, with no second descriptor read.
                if (offset==0 && size==length && repeated_ && !(address%page) && !(size%page) &&
                    !(lba%(page/512)) && disk.accepts_repeated_page()) {
                    const auto plan=pcie_.plan_read(address,size);
                    if (!plan.valid || (dma_range_ && !dma_range_(address,size))) return false;
                    repeat=repeated_(address,size);
                    if (repeat) {
                        pcie_.record_read(plan);
                        ++evidence_.dma_read_calls;
                        evidence_.dma_read_bytes+=size;
                        return true;
                    }
                }
                if (!read_dma(address,buffer_.data() + offset,size)) return false;
                if (collect) collect_seed_hints(seed_page_,evidence_.seed_hints,address,buffer_.data()+offset,size,
                                               lba*512+offset,offset,hints);
                return true;
            })) return 4;
            const bool committed = repeat ? disk.write_repeated(lba*512,length,*repeat)
                : disk.write_captured(lba*512,length,buffer_.data(),&hints,
                                      digest_provider_?digest_provider_(length):nullptr);
            if (!committed) return 4;
            evidence_.written_sectors[index] += count;
            return 0;
        }
        const auto origin = access_ == Access::ReadOnly ? std::optional<std::uint64_t>(lba * 512) : std::nullopt;
        if (!(assign_ram_ && transfer_by_rule(disk,lba * 512,length,prp1,prp2)) &&
            (!disk.read_bytes(lba * 512,buffer_.data(),length) ||
             !copy_to_prps(prp1,prp2,buffer_.data(),length,origin))) return 4;
        ++evidence_.reads;
        evidence_.bytes += length;
        evidence_.read_sectors[index] += count;
        return 0;
    }
    // false: the canonical read runs and stores every byte, whatever a
    // partial publication may have left in the buffers.
    bool transfer_by_rule(BlockDisk& disk,std::uint64_t offset,std::size_t length,
                          std::uint64_t prp1,std::uint64_t prp2) {
        using namespace mundo_x::state;
        const auto rule = disk.describe(offset,length);
        if (!rule) { ++evidence_.rule_undescribed; return false; }
        struct Target { std::uint64_t address; std::size_t bytes, at; };
        std::vector<Target> targets;
        Transformation t;
        t.law = Law::StorageToMemory;
        t.instant = instant_ ? instant_() : 0;
        // Resolving by rule touches the rule; the canonical route produces
        // every byte from the disk and stores every byte in RAM.
        t.cost = rule->metadata_bytes();
        t.canonical_cost = 2 * std::uint64_t(length);
        const bool addressed = visit_prps(prp1,prp2,length,true,
                                          [&](std::uint64_t address,std::size_t count,std::size_t at) {
            if (!pcie_.plan_write(address,count).valid || (dma_range_ && !dma_range_(address,count))) return false;
            targets.push_back({address,count,at});
            t.writes.push_back({Component::Memory,ram_authority_,address,count});
            return true;
        });
        if (!addressed) { ++evidence_.rule_unpublished; return false; }
        if (const auto source = disk.immutable_source())
            t.reads.push_back({Component::Storage,source->authority(),offset,length});
        t.publish = [&] {
            for (const auto& target : targets)
                if (!assign_ram_(target.address,rule->slice(target.at,target.bytes))) return false;
            return true;
        };
        const auto outcome = authority_ ? authority_->resolve(t)
                                        : (t.publish() ? Outcome::Published : Outcome::Failed);
        if (outcome != Outcome::Published) { ++evidence_.rule_unpublished; return false; }
        ++evidence_.rule_reads;
        evidence_.rule_read_bytes += length;
        evidence_.rule_read_spans += targets.size();
        return true;
    }
    unsigned flush(unsigned index) {
        if (access_ == Access::ReadWrite && !disks_[index]->flush()) return 4;
        ++evidence_.flushes[index];
        return 0;
    }
    static PrimeStorageTraceEvent::NvmeSecurityRequest security_request(const std::uint8_t* cmd) noexcept {
        const auto fields = get(cmd + 40,4);
        return {static_cast<std::uint32_t>(get(cmd + 4,4)),static_cast<std::uint32_t>(get(cmd + 44,4)),
                static_cast<std::uint16_t>(fields >> 8),static_cast<std::uint8_t>(fields >> 24),
                static_cast<std::uint8_t>(fields)};
    }
    unsigned receive_security(const std::uint8_t* cmd) {
        const auto request = security_request(cmd);
        if (request.namespace_id || request.nvme_specific || request.bytes > buffer_.size()) return 2;
        const auto response = qssd_storage_security::receive(request.protocol,request.page);
        if (!response) return 2;
        if (!request.bytes) return 0;
        response->project(buffer_.data(),request.bytes);
        return copy_to_prps(get(cmd + 24,8),get(cmd + 32,8),buffer_.data(),request.bytes) ? 0 : 4;
    }
    static PrimeStorageTraceEvent::NvmeLogRequest log_request(const std::uint8_t* cmd) noexcept {
        const auto cdw10 = get(cmd + 40,4), cdw11 = get(cmd + 44,4);
        const auto dwords = ((cdw11 & 0xffff) << 16) | (cdw10 >> 16);
        return {cmd[40],(dwords + 1) * 4,get(cmd + 48,8),
                static_cast<std::uint32_t>(get(cmd + 4,4)),cmd[1]};
    }
    unsigned log_page(const std::uint8_t* cmd) {
        const auto request = log_request(cmd);
        std::array<std::uint8_t,512> log{};
        // ELPE is zero, so the error log contains one 64-byte entry.
        const auto log_size = request.lid == 1 ? 64U : log.size();
        if (request.lid < 1 || request.lid > 3 || request.bytes > max_transfer ||
            request.offset > log_size || (request.offset & 3)) return 2;
        if (request.lid == 2) {
            log[0] = temperature_warning() ? 2 : 0;
            put(log.data() + 1,composite_kelvin,2);
            log[3] = 100;
            log[4] = 10;
        } else if (request.lid == 3) {
            log[0] = 1;
            std::copy(firmware_revision.begin(),firmware_revision.end(),log.data() + 8);
        }
        // An oversized request returns the available log followed by padding.
        std::fill_n(buffer_.data(),request.bytes,0);
        std::copy_n(log.data() + request.offset,std::min<std::uint64_t>(request.bytes,log_size - request.offset),
                    buffer_.data());
        if (!copy_to_prps(get(cmd + 24,8),get(cmd + 32,8),buffer_.data(),request.bytes)) return 4;
        if (request.lid == 2 && !(cmd[41] & 0x80U)) { // Clear only after successful DMA with RAE=0.
            temperature_event_pending_ = smart_event_masked_ = false;
        }
        return 0;
    }

    bool complete(CompletionQueue& cq,unsigned id,unsigned head,std::uint16_t cid,
                  unsigned status,std::uint32_t result) {
        std::array<std::uint8_t,completion_bytes> entry{};
        put(entry.data(),result,4);
        put(entry.data() + 8,head,2);
        put(entry.data() + 10,id,2);
        put(entry.data() + 12,cid,2);
        put(entry.data() + 14,(status << 1) | unsigned(cq.phase),2);
        if (!write_dma(cq.address + cq.tail * entry.size(),entry.data(),entry.size())) {
            fail("completion_queue_dma");
            return false;
        }
        cq.tail = (cq.tail + 1) % cq.size;
        if (!cq.tail) cq.phase = !cq.phase;
        ++cq.pending;
        if (cq.interrupt) cq.notification_pending = true;
        ++evidence_.commands;
        evidence_.io_completed += id != 0;
        if (status) ++evidence_.errors;
        return true;
    }

    bool service_submission(unsigned id,CompletionQueue& cq,unsigned* remaining_bytes = nullptr,
                            bool* byte_blocked = nullptr) {
        auto& sq = submissions_[id];
        const bool is_admin = id == 0;
        if (is_admin && aborted_request_) {
            const bool sent = complete(cq,id,sq.head,*aborted_request_,0x07,0);
            emit_prime_storage_trace(storage_trace_,{"nvme",sent ? "admin" : "completion-queue-dma",
                id,*aborted_request_,0x0c,sent ? std::optional<std::uint32_t>{0x07} : std::nullopt,true});
            if (sent) aborted_request_.reset();
            return sent;
        }
        if (is_admin && async_request_ && temperature_event_pending_ && !smart_event_masked_) {
            // DW0 = SMART/Health (1), temperature threshold (1), associated LID 02h.
            const auto cid = *async_request_;
            const bool sent = complete(cq,id,sq.head,cid,0,0x020101);
            emit_prime_storage_trace(storage_trace_,{"nvme",sent ? "admin" : "completion-queue-dma",
                id,cid,0x0c,sent ? std::optional<std::uint32_t>{0} : std::nullopt,!sent});
            if (sent) {
                async_request_.reset();
                temperature_event_pending_ = false;
                smart_event_masked_ = true;
            }
            return sent;
        }
        if (sq.head == sq.tail) return false;
        std::array<std::uint8_t,submission_bytes> cmd{};
        if (!read_dma(sq.address + sq.head * cmd.size(),cmd.data(),cmd.size())) {
            fail("submission_queue_dma");
            emit_prime_storage_trace(storage_trace_,{"nvme","submission-queue-dma",id,UINT32_MAX,{}, {},true});
            return false;
        }
        const auto slot = sq.head;
        const auto next = (slot + 1) % sq.size;
        const auto cid = static_cast<std::uint16_t>(get(cmd.data() + 2,2));
        const bool format_valid = !(cmd[1] & 0xc3);
        if (format_valid && is_admin && cmd[0] == 0x0c && !async_request_) {
            ++evidence_.admin_received;
            sq.head = next;
            async_request_ = cid;
            emit_prime_storage_trace(storage_trace_,{"nvme","admin-pending",id,cid,cmd[0],{},false});
            return true;
        }
        std::uint32_t result = 0;
        const bool windows_polling = is_admin && cmd[0] == 0x0a && cmd[40] == 0xd0;
        const bool aborted = !is_admin && sq.aborted.test(slot);
        if (remaining_bytes && !is_admin && !aborted && format_valid && (cmd[0] == 1 || cmd[0] == 2)) {
            const auto requested = (get(cmd.data() + 48,2) + 1) * 512;
            // Oversized commands fail validation without moving a payload.
            if (requested <= max_transfer) {
                if (requested > *remaining_bytes) {
                    if (byte_blocked) *byte_blocked = true;
                    return false;
                }
                *remaining_bytes -= static_cast<unsigned>(requested);
            }
        }
        unsigned status = 2;
        if (aborted) status = 0x07;
        else if (format_valid) status = is_admin ? admin(cmd.data(),result) : io(cmd.data());
        const bool sent = complete(cq,id,next,cid,status,result);
        if (sent) {
            sq.head = next;
            if (aborted) sq.aborted.reset(slot);
            if (status) {
                evidence_.rejected[evidence_.rejected_total++ % evidence_.rejected.size()] = {
                    static_cast<std::uint16_t>(id), static_cast<std::uint16_t>(status), cmd[0],
                    static_cast<std::uint32_t>(get(cmd.data() + 4,4)),
                    static_cast<std::uint32_t>(get(cmd.data() + 40,4)),
                    static_cast<std::uint32_t>(get(cmd.data() + 44,4))};
            }
        }
        if (is_admin) ++evidence_.admin_received;
        else ++evidence_.io_received;
        if (windows_polling) {
            ++evidence_.windows_polling_requests;
            evidence_.windows_polling_last_status = sent ? std::optional<unsigned>{status} : std::nullopt;
            evidence_.windows_polling_last_result = sent ? result : 0;
            if (sent && !status) ++evidence_.windows_polling_successes;
        }
        const bool feature_command = is_admin && (cmd[0] == 0x09 || cmd[0] == 0x0a);
        if (feature_command) {
            feature_history_.record({
                static_cast<std::uint32_t>(get(cmd.data() + 40,4)),
                static_cast<std::uint32_t>(get(cmd.data() + 44,4)),
                static_cast<std::uint32_t>(get(cmd.data() + 4,4)),
                static_cast<std::uint16_t>(cid), cmd[0],
                sent ? std::optional<unsigned>{status} : std::nullopt,
                sent ? std::optional<std::uint32_t>{result} : std::nullopt});
        }
        if (storage_trace_) {
            const auto feature = feature_command
                ? std::optional<std::uint32_t>{cmd[40]} : std::nullopt;
            const auto log = is_admin && cmd[0] == 0x02
                ? std::optional{log_request(cmd.data())} : std::nullopt;
            PrimeStorageTraceEvent event{"nvme",
                sent ? (is_admin ? "admin" : "io") : "completion-queue-dma",id,cid,cmd[0],
                sent ? std::optional<std::uint32_t>{status} : std::nullopt,!sent || status != 0,feature,log};
            if (feature_command) event.nvme_feature = feature_history_.oldest_first(feature_history_.count - 1);
            if (is_admin && (cmd[0] == 0x81 || cmd[0] == 0x82)) event.nvme_security = security_request(cmd.data());
            if (!is_admin && (cmd[0] == 1 || cmd[0] == 2)) {
                event.nvme_io = PrimeStorageTraceEvent::NvmeIoRequest{
                    get(cmd.data() + 40,8), static_cast<std::uint32_t>(get(cmd.data() + 48,2) + 1),
                    static_cast<std::uint32_t>(get(cmd.data() + 4,4)),
                };
            }
            emit_prime_storage_trace(storage_trace_,event);
        }
        return sent;
    }

    bool has_cq_space(const CompletionQueue& cq) const noexcept {
        return dma_ready() && cq.pending + 1 < cq.size;
    }
    bool has_cq_work(unsigned id) const noexcept {
        if (!has_cq_space(completions_[id])) return false;
        for (unsigned sq = 1; sq <= io_submission_limit_; ++sq)
            if (submissions_[sq].completion_id == id && submissions_[sq].pending()) return true;
        return false;
    }

    unsigned service(unsigned completion_id,unsigned budget,unsigned* remaining_bytes = nullptr,
                     bool* byte_blocked = nullptr) {
        auto& cq = completions_[completion_id];
        unsigned serviced = 0;
        if (!completion_id) {
            while (serviced < budget && has_cq_space(cq) && service_submission(0,cq)) ++serviced;
            return serviced;
        }
        unsigned id = cq.next_submission;
        unsigned idle = 0;
        while (serviced < budget && has_cq_space(cq) && idle < io_submission_limit_) {
            const bool worked = submissions_[id].completion_id == completion_id &&
                service_submission(id,cq,remaining_bytes,byte_blocked);
            if (byte_blocked && *byte_blocked) {
                cq.next_submission = id;
                break;
            }
            id = id == io_submission_limit_ ? 1 : id + 1;
            if (worked) {
                cq.next_submission = id;
                ++serviced;
                idle = 0;
            } else {
                ++idle;
            }
        }
        return serviced;
    }

    void schedule(unsigned completion_id) {
        if (completion_id && cooperative_io_) {
            work_.set(completion_id,has_cq_work(completion_id));
            return;
        }
        if (service(completion_id,~0U)) signal_interrupt();
    }
};
using QssdNvmeInstaller = QssdNvme;

} // namespace reverse_windows
