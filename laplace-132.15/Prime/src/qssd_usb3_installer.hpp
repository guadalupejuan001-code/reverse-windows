#pragma once

#include "pci_memory_bar.hpp"
#include "qssd_usb_storage.hpp"

#include <functional>
#include <utility>

namespace reverse_windows {

// A PCI xHCI controller with one SuperSpeed root port and one storage device.
// Transfer rings, event rings and endpoint contexts all live in guest RAM.
class QssdUsb3Installer final {
public:
    using ReadRam = std::function<bool(std::uint64_t,std::uint8_t*,std::size_t)>;
    using WriteRam = std::function<bool(std::uint64_t,const std::uint8_t*,std::size_t)>;
    using DmaRange = std::function<bool(std::uint64_t,std::size_t)>;
    using Interrupt = std::function<void(std::uint32_t,std::uint16_t)>;
    using DmaReference = std::function<void(std::uint64_t,std::uint64_t,const std::uint8_t*,std::size_t)>;
    static constexpr unsigned pci_device = 6, pci_class = 0x0c0330, bar_bytes = 0x4000;
    static constexpr std::uint32_t initial_bar = 0xe1200000;

    struct Evidence : QssdUsbStorage::Evidence {
        std::uint64_t bytes = 0;
        std::uint64_t host_commands = 0, transfer_events = 0, interrupts = 0, controller_errors = 0;
        bool running = false, addressed = false;
        std::uint64_t pci_config_reads = 0, pci_config_writes = 0, mmio_reads = 0, mmio_writes = 0;
    };

    QssdUsb3Installer(BlockDisk& disk,ReadRam read,WriteRam write,DmaRange dma_range,Interrupt irq,DmaReference reference)
        : storage_(disk),read_ram_(std::move(read)),write_ram_(std::move(write)),
          dma_range_(std::move(dma_range)),interrupt_(std::move(irq)),reference_(std::move(reference)) {
        if (!read_ram_ || !write_ram_ || !dma_range_)
            throw std::invalid_argument("El controlador USB necesita DMA válido.");
    }

    Evidence evidence() const noexcept {
        return {storage_.evidence(),disk_dma_bytes_,commands_,transfers_,interrupts_,errors_,
                bool(command_ & 1),slot_ == Slot::Addressed || slot_ == Slot::Configured,
                pci_config_reads_,pci_config_writes_,mmio_reads_,mmio_writes_};
    }
    void set_storage_trace(PrimeStorageTrace trace) {
        storage_.set_storage_trace(trace);
        storage_trace_ = std::move(trace);
    }
    void finish_storage_trace() noexcept { storage_.finish_storage_trace(); }

    bool owns(std::uint64_t addr) const noexcept { return claims(addr,1); }
    bool claims(std::uint64_t start,std::size_t length) const noexcept {
        return (pci_command_ & 2) && bar_.claims(start,length);
    }

    std::uint32_t config(std::uint8_t offset,unsigned width) const noexcept {
        if (!access32(offset,width)) return UINT32_MAX;
        ++pci_config_reads_;
        std::uint32_t word = 0;
        switch (offset & ~3U) {
        case 0x00: case 0x2c: word = 0x00025257; break;
        case 0x04: word = 0x00100000 | pci_command_; break;
        case 0x08: word = (pci_class << 8) | 1; break;
        case 0x10: word = bar_.config(); break;
        case 0x34: word = 0x50; break;
        case 0x50: word = 5 | (msi_enabled_ ? 1U << 16 : 0); break;
        case 0x54: word = msi_address_; break;
        case 0x58: word = msi_data_; break;
        case 0x60: word = 0x30; break; // Serial Bus Release Number: USB 3.0.
        }
        return extract(word,offset,width);
    }

    void set_config(std::uint8_t offset,unsigned width,std::uint32_t value) noexcept {
        if (!access32(offset,width)) return;
        ++pci_config_writes_;
        switch (offset & ~3U) {
        case 0x04: pci_command_ = merge(pci_command_,offset,width,value) & 0x0406; break;
        case 0x10:
            if (!(pci_command_ & 2)) bar_.write(offset,width,value);
            break;
        case 0x50: msi_enabled_ = (merge(msi_enabled_ ? 1U << 16 : 0,offset,width,value) & (1U << 16)) != 0; break;
        case 0x54: msi_address_ = merge(msi_address_,offset,width,value) & ~3U; break;
        case 0x58: msi_data_ = merge(msi_data_,offset,width,value) & 0xffff; break;
        }
    }

    void reset() noexcept {
        storage_.reset();
        reset_controller();
        bar_ = PciMemoryBar<bar_bytes>(initial_bar);
        pci_command_ = msi_address_ = msi_data_ = 0;
        msi_enabled_ = false;
        commands_ = transfers_ = interrupts_ = errors_ = 0;
        pci_config_reads_ = pci_config_writes_ = mmio_reads_ = mmio_writes_ = 0;
        disk_dma_bytes_ = 0;
    }

    std::uint64_t read_mmio(std::uint64_t address,unsigned width) const noexcept {
        const auto offset = address - bar_.address();
        ++mmio_reads_;
        if (width == 8 && !(offset & 7))
            return reg(offset) | (std::uint64_t(reg(offset + 4)) << 32);
        return access32(offset,width) ? extract(reg(offset & ~3ULL),offset,width) : 0;
    }

    void write_mmio(std::uint64_t address,unsigned width,std::uint64_t value) {
        const auto offset = address - bar_.address();
        ++mmio_writes_;
        if (!access32(offset,width) && !(width == 8 && !(offset & 7))) return;
        switch (offset & ~7ULL) {
        case 0x58: { // Command Ring Control.
            constexpr auto stop_or_abort = (1U << 1) | (1U << 2);
            if (!command_ring_.active) {
                write_pair(crcr_,offset,width,value);
                command_ring_ = {}; // A new CRCR pointer replaces the saved dequeue state.
            } else if (!(offset & 7) && (value & stop_or_abort)) {
                command_stop_pending_ = true;
                service();
            }
            return;
        }
        case 0x70: write_pair(dcbaa_,offset,width,value); return;
        case 0x2030:
            if (events_.base == 0 || !(command_ & 1)) write_pair(erst_,offset,width,value);
            return;
        case 0x2038: {
            const bool ack = !(offset & 7) && (value & 8);
            if (ack) event_busy_ = false;
            write_pair(erdp_,offset,width,value);
            erdp_ &= ~15ULL; // ERDP DESI is zero with a single segment.
            if (width >= 4 || (offset & 7) + width == 8) {
                service();
                // The dequeue write accounts for consumed events. An event posted
                // while EHB was set may still need an MSI after software clears it.
                if (ready() && !event_busy_ && events_.pending) {
                    iman_ |= 1;
                    status_ |= 8;
                    const auto before = interrupts_;
                    notify();
                    if (interrupts_ != before)
                        emit_prime_storage_trace(storage_trace_,{"xhci","event-ring-rearmed",0,
                            UINT32_MAX,{}, {},false,events_.pending});
                }
            }
            return;
        }
        default: break;
        }
        if (width != 4) return;
        const auto word = static_cast<std::uint32_t>(value);
        switch (offset) {
        case 0x40:
            if (word & 2) reset_controller();
            else {
                if (!(word & 1)) {
                    command_ring_.active = false;
                    command_stop_pending_ = false;
                }
                command_ = word & 5;
                service();
            }
            return;
        case 0x44: status_ &= ~(word & ((1U << 2) | (1U << 3) | (1U << 4))); return;
        case 0x78: slots_ = std::min(word & 255U,1U); return;
        case 0x440: write_port(word); return;
        case 0x2020:
            if (word & 1) iman_ &= ~1U;
            iman_ = (iman_ & 1) | (word & 2);
            notify();
            return;
        case 0x2024: imod_ = word & 0xffff; return;
        case 0x2028:
            if (!(command_ & 1)) { erst_size_ = word & 0xffff; events_ = {}; }
            return;
        case 0x1000: command_pending_ = true; break;
        case 0x1004:
            if ((word & ~255U) || word < 1 || word > 3 || slot_ <= Slot::Enabled) return;
            transfer_pending_ |= 1U << word;
            break;
        default: return;
        }
        service();
    }

private:
    enum Completion : unsigned { Good=1, DataBufferError=2, TrbError=5, Stall=6, NoSlots=9,
        SlotNotEnabled=11, EndpointNotEnabled=12, ShortPacket=13, Parameter=17, ContextState=19,
        CommandRingStopped=24 };
    enum class Slot : std::uint8_t { Disabled, Enabled, Default, Addressed, Configured };
    enum EndpointState : std::uint8_t { Off=0, Running=1, Halted=2, Stopped=3 };
    struct Ring {
        std::uint64_t cursor = 0;
        bool cycle = true, active = false;
    };
    struct Segment {
        std::uint64_t base = 0;
        unsigned size = 0, producer = 0, consumer = 0, pending = 0;
        bool cycle = true;
    };
    struct Trb {
        std::uint64_t parameter = 0;
        std::uint32_t status = 0, control = 0;
        unsigned type() const noexcept { return (control >> 10) & 63; }
        unsigned length() const noexcept { return status & 0x1ffff; }
        bool ioc() const noexcept { return control & (1U << 5); }
        bool immediate() const noexcept { return control & (1U << 6); }
        bool chained() const noexcept { return control & (1U << 4); }
        bool in() const noexcept { return control & (1U << 16); }
    };
    struct TransferTrb { Trb trb; std::uint64_t address; };
    struct Endpoint { Ring ring; EndpointState state = Off; };
    enum class ControlStage { Setup, Data, Status };
    struct ControlPipe {
        std::array<std::uint8_t,8> setup{};
        ControlStage stage = ControlStage::Setup;
        bool has_data = false, input = false;
        std::uint32_t unreported_residue = 0;
    };
    struct PendingTransferEvent {
        std::uint64_t parameter;
        std::uint32_t bytes;
        Completion code;
        bool event_data;
        const char* reason = "transfer-error";
        std::optional<Trb> trb = std::nullopt;
    };
    using Context = std::array<std::uint8_t,32>;
    static constexpr std::size_t transfer_limit = 65536, td_limit = 256;
    static constexpr std::uint32_t connected=1, enabled=2, power=1U << 9, speed=QssdUsbStorage::speed << 10,
        change_connect=1U << 17, change_enable=1U << 18, change_warm=1U << 19, change_reset=1U << 21;

    QssdUsbStorage storage_;
    PrimeStorageTrace storage_trace_;
    ReadRam read_ram_;
    WriteRam write_ram_;
    DmaRange dma_range_;
    Interrupt interrupt_;
    DmaReference reference_;
    std::array<std::uint8_t,transfer_limit> buffer_{};
    std::array<TransferTrb,td_limit> td_{};
    std::array<PendingTransferEvent,td_limit> pending_transfer_events_{};
    std::size_t pending_event_index_ = 0, pending_event_count_ = 0;
    unsigned pending_event_endpoint_ = 0;
    ControlPipe control_pipe_{};
    std::array<Endpoint,4> endpoints_{};
    std::array<Context,4> contexts_{};
    Ring command_ring_{};
    Segment events_{};
    Slot slot_ = Slot::Disabled;
    std::uint64_t crcr_ = 0, dcbaa_ = 0, output_ = 0, erst_ = 0, erdp_ = 0;
    PciMemoryBar<bar_bytes> bar_{initial_bar};
    std::uint32_t pci_command_ = 0, msi_address_ = 0, msi_data_ = 0;
    std::uint32_t command_ = 0, status_ = 0, slots_ = 0, iman_ = 0, imod_ = 0, erst_size_ = 0;
    std::uint32_t port_ = power | connected | enabled | speed | change_connect;
    unsigned transfer_pending_ = 0;
    bool msi_enabled_ = false, port_pending_ = true, event_busy_ = false,
         command_pending_ = false, command_stop_pending_ = false;
    std::uint64_t commands_ = 0, transfers_ = 0, interrupts_ = 0, errors_ = 0;
    mutable std::uint64_t pci_config_reads_ = 0, mmio_reads_ = 0;
    std::uint64_t pci_config_writes_ = 0, mmio_writes_ = 0;
    std::uint64_t disk_dma_bytes_ = 0;

    static bool access32(std::uint64_t offset,unsigned width) noexcept {
        return (width == 1 || width == 2 || width == 4) && (offset & 3) + width <= 4;
    }
    static std::uint32_t mask(unsigned width) noexcept { return UINT32_MAX >> (32 - width * 8); }
    static std::uint32_t extract(std::uint32_t word,std::uint64_t offset,unsigned width) noexcept {
        return (word >> ((offset & 3) * 8)) & mask(width);
    }
    static std::uint32_t merge(std::uint32_t old,std::uint64_t offset,unsigned width,std::uint32_t next) noexcept {
        const auto shift = (offset & 3) * 8;
        return (old & ~(mask(width) << shift)) | ((next & mask(width)) << shift);
    }
    static void write_pair(std::uint64_t& old,std::uint64_t offset,unsigned width,std::uint64_t value) noexcept {
        const auto shift = (offset & 7) * 8;
        const auto bits = UINT64_MAX >> (64 - width * 8);
        old = (old & ~(bits << shift)) | ((value & bits) << shift);
    }
    static std::uint64_t get(const std::uint8_t* data,unsigned length) noexcept {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < length; ++i) value |= std::uint64_t(data[i]) << (8 * i);
        return value;
    }
    static void put(std::uint8_t* data,std::uint64_t value,unsigned length) noexcept {
        for (unsigned i = 0; i < length; ++i) data[i] = std::uint8_t(value >> (8 * i));
    }
    static bool pointer(std::uint64_t address,unsigned alignment,std::size_t length) noexcept {
        return address && !(address & (alignment - 1)) && address <= UINT64_MAX - length;
    }
    std::uint32_t reg(std::uint64_t offset) const noexcept {
        switch (offset) {
        case 0x00: return 0x01000040; // xHCI 1.0, operational registers at 0x40.
        case 0x04: return 0x01000101; // One port, interrupter and slot.
        case 0x10: return (0xc00U << 16) | 1; // 64-bit addresses, 32-byte contexts.
        case 0x14: return 0x1000;
        case 0x18: return 0x2000;
        case 0x40: return command_;
        case 0x44: return status_ | ((command_ & 1) ? 0U : 1U);
        case 0x48: return 1; // 4 KiB controller page size.
        case 0x58: return command_ring_.active ? 8U : 0U; // CRR; pointer fields read as zero.
        case 0x70: return dcbaa_ & ~63U;
        case 0x74: return dcbaa_ >> 32;
        case 0x78: return slots_;
        case 0x440: return port_;
        case 0x2020: return iman_;
        case 0x2024: return imod_;
        case 0x2028: return erst_size_;
        case 0x2030: return erst_ & ~63U;
        case 0x2034: return erst_ >> 32;
        case 0x2038: return std::uint32_t(erdp_) | (event_busy_ ? 8U : 0U);
        case 0x203c: return erdp_ >> 32;
        case 0x3000: return 0x03000002; // Supported Protocol, USB 3.0.
        case 0x3004: return 0x20425355; // "USB "
        case 0x3008: return 0x10000101; // Port 1; one PSI entry.
        case 0x3010: return 0x00050134; // SuperSpeed, symmetric 5 Gb/s link type.
        default: return 0;
        }
    }
    void reset_controller() noexcept {
        storage_.disconnect();
        command_ = status_ = slots_ = iman_ = imod_ = erst_size_ = transfer_pending_ = 0;
        crcr_ = dcbaa_ = erst_ = erdp_ = output_ = 0;
        endpoints_ = {};
        reset_control_pipe();
        clear_transfer_events();
        contexts_ = {};
        slot_ = Slot::Disabled;
        command_ring_ = {};
        events_ = {};
        port_ = power | connected | enabled | speed | change_connect;
        port_pending_ = true;
        event_busy_ = command_pending_ = command_stop_pending_ = false;
    }
    void write_port(std::uint32_t word) {
        constexpr auto changes = 0x00fe0000U;
        constexpr auto warm_reset = 1U << 31, reset = 1U << 4;
        auto next = port_ & ~(word & changes);
        // HCCPARAMS1.PPC is zero. Port power is fixed on and PP writes are ignored.
        if (word & (warm_reset | reset)) {
            storage_.disconnect();
            next |= enabled | change_reset;
            if (word & warm_reset) next |= change_warm;
            port_pending_ = true;
        } else if ((word & enabled) && (next & enabled)) {
            next = (next & ~enabled) | change_enable;
            storage_.disconnect();
            port_pending_ = true;
        }
        port_ = next;
        service();
    }

    bool ready() const noexcept { return (command_ & 1) && (pci_command_ & 4) && !(status_ & 4); }
    void host_error() noexcept { status_ |= 4; ++errors_; }
    void reset_control_pipe() noexcept {
        control_pipe_ = {};
    }
    void clear_transfer_events() noexcept {
        pending_event_index_ = pending_event_count_ = 0;
        pending_event_endpoint_ = 0;
    }
    bool event_space() {
        if (!events_.base) {
            const auto table = erst_ & ~63ULL;
            if (erst_size_ != 1 || !erdp_ || !pointer(table,64,16)) return false;
            std::array<std::uint8_t,16> entry{};
            if (!read_ram_(table,entry.data(),entry.size())) { host_error(); return false; }
            const auto base = get(entry.data(),8);
            const auto size = get(entry.data() + 8,2);
            if (size < 16 || size > 4096 || !pointer(base,64,size * 16) || erdp_ != base) {
                host_error();
                return false;
            }
            events_.base = base;
            events_.size = size;
        }
        if (erdp_ >= events_.base && erdp_ - events_.base < events_.size * 16) {
            const unsigned head = (erdp_ - events_.base) / 16;
            const auto delta = (head + events_.size - events_.consumer) % events_.size;
            if (delta <= events_.pending) {
                events_.consumer = head;
                events_.pending -= delta;
            }
        }
        return events_.pending < events_.size - 1;
    }
    void notify() {
        if (!(command_ & 4) || (iman_ & 3) != 3 || event_busy_ || !msi_enabled_ || !interrupt_) return;
        event_busy_ = true;
        interrupt_(msi_address_,static_cast<std::uint16_t>(msi_data_));
        ++interrupts_;
    }
    bool post(std::uint64_t parameter,std::uint32_t status,std::uint32_t control) {
        std::array<std::uint8_t,16> event{};
        put(event.data(),parameter,8);
        put(event.data() + 8,status,4);
        put(event.data() + 12,control | unsigned(events_.cycle),4);
        if (!write_ram_(events_.base + events_.producer * 16,event.data(),event.size())) {
            host_error();
            return false;
        }
        if (++events_.producer == events_.size) {
            events_.producer = 0;
            events_.cycle = !events_.cycle;
        }
        ++events_.pending;
        iman_ |= 1;
        status_ |= 8;
        notify();
        return true;
    }
    bool fetch(Ring& ring,TransferTrb& input) {
        for (unsigned links = 0; links < 16; ++links) {
            std::array<std::uint8_t,16> raw{};
            if (!pointer(ring.cursor,16,raw.size()) || !read_ram_(ring.cursor,raw.data(),raw.size())) {
                host_error();
                return false;
            }
            const Trb trb{get(raw.data(),8),std::uint32_t(get(raw.data() + 8,4)),
                          std::uint32_t(get(raw.data() + 12,4))};
            if (bool(trb.control & 1) != ring.cycle) return false;
            if (trb.type() != 6) {
                input = {trb,ring.cursor};
                ring.cursor += raw.size();
                return true;
            }
            ring.cursor = trb.parameter & ~15ULL;
            if (trb.control & 2) ring.cycle = !ring.cycle;
        }
        host_error();
        return false;
    }

    bool read_context(std::uint64_t address,Context& context) const {
        return read_ram_(address,context.data(),context.size());
    }
    static bool init_endpoint(const Context& input,unsigned endpoint,Endpoint& result) {
        constexpr unsigned types[]{0,4,2,6};
        constexpr unsigned packets[]{0,512,QssdUsbStorage::max_packet,QssdUsbStorage::max_packet};
        const auto flags = get(input.data() + 4,4);
        const auto dequeue = get(input.data() + 8,8);
        const auto streams = get(input.data(),4) & (31U << 10);
        if (((flags >> 3) & 7) != types[endpoint] || (flags >> 16) != packets[endpoint] ||
            streams || !pointer(dequeue & ~15ULL,16,16)) return false;
        result = {{dequeue & ~15ULL,bool(dequeue & 1),true},Running};
        return true;
    }
    bool write_contexts() {
        if (!output_) return false;
        const auto n = slot_ == Slot::Default ? 0 : 1;
        auto& slot = contexts_[0];
        put(slot.data() + 12,n | ((unsigned(slot_) - 1U) << 27),4);
        const auto entries = std::max(1U,endpoints_[3].state ? 3U : endpoints_[2].state ? 2U : 1U);
        put(slot.data(),(get(slot.data(),4) & 0x07ffffff) | (entries << 27),4);
        std::array<std::uint8_t,128> output{};
        std::copy(slot.begin(),slot.end(),output.begin());
        for (unsigned i = 1; i <= 3; ++i) {
            auto& ctx = contexts_[i];
            const auto& ep = endpoints_[i];
            ctx[0] = (ctx[0] & ~7U) | ep.state;
            put(ctx.data() + 8,ep.ring.cursor | unsigned(ep.ring.cycle && ep.state != Off),8);
            std::copy(ctx.begin(),ctx.end(),output.begin() + i * ctx.size());
        }
        return write_ram_(output_,output.data(),output.size());
    }
    Completion address_slot(const Trb& trb) {
        if (slot_ != Slot::Enabled && slot_ != Slot::Default) return ContextState;
        if (!(port_ & enabled)) return ContextState;
        const auto input = trb.parameter & ~15ULL;
        const auto table = dcbaa_ & ~63ULL;
        if (!pointer(input,64,96) || !pointer(table,64,16)) return Parameter;
        std::array<std::uint8_t,8> address{};
        Context control{}, slot{}, endpoint{};
        if (!read_ram_(table + 8,address.data(),address.size()) || !read_context(input,control) ||
            !read_context(input + 32,slot) || !read_context(input + 64,endpoint)) return DataBufferError;
        const auto output = get(address.data(),8);
        Endpoint ep{};
        if (!pointer(output,64,sizeof(contexts_)) || get(control.data(),4) || get(control.data() + 4,4) != 3 ||
            (get(slot.data(),4) & 0xfffff) || ((get(slot.data(),4) >> 20) & 15) != QssdUsbStorage::speed ||
            slot[6] != 1 || !init_endpoint(endpoint,1,ep)) return Parameter;
        output_ = output;
        slot_ = trb.control & (1U << 9) ? Slot::Default : Slot::Addressed;
        endpoints_ = {};
        reset_control_pipe();
        clear_transfer_events();
        endpoints_[1] = ep;
        contexts_ = {slot,endpoint,{},{}};
        return write_contexts() ? Good : DataBufferError;
    }
    Completion configure_endpoints(const Trb& trb) {
        if (slot_ < Slot::Addressed) return ContextState;
        if (trb.control & (1U << 9)) {
            endpoints_[2] = endpoints_[3] = {};
            contexts_[2] = contexts_[3] = {};
            slot_ = Slot::Addressed;
            return write_contexts() ? Good : DataBufferError;
        }
        const auto input = trb.parameter & ~15ULL;
        if (!pointer(input,64,160)) return Parameter;
        Context control{};
        if (!read_context(input,control)) return DataBufferError;
        const auto drop = get(control.data(),4), add = get(control.data() + 4,4);
        if ((drop & ~12U) || (add & ~13U) || !(add & 1)) return Parameter;
        auto endpoints = endpoints_;
        auto contexts = contexts_;
        for (unsigned ep = 2; ep <= 3; ++ep) {
            const auto flag = 1U << ep;
            if (drop & flag) { endpoints[ep] = {}; contexts[ep] = {}; }
            if (add & flag) {
                if (!read_context(input + 32 * (ep + 1),contexts[ep])) return DataBufferError;
                if (!init_endpoint(contexts[ep],ep,endpoints[ep])) return Parameter;
            }
        }
        endpoints_ = endpoints;
        contexts_ = contexts;
        slot_ = endpoints_[2].state || endpoints_[3].state ? Slot::Configured : Slot::Addressed;
        return write_contexts() ? Good : DataBufferError;
    }
    Completion evaluate_context(const Trb& trb) {
        if (slot_ < Slot::Default) return ContextState;
        const auto address = trb.parameter & ~15ULL;
        if (!pointer(address,64,96)) return Parameter;
        Context control{}, slot{}, ep{};
        if (!read_context(address,control)) return DataBufferError;
        const auto add = get(control.data() + 4,4);
        if (get(control.data(),4) || (add & ~3U)) return Parameter;
        if ((add & 1) && !read_context(address + 32,slot)) return DataBufferError;
        if ((add & 2) && !read_context(address + 64,ep)) return DataBufferError;
        if (add & 2) {
            if (get(ep.data() + 6,2) != 512) return Parameter;
            put(contexts_[1].data() + 6,512,2);
        }
        if (add & 1) put(contexts_[0].data() + 4,get(slot.data() + 4,2),2);
        return write_contexts() ? Good : DataBufferError;
    }
    Completion execute_command(const Trb& trb,unsigned& slot_id) {
        if (trb.type() == 9) {
            if (!slots_ || slot_ != Slot::Disabled) return NoSlots;
            slot_ = Slot::Enabled;
            slot_id = 1;
            return Good;
        }
        if (trb.type() == 23) return Good; // No-op.
        if (slot_id != 1 || slot_ == Slot::Disabled) return SlotNotEnabled;
        switch (trb.type()) {
        case 10:
            slot_ = Slot::Disabled;
            endpoints_ = {};
            reset_control_pipe();
            clear_transfer_events();
            output_ = transfer_pending_ = 0;
            storage_.disconnect();
            return Good;
        case 11: return address_slot(trb);
        case 12: return configure_endpoints(trb);
        case 13: return evaluate_context(trb);
        case 14: case 15: case 16: {
            const auto endpoint = (trb.control >> 16) & 31;
            if (!endpoint || endpoint >= endpoints_.size() || endpoints_[endpoint].state == Off)
                return EndpointNotEnabled;
            auto& ep = endpoints_[endpoint];
            if (trb.type() == 14 && ep.state != Halted) return ContextState;
            if (trb.type() == 16) {
                const auto next = trb.parameter & ~15ULL;
                if (ep.state != Stopped) return ContextState;
                if (trb.status >> 16 || !pointer(next,16,16)) return Parameter;
                ep.ring = {next,bool(trb.parameter & 1),true};
            }
            ep.state = Stopped;
            if (endpoint == 1) reset_control_pipe();
            if (pending_event_endpoint_ == endpoint) clear_transfer_events();
            transfer_pending_ &= ~(1U << endpoint);
            return write_contexts() ? Good : DataBufferError;
        }
        case 17:
            if (slot_ < Slot::Default) return ContextState;
            storage_.disconnect();
            slot_ = Slot::Default;
            reset_control_pipe();
            clear_transfer_events();
            endpoints_[2] = endpoints_[3] = {};
            contexts_[2] = contexts_[3] = {};
            transfer_pending_ = 0;
            return write_contexts() ? Good : DataBufferError;
        default: return TrbError;
        }
    }

    void service_commands() {
        if (command_stop_pending_) {
            if (!event_space()) return;
            // Commands complete synchronously. At this boundary there is no in-flight TRB to abort.
            command_ring_.active = command_pending_ = command_stop_pending_ = false;
            post(command_ring_.cursor,CommandRingStopped << 24,33U << 10);
            return;
        }
        if (!command_pending_) return;
        if (!command_ring_.cursor) command_ring_ = {crcr_ & ~63ULL,bool(crcr_ & 1),false};
        command_ring_.active = true;
        for (unsigned i = 0; i < 256 && ready() && event_space(); ++i) {
            TransferTrb input{};
            if (!fetch(command_ring_,input)) { command_pending_ = false; return; }
            unsigned slot = input.trb.control >> 24;
            const auto code = execute_command(input.trb,slot);
            ++commands_;
            if (code != Good) ++errors_;
            const bool sent = post(input.address,code << 24,(slot << 24) | (33U << 10));
            emit_prime_storage_trace(storage_trace_,{"xhci",sent ? "command" : "event-ring-dma",slot,
                UINT32_MAX,input.trb.type(),sent ? std::optional<std::uint32_t>{code} : std::nullopt,!sent || code != Good});
            if (!sent) return;
        }
    }
    void trace_transfer(unsigned endpoint,Completion code,const char* reason,bool rejected,const Trb* trb) const {
        if (!storage_trace_) return;
        PrimeStorageTraceEvent event{"xhci",reason,endpoint,UINT32_MAX,
            trb ? std::optional{trb->type()} : std::nullopt,code,rejected,
            trb ? std::optional{trb->length()} : std::nullopt};
        if (trb && trb->type() == 1 && !trb->immediate() && trb->length())
            event.xhci_buffer_offset = std::uint16_t(trb->parameter);
        emit_prime_storage_trace(storage_trace_,event);
    }
    void transfer_event(unsigned endpoint,std::uint64_t parameter,Completion code,std::uint32_t bytes,
                        bool event_data=false,const char* reason="transfer-error",const Trb* trb=nullptr) {
        if (code == Stall || code == TrbError || code == DataBufferError) {
            ++errors_;
            trace_transfer(endpoint,code,reason,true,trb);
            endpoints_[endpoint].state = Halted;
            if (!write_contexts()) host_error();
        }
        if (post(parameter,(bytes & 0xffffff) | (code << 24),
                 (1U << 24) | (endpoint << 16) | (32U << 10) | (event_data ? 4U : 0U))) ++transfers_;
    }
    void control_failure(const Ring& cursor,const TransferTrb& entry,const char* reason,
                         Completion code=TrbError,std::uint32_t residue=0) {
        reset_control_pipe();
        endpoints_[1].ring = cursor;
        transfer_event(1,entry.address,code,residue,false,reason,&entry.trb);
    }
    void queue_transfer_event(unsigned endpoint,PendingTransferEvent event) noexcept {
        pending_event_endpoint_ = endpoint;
        pending_transfer_events_[pending_event_count_++] = event;
    }
    bool flush_transfer_events() {
        while (pending_event_index_ < pending_event_count_) {
            if (!ready() || !event_space()) return false;
            const auto& event = pending_transfer_events_[pending_event_index_++];
            transfer_event(pending_event_endpoint_,event.parameter,event.code,event.bytes,event.event_data,
                           event.reason,event.trb ? &*event.trb : nullptr);
        }
        clear_transfer_events();
        return true;
    }
    void control_setup(const Ring& cursor,const TransferTrb& first) {
        const auto& trb = first.trb;
        if (trb.type() == 7 || trb.type() == 8) { // Stand-alone Event Data or No-op TD.
            endpoints_[1].ring = cursor;
            if (trb.ioc()) transfer_event(1,trb.type() == 7 ? trb.parameter : first.address,Good,0,trb.type() == 7);
            return;
        }
        const auto transfer_type = (trb.control >> 16) & 3;
        if (trb.type() != 2 || !trb.immediate() || trb.length() != 8 || transfer_type == 1) {
            control_failure(cursor,first,"control-setup-trb");
            return;
        }
        control_pipe_.has_data = transfer_type != 0;
        control_pipe_.input = transfer_type == 3;
        control_pipe_.stage = control_pipe_.has_data ? ControlStage::Data : ControlStage::Status;
        put(control_pipe_.setup.data(),trb.parameter,8);
        endpoints_[1].ring = cursor;
        if (trb.ioc()) transfer_event(1,first.address,Good,0);
    }
    void report_control_data(std::size_t count,std::uint32_t length,std::uint32_t transferred) {
        std::uint32_t done = 0, fragment_bytes = 0;
        bool short_packet = false, reported_short = false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& entry = td_[i];
            const auto& trb = entry.trb;
            if (trb.type() == 7) {
                if (trb.ioc() && (!short_packet || i + 1 == count)) {
                    queue_transfer_event(1,{trb.parameter,fragment_bytes,short_packet ? ShortPacket : Good,true});
                    reported_short |= short_packet;
                }
                if (!short_packet) fragment_bytes = 0;
                continue;
            }
            if (short_packet) continue;
            const auto bytes = std::min(trb.length(),transferred - done);
            done += bytes;
            fragment_bytes += bytes;
            short_packet = bytes < trb.length();
            if (trb.ioc() || (short_packet && (trb.control & 4))) {
                queue_transfer_event(1,{entry.address,trb.length() - bytes,short_packet ? ShortPacket : Good,false});
                reported_short |= short_packet;
            }
        }
        if (short_packet && !reported_short) control_pipe_.unreported_residue = length - transferred;
    }
    void control_data(Ring& cursor,const TransferTrb& first) {
        if (first.trb.type() != 3) {
            control_failure(cursor,first,"control-data-stage");
            return;
        }
        td_[0] = first;
        std::size_t count = 1;
        while (td_[count - 1].trb.chained()) {
            if (count == td_.size()) {
                control_failure(cursor,td_[count - 1],"control-data-chain-limit");
                return;
            }
            if (!fetch(cursor,td_[count])) return;
            const auto type = td_[count].trb.type();
            if ((type != 1 && type != 7) || (type == 7 && td_[count - 1].trb.type() == 7)) {
                control_failure(cursor,td_[count],"control-data-chain");
                return;
            }
            ++count;
        }
        const bool input = control_pipe_.input;
        std::uint32_t length = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& entry = td_[i];
            const auto& trb = entry.trb;
            if (trb.type() == 7) continue;
            const auto bytes = trb.length();
            if (bytes > buffer_.size() - length || (trb.immediate() && (input || bytes > 8))) {
                control_failure(cursor,entry,"control-data-length");
                return;
            }
            if (!input && bytes) {
                if (trb.immediate()) put(buffer_.data() + length,trb.parameter,bytes);
                else if (!read_ram_(trb.parameter,buffer_.data() + length,bytes)) {
                    control_failure(cursor,entry,"control-data-read",DataBufferError,bytes);
                    return;
                }
            }
            length += bytes;
        }
        const auto transfer = storage_.control(control_pipe_.setup,buffer_.data(),length);
        if (transfer.stall) {
            control_failure(cursor,first,"control-device-stall",Stall,length);
            return;
        }
        const auto transferred = input ? static_cast<std::uint32_t>(transfer.bytes) : length;
        for (std::size_t i = 0, done = 0; input && i < count && done < transferred; ++i) {
            const auto& entry = td_[i];
            if (entry.trb.type() == 7) continue;
            const auto bytes = std::min<std::size_t>(entry.trb.length(),transferred - done);
            if (bytes && !write_ram_(entry.trb.parameter,buffer_.data() + done,bytes)) {
                control_failure(cursor,entry,"control-data-write",DataBufferError,length - done);
                return;
            }
            done += bytes;
        }
        endpoints_[1].ring = cursor;
        control_pipe_.stage = ControlStage::Status;
        report_control_data(count,length,transferred);
    }
    void control_status(Ring& cursor,const TransferTrb& status) {
        if (status.trb.type() != 4 || status.trb.length()) {
            control_failure(cursor,status,"control-status-stage");
            return;
        }
        TransferTrb event_data{};
        if (status.trb.chained()) {
            if (!fetch(cursor,event_data)) return;
            if (event_data.trb.type() != 7 || event_data.trb.chained()) {
                control_failure(cursor,event_data,"control-status-chain");
                return;
            }
        }
        if (!control_pipe_.has_data && storage_.control(control_pipe_.setup,buffer_.data(),0).stall) {
            control_failure(cursor,status,"control-device-stall",Stall);
            return;
        }
        endpoints_[1].ring = cursor;
        const auto residue = control_pipe_.unreported_residue;
        control_pipe_ = {};
        // Retain a short transfer indication for guests that signal only on Status.
        if (status.trb.ioc()) transfer_event(1,status.address,residue ? ShortPacket : Good,residue);
        if (event_data.trb.ioc())
            queue_transfer_event(1,{event_data.trb.parameter,0,Good,true});
    }
    void control_transfer(Ring& cursor,const TransferTrb& first) {
        switch (control_pipe_.stage) {
        case ControlStage::Setup: control_setup(cursor,first); break;
        case ControlStage::Data: control_data(cursor,first); break;
        case ControlStage::Status: control_status(cursor,first); break;
        }
    }
    const char* invalid_bulk_trb(unsigned endpoint,std::size_t index,std::size_t count,
                                 std::uint32_t total) const noexcept {
        const auto& trb = td_[index].trb;
        if (trb.type() == 7) {
            if ((!index && count != 1) || (index && td_[index - 1].trb.type() == 7))
                return "bulk-event-data-chain";
            return nullptr;
        }
        if (trb.type() == 8 && count == 1 && !trb.chained()) return nullptr;
        if (trb.type() != 1) return "bulk-trb-type";
        if (trb.length() > transfer_limit || total + trb.length() > 0xffffff) return "bulk-trb-length";
        if (trb.length() && trb.immediate() && (endpoint == 3 || trb.length() > 8)) return "bulk-trb-immediate";
        return nullptr;
    }
    template<typename Copy>
    std::size_t copy_bulk_ram(const Copy& copy,std::uint64_t address,std::size_t bytes) {
        if (!bytes) return 0;
        const auto first = std::min(bytes,transfer_limit - std::size_t(std::uint16_t(address)));
        if (!copy(address,buffer_.data(),first)) return 0;
        const auto rest = bytes - first;
        if (rest && !copy(address + first,buffer_.data() + first,rest)) return first;
        return bytes;
    }
    void bulk_transfer(unsigned endpoint,Ring& cursor,const TransferTrb& first) {
        auto& ring = endpoints_[endpoint].ring;
        td_[0] = first;
        std::size_t count = 1;
        while (td_[count - 1].trb.chained() && count < td_.size()) {
            if (!fetch(cursor,td_[count])) return;
            ++count;
        }
        const auto& last = td_[count - 1];
        std::uint32_t total = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& entry = td_[i];
            if (const auto reason = invalid_bulk_trb(endpoint,i,count,total)) {
                ring = cursor;
                transfer_event(endpoint,entry.address,TrbError,0,false,reason,&entry.trb);
                return;
            }
            if (entry.trb.type() == 1) total += entry.trb.length();
        }
        ring = cursor;
        if (last.trb.chained()) {
            transfer_event(endpoint,last.address,TrbError,total,false,"bulk-chain-limit",&last.trb);
            return;
        }
        std::uint32_t done = 0, fragment_bytes = 0;
        bool short_packet = false;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& entry = td_[i];
            const auto& trb = entry.trb;
            if (trb.type() == 7) {
                if (trb.ioc())
                    queue_transfer_event(endpoint,{trb.parameter,fragment_bytes,short_packet ? ShortPacket : Good,true});
                fragment_bytes = 0;
                continue;
            }
            if (trb.type() == 8 || short_packet) {
                if (trb.ioc())
                    queue_transfer_event(endpoint,{entry.address,short_packet ? trb.length() : 0,
                        short_packet ? ShortPacket : Good,false});
                continue;
            }
            const auto length = trb.length();
            const bool dma = length && !trb.immediate();
            // Tolerate the observed guest's cross-boundary Bulk buffers only within contiguous RAM.
            // Preflight the full TRB before any guest copy or BOT data advances.
            if (dma && (length > UINT64_MAX - trb.parameter || !dma_range_(trb.parameter,length))) {
                queue_transfer_event(endpoint,{entry.address,total - done,DataBufferError,false,"bulk-dma-range",trb});
                return;
            }
            Completion code = Good;
            QssdUsbStorage::Transfer transfer;
            if (endpoint == 3) {
                transfer = storage_.bulk_in(buffer_.data(),length);
                const auto copied = copy_bulk_ram(write_ram_,trb.parameter,transfer.bytes);
                if (transfer.disk_offset && copied) {
                    disk_dma_bytes_ += copied;
                    if (reference_) reference_(trb.parameter,*transfer.disk_offset,buffer_.data(),copied);
                }
                if (copied != transfer.bytes) code = DataBufferError;
                transfer.bytes = copied;
            } else {
                if (trb.immediate()) put(buffer_.data(),trb.parameter,length);
                else if (copy_bulk_ram(read_ram_,trb.parameter,length) != length) code = DataBufferError;
                if (code == Good) transfer = storage_.bulk_out(buffer_.data(),length);
            }
            done += transfer.bytes;
            fragment_bytes += transfer.bytes;
            if (transfer.stall) code = Stall;
            if (code != Good) {
                const auto reason = code == DataBufferError ? "bulk-dma-copy" : "transfer-error";
                queue_transfer_event(endpoint,{entry.address,total - done,code,false,reason,trb});
                return;
            }
            short_packet = transfer.bytes < length;
            if (dma && std::uint32_t(std::uint16_t(trb.parameter)) + length > transfer_limit)
                trace_transfer(endpoint,short_packet ? ShortPacket : Good,"bulk-boundary-buffer",false,&trb);
            if (trb.ioc() || (short_packet && (trb.control & 4)))
                queue_transfer_event(endpoint,{entry.address,length - static_cast<std::uint32_t>(transfer.bytes),
                    short_packet ? ShortPacket : Good,false});
        }
    }
    void service_endpoint(unsigned endpoint) {
        const auto bit = 1U << endpoint;
        if (!(transfer_pending_ & bit)) return;
        auto& ep = endpoints_[endpoint];
        if (ep.state == Stopped) ep.state = Running;
        for (unsigned i = 0; i < 256 && ready() && ep.state == Running && event_space(); ++i) {
            auto cursor = ep.ring;
            TransferTrb input{};
            if (!fetch(cursor,input)) break;
            if (endpoint == 1) control_transfer(cursor,input);
            else bulk_transfer(endpoint,cursor,input);
            if (!flush_transfer_events()) return;
            if (ep.ring.cursor == input.address || (ep.ring.cursor == cursor.cursor && ep.ring.cycle != cursor.cycle))
                break;
            if (ep.ring.cursor != cursor.cursor) break; // Host has yet to publish the full transfer.
        }
        if (event_space()) transfer_pending_ &= ~bit;
    }
    void service() {
        if (!ready() || !flush_transfer_events() || !event_space()) return;
        if (port_pending_) {
            port_pending_ = false;
            status_ |= 16;
            if (!post(1U << 24,Good << 24,34U << 10)) return;
        }
        service_commands();
        for (unsigned endpoint = 1; endpoint <= 3; ++endpoint) service_endpoint(endpoint);
    }
};

} // namespace reverse_windows
