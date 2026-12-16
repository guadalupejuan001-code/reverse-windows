#include "c06_motherboard.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using cosmic_pc::Cpu;
using cosmic_pc::PcMachine;
using reverse_windows::PcMotherboardC06;
using reverse_windows::PrimePciEcam;
using reverse_windows::QssdNvme;
using reverse_windows::QssdNvmeMsix;

void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Disk final : reverse_windows::BlockDisk {
    static std::uint8_t pattern(std::uint64_t offset) { return std::uint8_t((offset / 17) ^ (offset >> 4)); }
    std::uint64_t bytes() const noexcept override { return 512ULL * sectors(); }
    std::uint64_t sectors() const noexcept override { return 2048; }
    bool read_bytes(std::uint64_t offset,std::uint8_t* output,std::size_t length) override {
        if (offset > bytes() || length > bytes() - offset) return false;
        for (std::size_t i = 0; i < length; ++i) output[i] = pattern(offset + i);
        return true;
    }
    bool read(std::uint64_t lba,std::uint16_t count,std::uint8_t* output) override {
        return lba < sectors() && read_bytes(lba * 512,output,count * 512U);
    }
    bool write(std::uint64_t,std::uint16_t,const std::uint8_t*) override { return false; }
    bool flush() override { return true; }
};

void put(std::uint8_t* dest,std::uint64_t value,unsigned width) {
    for (unsigned i = 0; i < width; ++i) dest[i] = std::uint8_t(value >> (8U * i));
}

class Program {
public:
    void emit(std::initializer_list<std::uint8_t> bytes) { bytes_.insert(bytes_.end(),bytes); }
    void operand(std::uint64_t value,unsigned width) {
        const auto start = bytes_.size();
        bytes_.resize(start + width);
        put(bytes_.data() + start,value,width);
    }
    void move_rax(std::uint64_t address) {
        emit({0x48,0xb8}); // MOV RAX,imm64
        operand(address,8);
    }
    void store(std::uint64_t address,std::uint32_t value,unsigned width=4) {
        move_rax(address);
        if (width == 2) emit({0x66});
        emit({std::uint8_t(width == 1 ? 0xc6 : 0xc7),0x00}); // MOV [RAX],imm
        operand(value,width);
    }
    void load_to(std::uint64_t address,std::uint64_t dest) {
        move_rax(address);
        emit({0x8b,0x00,0xa3}); // MOV EAX,[RAX]; MOV [moffs64],EAX
        operand(dest,8);
    }
    void install(Cpu& cpu,std::uint64_t address) const {
        cpu.memory.write_block(address,bytes_.data(),bytes_.size());
    }
    void run(PcMotherboardC06& board,Cpu& cpu,std::uint64_t destination=0,unsigned budget=2048) {
        constexpr auto address = 0xa000U;
        if (destination) {
            emit({0xe9}); // Near JMP to a distinct chain of guest blocks.
            operand(destination - (address + bytes_.size() + 4),4);
        } else {
            emit({0xf4});
        }
        install(cpu,address);
        cpu.eip = address;
        cpu.halted = false;
        board.run(budget);
        if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
        require(cpu.halted == !destination,"AMD64 test program did not finish as expected");
        bytes_.clear();
    }
private:
    std::vector<std::uint8_t> bytes_;
};

constexpr std::uint64_t first_ring = 0x40000, second_ring = 0x42000;
constexpr unsigned ring_blocks = 384, ring_stride = 16, ring_steps = ring_blocks * 2 * 16;

void install_pressure_ring(Cpu& cpu,std::uint64_t address) {
    std::vector<std::uint8_t> code(ring_blocks * ring_stride,0x90);
    for (unsigned i = 0; i < ring_blocks; ++i) {
        auto* entry = code.data() + i * ring_stride;
        entry[0] = 0x83; entry[1] = 0xc0; entry[2] = 1; // ADD EAX,1
        entry[3] = 0xe9;                               // JMP next
        const auto next = (i + 1) % ring_blocks;
        put(entry+4,std::uint32_t(next * ring_stride - i * ring_stride - 8),4);
    }
    cpu.memory.write_block(address,code.data(),code.size());
}

void verify_msix(bool arena_pressure) {
    constexpr std::uint32_t bar = QssdNvme::initial_bar;
    constexpr auto pci = PrimePciEcam::base + (QssdNvme::pci_device << 15);
    constexpr auto lapic = PcMotherboardC06::kLocalApic;
    constexpr auto table = bar + QssdNvmeMsix::table_offset, pba = bar + QssdNvmeMsix::pba_offset;
    constexpr std::uint32_t asq = 0x20000, acq = 0x21000, sq1 = 0x22000, cq1 = 0x23000;
    constexpr std::uint32_t sq2 = 0x24000, cq2 = 0x25000, data1 = 0x26000, data2 = 0x27000;
    constexpr std::uint32_t snapshot = 0x28000, doorbells = bar + 0x1000;
    constexpr unsigned depth = 16;
    constexpr std::array<std::uint8_t,4> vectors{0x52,0x62,0x72,0x51};
    constexpr auto counts = 0x29100U;

    Disk disk;
    PcMachine pc(16U << 20);
    pc.boot_long_mode_demo();
    pc.run(4000);
    auto& cpu = pc.cpu;
    require(cpu.halted && cpu.is_long_mode() && !cpu.fault,"Guest did not reach long mode");
    PcMotherboardC06 board(pc,&disk,{},0,{},nullptr,{},false,{},
        PcMotherboardC06::CpuClock::Standard,nullptr,{},false,PcMotherboardC06::QssdBus::Nvme);
    const auto* controller = board.attached_qssd_nvme();
    require(controller != nullptr,"Board did not attach NVMe");
    for (const auto physical : {std::uint64_t(pci),std::uint64_t(bar),std::uint64_t(lapic)}) {
        const auto pdpt_index = physical >> 30;
        const auto directory = 0x4000 + pdpt_index*0x1000;
        cpu.write64(0x2000 + pdpt_index*8,directory | 3U);
        cpu.write64(directory + ((physical >> 21) & 511U)*8,(physical & ~0x1fffffULL) | 0x83U);
    }
    cpu.memory.invalidate_page_tables();
    cpu.idtr = {0x1000,0x15000};
    cpu.regs[Cpu::ESP] = 0x190000;
    for (unsigned i = 0; i < vectors.size(); ++i) {
        const auto handler = 0x13000U + i*0x100U;
        const auto gate = cpu.idtr.base + 16*vectors[i];
        cpu.write64(gate,(handler & 0xffffU) | (std::uint64_t(cpu.segments[Cpu::CS]) << 16) |
                         (0x8eULL << 40) | (std::uint64_t(handler >> 16) << 48));
        cpu.write64(gate + 8,0);
        Program irq;
        irq.emit({0x50}); // PUSH RAX
        irq.move_rax(counts + i*4);
        irq.emit({0xff,0x00}); // INC DWORD PTR [RAX]
        irq.store(lapic + 0xb0,0);
        irq.emit({0x58,0x48,0xcf}); // POP RAX; IRETQ
        irq.install(cpu,handler);
        cpu.write32(counts + i*4,0);
    }
    Program guest;
    const auto count = [&](unsigned i) { return cpu.read32(counts + i*4); };
    const auto run = [&] { guest.run(board,cpu); };
    const auto submit = [&](std::uint32_t sq,unsigned entry,unsigned op,std::uint16_t cid,
                            unsigned ns,std::uint64_t addr,std::uint32_t d10,std::uint32_t d11,
                            std::uint16_t d12=0) {
        std::array<std::uint8_t,64> command{};
        command[0] = std::uint8_t(op);
        put(command.data()+2,cid,2); put(command.data()+4,ns,4);
        put(command.data()+24,addr,8); put(command.data()+40,d10,4);
        put(command.data()+44,d11,4); put(command.data()+48,d12,2);
        cpu.memory.write_block(sq + entry*64U,command.data(),command.size());
    };
    const auto await_completion = [&](std::uint32_t cq,unsigned slot,unsigned sqid,unsigned cid) {
        const auto entry = cq + slot*16;
        for (unsigned i = 0; i < 64 && !cpu.read16(entry+14); ++i) run();
        require(cpu.read16(entry+14) == 1 && cpu.read16(entry+10) == sqid &&
                cpu.read16(entry+12) == cid,"NVMe CQE did not match the submitted command");
    };

    guest.load_to(pci + 0x34,snapshot);
    guest.load_to(pci + 0x50,snapshot + 4);
    guest.load_to(pci + QssdNvmeMsix::capability,snapshot + 8);
    guest.load_to(pci + QssdNvmeMsix::capability + 4,snapshot + 12);
    guest.load_to(pci + QssdNvmeMsix::capability + 8,snapshot + 16);
    guest.store(pci+4,6,2);
    guest.store(lapic + 0xf0,0x1ff);
    guest.emit({0xfb,0x90}); // STI; NOP
    guest.store(pci + 0x54,std::uint32_t(lapic));
    guest.store(pci + 0x58,0);
    guest.store(pci + 0x5c,vectors[3],2);
    guest.store(pci + 0x52,1,2); // Legacy MSI is armed to detect accidental duplicate delivery.
    guest.store(pci + QssdNvmeMsix::capability + 2,0xc000,2);
    for (unsigned i = 0; i < 3; ++i) {
        guest.store(table+i*16,std::uint32_t(lapic));
        guest.store(table+i*16+4,0);
        guest.store(table+i*16+8,vectors[i]);
        if (i != 2) guest.store(table+i*16+12,0,1);
    }
    guest.store(bar+0x24,((depth-1) << 16) | (depth-1));
    guest.store(bar+0x28,asq);
    guest.store(bar+0x30,acq);
    guest.store(bar+0x14,0x460001);
    run();
    require(cpu.read32(snapshot) == 0x50 &&
            (cpu.read32(snapshot+4) & 0xff00U) == QssdNvmeMsix::capability << 8 &&
            cpu.read32(snapshot+8) == ((QssdNvmeMsix::vectors-1) << 16 |
                (reverse_windows::PcieEndpoint::capability_offset << 8) | 0x11U) &&
            cpu.read32(snapshot+12) == QssdNvmeMsix::table_offset &&
            cpu.read32(snapshot+16) == QssdNvmeMsix::pba_offset,
            "Guest ECAM did not discover the MSI-X capability and BAR0 offsets");
    require(controller->evidence().ready,"Controller did not enable");

    unsigned admin = 0;
    const auto admin_submit = [&](unsigned op,std::uint64_t addr,unsigned d10,unsigned d11) {
        const auto id = admin + 1;
        submit(asq,admin,op,id,0,addr,d10,d11);
        guest.store(doorbells,id);
        run();
        await_completion(acq,admin,0,id);
        guest.store(doorbells+4,id);
        run();
        ++admin;
    };
    admin_submit(9,0,7,0x10001);
    require(cpu.read32(acq) == 0x10001,"Controller did not negotiate two queue pairs");
    admin_submit(5,cq1,((depth-1) << 16)|1,0x10003); // CQ1 uses MSI-X table index 1.
    admin_submit(1,sq1,((depth-1) << 16)|1,0x10001);
    admin_submit(5,cq2,((depth-1) << 16)|2,0x20003); // CQ2 uses MSI-X table index 2.
    admin_submit(1,sq2,((depth-1) << 16)|2,0x20001);
    guest.store(pba,0xffffffff);
    guest.load_to(pba,snapshot+20);
    run();
    require(cpu.read32(snapshot+20) == 1 && count(0) == 0 && count(3) == 0,
            "Function mask or read-only PBA failed");
    guest.store(pci + QssdNvmeMsix::capability + 2,0x8000,2);
    run();
    require(count(0) == 1 && count(3) == 0 && controller->msix_evidence().pending == 0,
            "Function unmask did not deliver one coalesced admin IRQ");

    board.enable_cooperative_nvme_io(); // The production board enables this at firmware handoff.
    submit(sq1,0,2,100,1,data1,8,0,7);
    submit(sq2,0,2,200,1,data2,16,0,7);
    guest.store(doorbells+8,1);
    guest.store(doorbells+16,1);
    run();
    await_completion(cq1,0,1,100);
    await_completion(cq2,0,2,200);
    run(); // The worker boundary posts the CQEs before the next guest grant.
    require(count(1) == 1 && count(2) == 0 && count(3) == 0 && controller->msix_evidence().pending == 4,
            "Completion queues did not signal their independent vectors");
    require(controller->evidence().io_service_slices > 0,"I/O did not traverse the board's bounded service path");
    std::uint64_t masked_flushes = 0;
    std::uint64_t unmasked_flushes = 0;
    if (arena_pressure) {
        require(Cpu::ether_arm64_host(),"The arena pressure fixture requires AArch64 JIT");
        pc.enable_boot_acceleration();
        cpu.enable_page_translation_cache();
        cpu.enable_ether_arm64_blocks();
        require(cpu.ether_arm64_blocks_enabled(),"AArch64 JIT did not initialize");
        install_pressure_ring(cpu,first_ring);
        install_pressure_ring(cpu,second_ring);
        const auto before = cpu.ether_arm64_virtual_stats().jit_arena_flushes;
        cpu.regs[Cpu::EAX] = 0;
        cpu.eip = first_ring;
        cpu.halted = false;
        board.run(ring_steps);
        if (cpu.fault) throw std::runtime_error(cpu.fault->describe());
        masked_flushes = cpu.ether_arm64_virtual_stats().jit_arena_flushes - before;
        require(!cpu.halted && cpu.eip == first_ring && cpu.regs[Cpu::EAX] == ring_steps / 2,
                "Arena recycle changed x86 instruction retirement or arithmetic");
        require(masked_flushes && count(2) == 0 && controller->msix_evidence().pending == 4,
                "Arena did not recycle with the CQ2 MSI-X held pending");
    }
    guest.store(bar + 0x0c,0xffffffff); // Legacy INTMS has no effect in MSI-X mode.
    guest.store(table + 2*16 + 12,0,1);
    if (arena_pressure) {
        const auto before = cpu.ether_arm64_virtual_stats().jit_arena_flushes;
        // The same vCPU grant accepts CQ2's IRQ and executes a fresh native ring.
        guest.run(board,cpu,second_ring,ring_steps);
        unmasked_flushes = cpu.ether_arm64_virtual_stats().jit_arena_flushes - before;
        require(unmasked_flushes,"Arena did not recycle in the grant delivering CQ2's MSI-X");
    } else {
        run();
    }
    require(count(2) == 1 && count(3) == 0 && controller->msix_evidence().pending == 0,
            "Per-vector unmask did not deliver the pending CQ2 MSI-X");
    std::array<std::uint8_t,4096> data{};
    for (const auto addr : {data1,data2}) {
        cpu.memory.read_block(addr,data.data(),data.size());
        const auto disk_offset = addr == data1 ? 8*512U : 16*512U;
        for (unsigned i = 0; i < data.size(); ++i)
            require(data[i] == Disk::pattern(disk_offset + i),"Guest DMA data mismatch");
    }

    guest.store(doorbells+12,1); // CQ1 head.
    guest.store(table+16+4,1); // Unsupported APIC address above 4 GiB.
    submit(sq1,1,2,101,1,data1,24,0,7);
    guest.store(doorbells+8,2);
    run();
    await_completion(cq1,1,1,101);
    const auto rejected = controller->msix_evidence().rejected;
    require(count(1) == 1 && rejected > 0 && controller->msix_evidence().pending == 2,
            "Rejected delivery should retain pending MSI-X");
    guest.store(table+16+4,0);
    run();
    require(count(1) == 2 && controller->msix_evidence().pending == 0,
            "Corrected MSI-X target did not deliver the retained message");

    guest.store(pci + QssdNvmeMsix::capability + 2,0,2);
    run();
    admin_submit(6,data1,1,0);
    require(count(3) == 1 && count(0) == 1 && controller->msix_evidence().delivered == 4,
            "Disabling MSI-X did not restore one legacy MSI");
    for (unsigned i = 0; i < vectors.size(); ++i)
        require(board.lapic_vector_stats()[vectors[i]].deliveries == count(i) &&
                board.lapic_vector_stats()[vectors[i]].eois == count(i),
                "LAPIC EOI did not match a real guest ISR");
    std::cout << "NVME_MSIX_X64_PASS vectors=3 cq=2 msix=4 msi=1 eoi=5 cooperative=1 rejected=" << rejected << '\n';
    if (!arena_pressure) {
        // The two earlier CQ1 entries have completed. Ring a live queue
        // longer than three DMA slices and verify each CQE through guest RAM.
        board.set_laplace_cycle_mode(Cpu::LaplaceCycleMode::Act);
        guest.store(doorbells+12,2);
        for (unsigned i = 2; i < 15; ++i) submit(sq1,i,2,100+i,1,data1,8,0,7);
        guest.store(doorbells+8,15);
        run();
        for (unsigned i = 2; i < 15; ++i) await_completion(cq1,i,1,100+i);
        const auto totals = board.laplace_dispatch_totals().control;
        require(totals.io_commands == 13 && totals.io_slices == 4 && totals.io_limits &&
                !controller->has_pending_io(), "Laplace did not schedule the live DMA queue");
        require(controller->evidence().io_service_max_commands <= QssdNvme::io_service_quantum &&
                controller->evidence().io_service_max_bytes <= QssdNvme::io_service_byte_budget,
                "DMA quota exceeded");
        cpu.memory.read_block(data1,data.data(),data.size());
        for (unsigned i = 0; i < data.size(); ++i)
            require(data[i] == Disk::pattern(8*512U + i),"Queued DMA data mismatch");
        std::cout << "LAPLACE_NVME_PASS commands=" << totals.io_commands << " slices=" << totals.io_slices
                  << " backlog=" << totals.io_backlog << " limits=" << totals.io_limits << '\n';
    }
    if (arena_pressure) {
        const auto stats = cpu.ether_arm64_virtual_stats();
        std::cout << "NVME_MSIX_ARENA_PRESSURE_PASS"
                  << " masked_flushes=" << masked_flushes << " delivery_grant_flushes=" << unmasked_flushes
                  << " code_bytes_used=" << stats.jit_arena_bytes_used
                  << " capacity_bytes=" << stats.jit_arena_capacity_bytes
                  << " native_guest_steps=" << cpu.ether_arm64_stats().steps << '\n';
    }
}

} // namespace

int main(int argc,char** argv) {
    try {
        const bool arena_pressure = argc == 2 && std::string_view(argv[1]) == "--arena-pressure";
        require(argc == 1 || arena_pressure,"Usage: reverse_windows_qssd_nvme_msix_test [--arena-pressure]");
        verify_msix(arena_pressure);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
