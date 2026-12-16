#pragma once

#include "pci_memory_bar.hpp"
#include "ata_identify.hpp"
#include "block_disk.hpp"
#include "seeded_dma.hpp"
#include "prime_boot_trace.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace reverse_windows {

class QssdAhci final {
public:
    using ReadRam = std::function<bool(std::uint64_t,std::uint8_t*,std::size_t)>;
    using WriteRam = std::function<bool(std::uint64_t,const std::uint8_t*,std::size_t)>;
    using Interrupt = std::function<void(std::uint64_t,std::uint16_t)>;
    static constexpr unsigned pci_device = 5, pci_class = 0x010601, bar_bytes = 4096;
    static constexpr std::uint32_t initial_bar = 0xe1000000;

    struct Evidence {
        std::uint64_t pci_config_reads = 0, pci_config_writes = 0, bar_probes = 0;
        std::uint64_t mmio_reads = 0, mmio_writes = 0, hba_resets = 0;
        std::uint64_t commands = 0, identifies = 0, errors = 0, interrupts = 0;
        std::array<std::uint64_t,2> read_sectors{}, written_sectors{}, flushes{};
        std::uint32_t pci_command = 0, abar = 0, ghc = 0, port_map = 0, interrupt_status = 0;
        std::array<std::uint32_t,2> port_command{}, port_status{}, task_file{}, command_issue{};
        SeedDmaStats seed_hints;
    };

    QssdAhci(BlockDisk& disk,ReadRam read,WriteRam write,Interrupt irq = {},BlockDisk* secondary = nullptr,
             ReadSeedPage seed_page = {})
        : disks_{&disk,secondary},read_ram_(std::move(read)),write_ram_(std::move(write)),interrupt_(std::move(irq)),
          seed_page_(std::move(seed_page)) {
        const auto valid = [](const BlockDisk& drive) {
            return drive.sectors() && drive.bytes() % sector_bytes == 0 &&
                   drive.bytes() / sector_bytes == drive.sectors() && drive.sectors() < (1ULL << 48);
        };
        if (!read_ram_ || !write_ram_ || !valid(disk) || (secondary && !valid(*secondary)))
            throw std::invalid_argument("AHCI necesita discos LBA48 de 512 bytes y DMA válido.");
        reset();
    }

    Evidence evidence() const noexcept {
        auto current = evidence_;
        current.pci_command = pci_command_;
        current.abar = bar_.address();
        current.ghc = ghc_;
        current.port_map = port_map();
        current.interrupt_status = interrupt_status_;
        for (unsigned i = 0; i < ports_.size(); ++i) {
            current.port_command[i] = port_register(i,0x18);
            current.port_status[i] = port_register(i,0x28);
            current.task_file[i] = port_register(i,0x20);
            current.command_issue[i] = port_register(i,0x38);
        }
        return current;
    }

    void set_storage_trace(PrimeStorageTrace trace) { storage_trace_ = std::move(trace); }
    void set_digest_provider(DmaDigestProvider provider) { digest_provider_=std::move(provider); }
    void set_repeating_reader(ReadRepeatingPage reader) { repeating_reader_ = std::move(reader); }

    bool owns(std::uint64_t address) const noexcept { return claims(address,1); }
    bool claims(std::uint64_t address,std::size_t length) const noexcept {
        return (pci_command_ & 2U) && bar_.claims(address,length);
    }

    std::uint32_t config(unsigned offset,unsigned width) const noexcept {
        if (!access32(offset,width)) return UINT32_MAX;
        ++evidence_.pci_config_reads;
        std::uint32_t value = 0;
        switch (offset & ~3U) {
        case 0x00: case 0x2c: value = 0x00045257; break;
        case 0x04: value = 0x00100000 | pci_command_; break;
        case 0x08: value = (pci_class << 8) | 1; break;
        case 0x24: value = bar_.config(); break;
        case 0x34: value = 0x50; break;
        case 0x50: value = 0x00800005 | (msi_enabled_ ? 1U << 16 : 0); break;
        case 0x54: value = static_cast<std::uint32_t>(msi_address_); break;
        case 0x58: value = static_cast<std::uint32_t>(msi_address_ >> 32); break;
        case 0x5c: value = msi_data_; break;
        }
        return extract(value,offset,width);
    }

    void set_config(unsigned offset,unsigned width,std::uint32_t value) {
        if (!access32(offset,width)) return;
        ++evidence_.pci_config_writes;
        switch (offset & ~3U) {
        case 0x04:
            pci_command_ = merge(pci_command_,offset,width,value) & 0x0406;
            for (unsigned i = 0; i < disks_.size() && disks_[i]; ++i) service(i);
            break;
        case 0x24:
            if (!(pci_command_ & 2U) && bar_.write(offset,width,value)) ++evidence_.bar_probes;
            break;
        case 0x50:
            msi_enabled_ = (merge(msi_enabled_ ? 1U << 16 : 0,offset,width,value) & (1U << 16)) != 0;
            reassert();
            break;
        case 0x54: case 0x58: write_pair(msi_address_,offset - 0x54,width,value); msi_address_ &= ~3ULL; break;
        case 0x5c: msi_data_ = merge(msi_data_,offset,width,value) & 0xffff; break;
        }
    }

    std::uint64_t read_mmio(std::uint64_t address,unsigned width) const noexcept {
        if (!owns(address)) return 0;
        ++evidence_.mmio_reads;
        const unsigned offset = static_cast<unsigned>(address - bar_.address());
        if (width == 8 && !(offset & 7U)) return reg(offset) | (std::uint64_t(reg(offset + 4)) << 32);
        return access32(offset,width) ? extract(reg(offset & ~3U),offset,width) : 0;
    }

    void write_mmio(std::uint64_t address,unsigned width,std::uint64_t value) {
        if (!owns(address)) return;
        ++evidence_.mmio_writes;
        const unsigned offset = static_cast<unsigned>(address - bar_.address());
        if (offset >= 0x100 && offset < 0x100 + ports_.size() * 0x80) {
            const unsigned index = (offset - 0x100) / 0x80;
            if (disks_[index]) write_port(index,offset & 0x7fU,width,value);
            return;
        }
        if (width != 4 || (offset & 3U)) return;
        switch (offset) {
        case 0x04:
            if (value & 1U) { ++evidence_.hba_resets; reset_hba(); }
            else { ghc_ = ahci_enable | (value & global_interrupt_enable); reassert(); }
            break;
        case 0x08:
            if (interrupt_status_ & value) {
                interrupt_status_ &= ~static_cast<std::uint32_t>(value);
                message_asserted_ = false;
                reassert();
            }
            break;
        }
    }

    void reset() noexcept {
        pci_command_ = msi_data_ = 0;
        msi_address_ = 0;
        bar_ = PciMemoryBar<bar_bytes>(initial_bar);
        msi_enabled_ = false;
        evidence_ = {};
        reset_hba();
    }

private:
    static constexpr unsigned sector_bytes = 512, slots = 32;
    static constexpr unsigned start = 1U, fis_enable = 1U << 4;
    static constexpr unsigned ahci_enable = 1U << 31, global_interrupt_enable = 1U << 1;
    static constexpr unsigned d2h = 1U, pio_setup = 1U << 1, descriptor_done = 1U << 5,
        phy_change = 1U << 22, host_bus_error = 1U << 29, task_error = 1U << 30;
    static constexpr auto phy_ready_error = 1U << 16;
    static constexpr auto port_interrupt_mask = 0xfdc000ffU;
    static constexpr unsigned ready = 0x50, busy = 0x80, abort_command = 0x04, out_of_range = 0x10;
    static constexpr unsigned multiword_dma_min = 0x20, multiword_dma_max = 0x22;
    static constexpr unsigned ultra_dma_min = 0x40, default_transfer_mode = 0x46;

    struct Port {
        std::uint64_t command_list = 0, received_fis = 0;
        std::uint32_t status = 0, interrupts = 0, command = 0, control = 0, errors = 0, issued = 0;
        unsigned task_file = ready, transfer_mode = default_transfer_mode, current_slot = 0;
        bool signature_pending = true, soft_reset = false, failed = false;
    };
    struct Descriptor { std::uint64_t address; std::size_t length; bool notify; };
    struct Completion {
        unsigned error = 0, events = d2h;
        std::uint32_t bytes = 0;
        std::uint64_t lba = 0;
        bool update_lba = false, extended = false, pio_to_host = true;
    };

    std::array<BlockDisk*,2> disks_;
    ReadRam read_ram_;
    WriteRam write_ram_;
    Interrupt interrupt_;
    ReadSeedPage seed_page_;
    ReadRepeatingPage repeating_reader_;
    DmaDigestProvider digest_provider_;
    PrimeStorageTrace storage_trace_;
    std::array<Port,2> ports_{};
    PciMemoryBar<bar_bytes> bar_{initial_bar};
    std::uint32_t pci_command_ = 0, ghc_ = ahci_enable, interrupt_status_ = 0, msi_data_ = 0;
    std::uint64_t msi_address_ = 0;
    bool msi_enabled_ = false, message_asserted_ = false;
    mutable Evidence evidence_{};

    unsigned port_map() const noexcept { return disks_[1] ? 3U : 1U; }
    static bool access32(unsigned offset,unsigned width) noexcept {
        return (width == 1 || width == 2 || width == 4) && (offset & 3U) + width <= 4;
    }
    static std::uint32_t mask(unsigned width) noexcept { return UINT32_MAX >> (32 - width * 8); }
    static std::uint32_t extract(std::uint32_t value,unsigned offset,unsigned width) noexcept {
        return (value >> ((offset & 3U) * 8)) & mask(width);
    }
    static std::uint32_t merge(std::uint32_t old,unsigned offset,unsigned width,std::uint32_t value) noexcept {
        const auto shift = (offset & 3U) * 8, bits = mask(width) << shift;
        return (old & ~bits) | ((value << shift) & bits);
    }
    static void write_pair(std::uint64_t& reg,unsigned offset,unsigned width,std::uint64_t value) noexcept {
        const auto shift = (offset & 7U) * 8;
        const auto bits = (UINT64_MAX >> (64 - width * 8)) << shift;
        reg = (reg & ~bits) | ((value << shift) & bits);
    }
    static std::uint64_t get(const std::uint8_t* src,unsigned count) noexcept {
        std::uint64_t result = 0;
        for (unsigned i = 0; i < count; ++i) result |= std::uint64_t(src[i]) << (8 * i);
        return result;
    }
    static void put(std::uint8_t* dst,std::uint64_t value,unsigned count) noexcept {
        for (unsigned i = 0; i < count; ++i) dst[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }
    static bool pointer(std::uint64_t address,unsigned alignment,std::size_t bytes) noexcept {
        return address && !(address & (alignment - 1U)) && address <= UINT64_MAX - bytes;
    }
    static bool linked(const Port& port) noexcept { return !(port.control & 15U); }

    std::uint32_t reg(unsigned offset) const noexcept {
        switch (offset) {
        case 0x00: // 64-bit DMA, CLO, SATA Gen3, AHCI-only, PIO multi-block and 32 non-NCQ slots.
            return (1U << 31) | (1U << 24) | (3U << 20) | (1U << 18) |
                   (1U << 15) | ((slots - 1) << 8) | unsigned(disks_[1] != nullptr);
        case 0x04: return ghc_;
        case 0x08: return interrupt_status_;
        case 0x0c: return port_map();
        case 0x10: return 0x00010301;
        default:
            return offset >= 0x100 && offset < 0x100 + ports_.size() * 0x80 ?
                port_register((offset - 0x100) / 0x80,offset & 0x7fU) : 0U;
        }
    }

    static std::uint32_t port_interrupt_status(const Port& port) noexcept {
        return port.status | ((port.errors & phy_ready_error) ? phy_change : 0U);
    }

    std::uint32_t port_register(unsigned index,unsigned offset) const noexcept {
        if (!disks_[index]) return 0;
        const auto& p = ports_[index];
        switch (offset) {
        case 0x00: return static_cast<std::uint32_t>(p.command_list);
        case 0x04: return static_cast<std::uint32_t>(p.command_list >> 32);
        case 0x08: return static_cast<std::uint32_t>(p.received_fis);
        case 0x0c: return static_cast<std::uint32_t>(p.received_fis >> 32);
        case 0x10: return port_interrupt_status(p);
        case 0x14: return p.interrupts;
        case 0x18: return p.command | 6U | (p.current_slot << 8) |
            ((p.command & start) ? 1U << 15 : 0) | ((p.command & fis_enable) ? 1U << 14 : 0);
        case 0x20: return p.task_file;
        case 0x24: return linked(p) ? 0x00000101 : UINT32_MAX;
        case 0x28: return linked(p) ? 0x133 : unsigned((p.control & 15U) == 1U);
        case 0x2c: return p.control;
        case 0x30: return p.errors;
        case 0x38: return p.issued;
        default: return 0;
        }
    }

    void reassert() {
        for (unsigned i = 0; i < ports_.size(); ++i) {
            if (ports_[i].interrupts & port_interrupt_status(ports_[i])) interrupt_status_ |= 1U << i;
        }
        const bool send = (ghc_ & global_interrupt_enable) && interrupt_status_ && msi_enabled_ && interrupt_;
        if (send && !message_asserted_) {
            interrupt_(msi_address_,static_cast<std::uint16_t>(msi_data_));
            ++evidence_.interrupts;
        }
        message_asserted_ = send;
    }

    void reset_hba() noexcept {
        ports_ = {};
        ghc_ = ahci_enable;
        interrupt_status_ = 0;
        message_asserted_ = false;
    }

    void write_port(unsigned index,unsigned offset,unsigned width,std::uint64_t value) {
        if (!access32(offset,width) && !(width == 8 && !(offset & 7U))) return;
        auto& p = ports_[index];
        if (offset < 0x10) {
            if (offset < 8 && !(p.command & start)) {
                write_pair(p.command_list,offset,width,value);
                p.command_list &= ~1023ULL;
            } else if (offset >= 8 && !(p.command & fis_enable)) {
                write_pair(p.received_fis,offset,width,value);
                p.received_fis &= ~255ULL;
                p.signature_pending = true;
            }
            return;
        }
        if (width != 4 || (offset & 3U)) return;
        const auto word = static_cast<std::uint32_t>(value);
        switch (offset) {
        case 0x10: p.status &= ~word; reassert(); return;
        case 0x14: p.interrupts = word & port_interrupt_mask; reassert(); return;
        case 0x18:
            if ((word & 8U) && !(p.command & start)) p.task_file &= ~(busy | 8U);
            p.command = word & (start | fis_enable);
            if (!(p.command & start)) { p.issued = p.current_slot = 0; p.failed = false; }
            break;
        case 0x2c: {
            const auto was_linked = linked(p);
            p.control = word & 0xfffU;
            if (was_linked != linked(p)) p.errors |= phy_ready_error;
            if (!linked(p)) {
                p.task_file = busy;
                p.issued = 0;
                p.failed = p.soft_reset = false;
                p.transfer_mode = default_transfer_mode;
            } else if (!was_linked) {
                p.task_file = ready;
                p.signature_pending = true;
            }
            reassert();
            break;
        }
        case 0x30: p.errors &= ~word; reassert(); return;
        case 0x38: if (p.command & start) p.issued |= word; break;
        default: return;
        }
        service(index);
    }

    bool post_fis(Port& port,const std::array<std::uint8_t,20>& fis,unsigned offset) {
        return pointer(port.received_fis,256,256) && write_ram_(port.received_fis + offset,fis.data(),fis.size());
    }

    bool post_signature(Port& port) {
        const std::array<std::uint8_t,20> fis{0x34,0,ready,1,1,0,0,0,0,0,0,0,1};
        return post_fis(port,fis,0x40);
    }

    void service(unsigned index) {
        auto& p = ports_[index];
        if (!(pci_command_ & 4U) || !(p.command & fis_enable) || !linked(p)) return;
        if (p.signature_pending) {
            if (!post_signature(p)) {
                fail_host(p);
                emit_prime_storage_trace(storage_trace_,{"ahci","signature-dma",index,UINT32_MAX,{}, {},true});
                return;
            }
            p.signature_pending = false;
        }
        if (!(p.command & start) || p.failed) return;
        for (unsigned slot = 0; slot < slots && p.issued && !p.failed; ++slot) {
            if (p.issued & (1U << slot)) execute_slot(index,slot);
        }
    }

    void execute_slot(unsigned index,unsigned slot) {
        auto& port = ports_[index];
        std::optional<std::uint32_t> opcode;
        std::optional<PrimeAtaSetFeaturesTrace> set_features;
        const auto fail_slot = [&] {
            fail_host(port);
            emit_prime_storage_trace(storage_trace_,{"ahci","host-bus",index,slot,opcode,{},true,{},{},set_features});
        };
        port.current_slot = slot;
        ++evidence_.commands;
        if (!pointer(port.command_list,1024,1024)) { fail_slot(); return; }
        const auto entry = port.command_list + 32 * slot;
        std::array<std::uint8_t,32> header{};
        if (!read_ram_(entry,header.data(),header.size())) { fail_slot(); return; }
        const auto table = get(header.data() + 8,8);
        std::array<std::uint8_t,20> fis{};
        if (!pointer(table,128,128) || !read_ram_(table,fis.data(),fis.size())) { fail_slot(); return; }
        if (fis[0] == 0x27 && (fis[1] & 128U)) opcode = fis[2];
        if (storage_trace_ && opcode == 0xef) {
            set_features = PrimeAtaSetFeaturesTrace{fis[3],fis[11],fis[7],
                static_cast<std::uint16_t>(get(fis.data() + 12,2)),
                get(fis.data() + 4,3) | (get(fis.data() + 8,3) << 24)};
        }
        Completion result;
        if ((header[0] & 31U) != 5 || (header[0] & 32U) || (header[1] & 0xf0U) || fis[0] != 0x27 || (fis[1] & 15U)) {
            result.error = abort_command;
        } else if (!(fis[1] & 128U)) {
            if (fis[15] & 4U) { port.soft_reset = true; result.events = 0; }
            else if (port.soft_reset) {
                port.soft_reset = false;
                port.transfer_mode = default_transfer_mode;
                if (!post_signature(port)) { fail_slot(); return; }
                result.events = 0;
            } else { result.events = 0; }
        } else if (port.soft_reset) {
            result.error = abort_command;
        } else {
            try { result = execute_ata(index,fis,table,static_cast<unsigned>(get(header.data()+2,2)),bool(header[0] & 64U)); }
            catch (const std::exception&) { result.error = abort_command; }
        }
        std::array<std::uint8_t,4> count{};
        put(count.data(),result.bytes,4);
        if (!write_ram_(entry + 4,count.data(),count.size())) { fail_slot(); return; }
        const auto status = ready | unsigned(result.error != 0);
        port.task_file = status | (result.error << 8);
        if (result.events & pio_setup) {
            std::array<std::uint8_t,20> setup{0x5f,static_cast<std::uint8_t>(result.pio_to_host ? 0x60 : 0x40),0x58};
            setup[15] = ready;
            put(setup.data() + 16,std::min<std::uint32_t>(result.bytes,512),2);
            if (!post_fis(port,setup,0x20)) { fail_slot(); return; }
        }
        if (result.events & d2h) {
            std::array<std::uint8_t,20> response{0x34,0x40,static_cast<std::uint8_t>(status),
                                               static_cast<std::uint8_t>(result.error)};
            if (result.update_lba) {
                put(response.data() + 4,result.lba,3);
                response[7] = 0x40 | (result.extended ? 0U : ((result.lba >> 24) & 15U));
                if (result.extended) put(response.data() + 8,result.lba >> 24,3);
            }
            if (!post_fis(port,response,0x40)) { fail_slot(); return; }
        }
        port.status |= result.events;
        if (result.error) { port.status |= task_error; port.failed = true; ++evidence_.errors; }
        else port.issued &= ~(1U << slot);
        reassert();
        emit_prime_storage_trace(storage_trace_,{"ahci",opcode ? "ata" : "fis-control",index,slot,
                                                 opcode,status,result.error != 0,result.error,{},set_features});
    }

    void fail_host(Port& port) {
        port.failed = true;
        port.status |= host_bus_error;
        ++evidence_.errors;
        reassert();
    }

    bool decode_descriptors(std::uint64_t table,unsigned entries,std::size_t bytes,std::vector<Descriptor>& result) {
        for (unsigned i = 0; i < entries && bytes; ++i) {
            const auto displacement = 128ULL + i * 16ULL;
            std::array<std::uint8_t,16> raw{};
            if (table > UINT64_MAX - displacement - raw.size() ||
                !read_ram_(table + displacement,raw.data(),raw.size())) return false;
            const auto flags = static_cast<std::uint32_t>(get(raw.data() + 12,4));
            const auto address = get(raw.data(),8);
            const std::size_t length = (flags & 0x3fffffU) + 1U;
            if ((length & 1U) || !pointer(address,2,length)) return false;
            result.push_back({address,std::min(bytes,length),bool(flags & (1U << 31)) && bytes >= length});
            bytes -= result.back().length;
        }
        return bytes == 0;
    }

    static void complete_descriptor(const Descriptor& part,Completion& result) noexcept {
        result.bytes += static_cast<std::uint32_t>(part.length);
        if (part.notify) result.events |= descriptor_done;
    }

    bool move_payload(const std::vector<Descriptor>& descriptors,std::uint8_t* data,bool write,Completion& result,
                      BlockDisk::SeedHints* hints = nullptr,std::uint64_t disk_offset = 0) {
        for (const auto& part : descriptors) {
            const bool ok = write ? read_ram_(part.address,data + result.bytes,part.length) :
                                    write_ram_(part.address,data + result.bytes,part.length);
            if (!ok) return false;
            if (write && hints)
                collect_seed_hints(seed_page_,evidence_.seed_hints,part.address,data+result.bytes,part.length,
                                   disk_offset+result.bytes,result.bytes,*hints);
            complete_descriptor(part,result);
        }
        return true;
    }

    bool send_payload(std::uint64_t table,unsigned entries,std::uint8_t* data,std::size_t size,Completion& result) {
        std::vector<Descriptor> descriptors;
        return decode_descriptors(table,entries,size,descriptors) && move_payload(descriptors,data,false,result);
    }

    // One verified source interval, within one ordinary durable transaction.
    // The owner validates the entire RAM range before supplying an immutable operand.
    std::shared_ptr<const RepeatingPage> repeated_payload(const std::vector<Descriptor>& parts,
                                                          std::size_t size) const {
        constexpr auto page = mundo_x::EtherSeedPageV1::page_bytes;
        if (parts.empty() || !pointer(parts.front().address,page,size)) return {};
        auto next = parts.front().address;
        for (const auto& part : parts) {
            if (part.address != next || part.length % page) return {};
            next += part.length;
        }
        try { return repeating_reader_(parts.front().address,size); }
        catch (const std::exception&) { return {}; }
    }

    ata_identify::Data identify(unsigned index) const {
        using namespace ata_identify;
        Data data{};
        word(data,0,0x0040);
        text(data,10,10,index ? "PRIME-SATA-000000002" : "PRIME-SATA-000000001");
        text(data,23,4,"1.0");
        text(data,27,20,index ? "REVERSE QSSD SATA DATA" : "REVERSE QSSD SATA");
        word(data,49,0x0f00); // SATA IORDY capabilities, LBA and DMA.
        word(data,50,0x4000);
        word(data,53,0x0006); // Words 64–70 and 88 are valid.
        capacity(data,disks_[index]->sectors());
        const auto transfer_mode = ports_[index].transfer_mode;
        const auto selected_mwdma = transfer_mode >= multiword_dma_min && transfer_mode <= multiword_dma_max
            ? 1U << (8 + transfer_mode - multiword_dma_min) : 0U;
        word(data,63,static_cast<std::uint16_t>(0x07U | selected_mwdma));
        word(data,64,3); // PIO modes 3 and 4.
        for (unsigned word_index = 65; word_index <= 68; ++word_index) word(data,word_index,120);
        word(data,76,0x000e); // SATA Gen1–Gen3, without NCQ.
        word(data,77,6);      // Current negotiated speed is Gen3.
        word(data,80,1U << 8); // ATA8-ACS.
        constexpr auto commands = (1U << 13) | (1U << 12) | (1U << 10); // Flush, Flush Ext, LBA48.
        word(data,83,0x4000 | commands);
        word(data,84,0x4000);
        word(data,86,commands);
        word(data,87,0x4000);
        const auto selected_udma = transfer_mode >= ultra_dma_min
            ? 1U << (8 + transfer_mode - ultra_dma_min) : 0U;
        word(data,88,static_cast<std::uint16_t>(0x7fU | selected_udma));
        word(data,106,0x4000); // 512-byte logical and physical sectors.
        word(data,217,1); // Non-rotating storage.
        checksum(data);
        return data;
    }

    Completion execute_ata(unsigned index,const std::array<std::uint8_t,20>& fis,std::uint64_t table,
                           unsigned entries,bool to_disk) {
        auto& disk = *disks_[index];
        Completion result;
        switch (const auto command = fis[2]) {
        case 0xec: {
            auto data = identify(index);
            if (to_disk || !send_payload(table,entries,data.data(),data.size(),result)) result.error = abort_command;
            else { ++evidence_.identifies; result.events |= pio_setup; }
            break;
        }
        case 0xe7: case 0xea:
            if (disk.flush()) ++evidence_.flushes[index];
            else result.error = abort_command;
            break;
        case 0xef: {
            const auto mode = fis[12];
            const bool pio = mode <= 1 || (mode >= 8 && mode <= 12);
            const bool multiword_dma = mode >= multiword_dma_min && mode <= multiword_dma_max;
            const bool ultra_dma = mode >= ultra_dma_min && mode <= default_transfer_mode;
            if (fis[3] == 3 && (pio || multiword_dma || ultra_dma)) ports_[index].transfer_mode = mode;
            else if (fis[3] != 0x82) result.error = abort_command;
            break;
        }
        case 0xf8: case 0x27:
            result.extended = command == 0x27;
            result.update_lba = true;
            result.lba = result.extended ? disk.sectors() - 1 : std::min<std::uint64_t>(disk.sectors() - 1,0x0fffffff);
            break;
        case 0xc8: case 0xca: case 0x25: case 0x35:
        case 0x20: case 0x30: case 0x24: case 0x34:
            return transfer_sectors(index,fis,table,entries,to_disk);
        default: result.error = abort_command; break;
        }
        return result;
    }

    Completion transfer_sectors(unsigned index,const std::array<std::uint8_t,20>& fis,
                                std::uint64_t table,unsigned entries,bool to_disk) {
        const auto command = fis[2];
        const bool write = command == 0xca || command == 0x35 || command == 0x30 || command == 0x34;
        const bool extended = command == 0x25 || command == 0x35 || command == 0x24 || command == 0x34;
        const bool pio = command == 0x20 || command == 0x30 || command == 0x24 || command == 0x34;
        Completion r;
        if (write != to_disk || !(fis[7] & 64U)) { r.error = abort_command; return r; }
        const auto lba = get(fis.data() + 4,3) |
            ((extended ? get(fis.data() + 8,3) : std::uint64_t(fis[7] & 15U)) << 24);
        auto sectors = get(fis.data() + 12,extended ? 2 : 1);
        if (!sectors) sectors = extended ? 65536 : 256;
        auto& disk = *disks_[index];
        const auto limit = extended ? disk.sectors() : std::min<std::uint64_t>(disk.sectors(),1ULL << 28);
        if (lba >= limit || sectors > limit - lba) { r.error = out_of_range; return r; }
        const auto size = static_cast<std::size_t>(sectors) * sector_bytes;
        const auto offset = lba * sector_bytes;
        if (write) {
            constexpr auto seed_bytes = mundo_x::EtherSeedPageV1::page_bytes;
            constexpr std::size_t chunk_limit = 4U << 20;
            std::vector<Descriptor> descriptors;
            if (!decode_descriptors(table,entries,size,descriptors)) { r.error = abort_command; return r; }
            if (repeating_reader_ && size <= chunk_limit && !(size % seed_bytes) && !(offset % seed_bytes) &&
                descriptors.size() == entries && disk.accepts_repeated_page()) {
                if (auto pattern = repeated_payload(descriptors,size)) {
                    for (const auto& part : descriptors) complete_descriptor(part,r);
                    // Never retry a failed commit through the ordinary byte path.
                    if (!disk.write_repeated(offset,size,*pattern)) { r.error = abort_command; return r; }
                    evidence_.written_sectors[index] += sectors;
                    if (pio) { r.events |= pio_setup; r.pio_to_host = false; }
                    return r;
                }
            }
            std::vector<std::uint8_t> data(size);
            BlockDisk::SeedHints hints;
            auto* collect = disk.accepts_seed_hints() && seed_page_ && !(offset % seed_bytes) &&
                            !(data.size() % seed_bytes) ? &hints : nullptr;
            if (!move_payload(descriptors,data.data(),true,r,collect,offset)) { r.error = abort_command; return r; }
            // A large ATA command can span several durable QSSD transactions.
            std::size_t hint_at = 0;
            for (std::size_t at = 0; at < data.size();) {
                const auto bytes = std::min(chunk_limit,data.size() - at);
                BlockDisk::SeedHints chunk_hints;
                while (hint_at < hints.size() && hints[hint_at].offset < at + bytes) {
                    auto hint = std::move(hints[hint_at++]);
                    hint.offset -= at;
                    chunk_hints.push_back(std::move(hint));
                }
                const bool committed = disk.write_captured(offset+at,bytes,data.data()+at,&chunk_hints,
                    digest_provider_?digest_provider_(bytes):nullptr);
                if (!committed) { r.error = abort_command; return r; }
                evidence_.written_sectors[index] += bytes / sector_bytes;
                at += bytes;
            }
        } else {
            std::vector<std::uint8_t> data(size);
            if (!disk.read_bytes(offset,data.data(),data.size()) ||
                !send_payload(table,entries,data.data(),data.size(),r)) { r.error = abort_command; return r; }
            evidence_.read_sectors[index] += sectors;
        }
        if (pio) {
            r.events |= pio_setup;
            r.pio_to_host = !write;
        }
        return r;
    }
};
} // namespace reverse_windows
