#include "android_ram_backing.hpp"
#include "qssd_uefi_entry.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using cosmic_pc::PcMachine;
using reverse_windows::AndroidRamBacking;
using reverse_windows::QssdUefiEntry;
using reverse_windows::QssdUefiServices;

constexpr std::uint64_t efi_error = 1ULL << 63;
constexpr std::uint64_t guest_ram = 64ULL << 30;
constexpr std::uint64_t initial_backing = 4ULL << 20;
constexpr auto page = AndroidRamBacking::kPageSize;
constexpr std::uint64_t qssd_backing = 256 * page;
constexpr unsigned payload_pages = 64;

void require(bool match, const char* message) {
    if (!match) throw std::runtime_error(message);
}

class GuestFirmwareCalls {
public:
    explicit GuestFirmwareCalls(PcMachine& pc) : pc_(pc) {
        constexpr std::array<std::uint8_t,3> instructions{0xff,0xd0,0xf4}; // CALL RAX; HLT.
        pc_.cpu.memory.write_block(code,instructions.data(),instructions.size());
    }

    std::uint64_t boot_service(unsigned slot) {
        return pc_.cpu.read64(QssdUefiServices::boot_services + 24 + slot * 8);
    }

    std::uint64_t invoke(std::uint64_t address, std::uint64_t first=0, std::uint64_t second=0,
                         std::uint64_t third=0, std::uint64_t fourth=0, std::uint64_t fifth=0) {
        auto& cpu = pc_.cpu;
        cpu.write64(stack + 32,fifth);
        cpu.regs[0] = address;
        cpu.regs[1] = first;
        cpu.regs[2] = second;
        cpu.regs[8] = third;
        cpu.regs[9] = fourth;
        cpu.regs[4] = stack;
        cpu.eip = code;
        cpu.halted = false;
        pc_.run(32);
        require(cpu.halted && !cpu.fault,"The AMD64 EFI thunk did not return");
        return cpu.regs[0];
    }

    std::pair<std::uint64_t,std::vector<std::uint8_t>> memory_map() {
        constexpr std::uint64_t map = 0x91000, size = 0x92000;
        constexpr auto key = size + 8, descriptor_size = size + 16, version = size + 24;
        auto& cpu = pc_.cpu;
        cpu.write64(size,page);
        require(!invoke(boot_service(4),size,map,key,descriptor_size,version),
                "UEFI GetMemoryMap failed");
        const auto bytes = cpu.read64(size);
        require(bytes && bytes <= page && cpu.read64(descriptor_size) == 40 &&
                    cpu.read32(version) == 1 && !(bytes % 40),
                "UEFI returned ill-formed memory descriptors");
        std::vector<std::uint8_t> descriptors(bytes);
        cpu.memory.read_block(map,descriptors.data(),descriptors.size());
        return {cpu.read64(key),std::move(descriptors)};
    }

    std::uint64_t missing_protocol() {
        constexpr std::uint64_t output = 0x92080, identifier = 0x92090;
        constexpr std::array<std::uint8_t,16> never_published{
            0x42,0x23,0x98,0x0e,0x6b,0x42,0xb1,0xcf,0x89,0xaa,0xb3,0x12,0x6f,0x9d,0x3d,0x40};
        pc_.cpu.memory.write_block(identifier,never_published.data(),never_published.size());
        return invoke(boot_service(37),identifier,0,output);
    }

private:
    PcMachine& pc_;
    static constexpr std::uint64_t code = 0x90000, stack = 0x98000;
};
}

int main(int argc, char** argv) {
    try {
        require(argc == 2,"Supply a scratch directory for the temporary QSSD backing");
        const auto physical = PcMachine::high_ram_address_space(guest_ram,true);
        PcMachine pc(physical,initial_backing);
        pc.cpu.memory.configure_qram_packed();
        pc.cpu.memory.attach_page_backing(std::make_unique<AndroidRamBacking>(
            std::filesystem::path(argv[1]),physical,qssd_backing,true));
        QssdUefiEntry firmware(pc);
        firmware.self_test();
        GuestFirmwareCalls guest(pc);
        require(guest.missing_protocol() == (efi_error | 14),"An absent GUID must report EFI_NOT_FOUND");
        require(guest.invoke(guest.boot_service(37),0,0,0) == (efi_error | 2),
                "An invalid guest pointer must report EFI_INVALID_PARAMETER");
        const auto boot_map = guest.memory_map();
        require(pc.usable_ram_bytes() == guest_ram,"Expected 64 GiB of stable E820 RAM");
        const auto earlier_resident = pc.cpu.memory.allocated_bytes();
        const auto high_address = physical - payload_pages * page;
        std::vector<std::uint8_t> input(payload_pages * page), restored(input.size());
        std::uint32_t prng = 0x6a09e667U;
        for (auto& byte : input) {
            prng ^= prng << 13;
            prng ^= prng >> 17;
            prng ^= prng << 5;
            byte = static_cast<std::uint8_t>(prng);
        }
        pc.cpu.memory.write_block(high_address,input.data(),input.size());
        using Adjustment = cosmic_pc::SparseRam::BudgetAdjustment;
        const auto shrunk_budget = earlier_resident + 4 * page;
        for (unsigned attempt = 0; pc.cpu.memory.budget_bytes() != shrunk_budget && attempt < payload_pages; ++attempt) {
            require(pc.cpu.memory.adjust_payload_budget(shrunk_budget,8) != Adjustment::Blocked,
                    "QRAM failed to shrink the backing budget");
        }
        const auto reclaimed = pc.cpu.memory.metrics();
        require(pc.cpu.memory.budget_bytes() == shrunk_budget && reclaimed.spilled_pages > 0 &&
                    reclaimed.backing_writes > 0, "QRAM did not move evicted pages to QSSD backing");
        require(guest.memory_map() == boot_map && pc.usable_ram_bytes() == guest_ram,
                "Changing the QRAM backing changed the guest map or MapKey");
        require(guest.missing_protocol() == (efi_error | 14),
                "Changing QRAM backing changed the missing-protocol result");
        require(pc.cpu.memory.adjust_payload_budget(initial_backing,8) == Adjustment::Applied,
                "QRAM failed to restore its original working-set budget");
        pc.cpu.memory.read_block(high_address,restored.data(),restored.size());
        require(input == restored && pc.cpu.memory.metrics().backing_reads > 0,
                "Reading evicted addresses changed guest bytes");
        require(guest.memory_map() == boot_map && pc.usable_ram_bytes() == guest_ram,
                "Restoring QRAM backing changed the guest map or MapKey");
        require(!guest.invoke(guest.boot_service(26),QssdUefiServices::image_handle,boot_map.first) &&
                    firmware.evidence().exited, "ExitBootServices did not accept the original MapKey");
        std::cout << "QSSD_UEFI_RAM_STABILITY_PASS guest=" << guest_ram << " lower_budget=" << shrunk_budget
                  << " spilled_pages=" << reclaimed.spilled_pages << " recovered_bytes=" << restored.size()
                  << " unchanged_map_key=" << boot_map.first << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
