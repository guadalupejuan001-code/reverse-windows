#include "qssd_uefi_entry.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace reverse_windows;
using Guid = QssdUefiVariables::Guid;
constexpr std::uint64_t error = std::uint64_t{1} << 63;
constexpr auto missing = error | 14, small = error | 5, invalid = error | 2;
constexpr std::uint64_t name = 0x91000, vendor = 0x91100, size = 0x91200,
                        data = 0x91300, attributes = 0x91400;
constexpr auto rt = QssdUefiServices::runtime_services, bs = QssdUefiServices::boot_services;
constexpr Guid windows{0xbd,0x9a,0xfa,0x77,0x59,0x03,0x32,0x4d,0xbd,0x60,0x28,0xf4,0xe7,0x8f,0x78,0x4b};
constexpr Guid mirror{0xe0,0xe2,0x9b,0x7b,0x8a,0xe2,0x97,0x41,0xad,0x3e,0x32,0xf0,0x62,0xf9,0x46,0x2c};
constexpr Guid unlock{0x6f,0x22,0xec,0xea,0xa3,0xc9,0x7a,0x47,0xa8,0x26,0xdd,0xc7,0x16,0xcd,0xc0,0xe3};
constexpr Guid queried_protocol{0xb4,0xe8,0x47,0x61,0x82,0xf3,0x82,0x49,0x93,0x8e,0x2e,0xca,0x5e,0x52,0xf6,0x5b};
constexpr auto database = QssdUefiVariables::image_security_guid;

void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        auto prefix = (std::filesystem::temp_directory_path() / "prime-uefi-requests-XXXXXX").string();
        check(::mkdtemp(prefix.data()),"cannot create isolated NVRAM directory");
        path = prefix;
    }
    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path,ignored);
    }
};

enum Operation { Read, Erase, Locate };
struct Request {
    unsigned sequence;
    Operation operation;
    const Guid& guid;
    std::u16string_view key;
    unsigned capacity;
};

// The 38 EFI_NOT_FOUND replies in Windows 10 x64 es-MX, in trace order.
// Reads with capacity zero have a null data pointer. Each read supplied Attributes.
// The trace recorded the GUID but not the capacity for its LocateHandle call.
constexpr Request requests[] = {
    {262,Read,database,u"db",0},
    {292,Read,windows,u"RevocationList",0},
    {293,Read,windows,u"CurrentActivePolicy",0},
    {294,Read,windows,u"CurrentPolicy",0},
    {298,Read,windows,u"CurrentPolicy",0},
    {333,Read,windows,u"SecureBootPlatformID",0},
    {334,Read,windows,u"BootDebugPolicyApplied",1},
    {336,Read,database,u"db",0},
    {337,Read,windows,u"RevocationList",0},
    {2705,Read,windows,u"WindowsBootChainSvn",0},
    {3080,Read,windows,u"Kernel_CI_SKU_UNLOCKED",0},
    {3081,Erase,windows,u"RevokeSiPolicyVersion",0},
    {3082,Erase,windows,u"RevokeSiPolicyUpdateSigners",0},
    {3083,Erase,windows,u"RvkSiPolicyVersion",0},
    {3084,Erase,windows,u"RvkSiPolicyUpdateSigners",0},
    {3085,Read,windows,u"BootingDeviceTypeInfo",0},
    {3086,Read,windows,u"BootingDeviceTypeInfo",0},
    {3088,Read,database,u"db",0},
    {3089,Read,windows,u"SiPolicyOneTimeFix",0},
    {3090,Read,windows,u"SiPolicyVersion",0},
    {3091,Read,windows,u"SkuSiPolicyVersion",0},
    {3092,Read,windows,u"WinSiPolicyVersion",0},
    {3093,Read,windows,u"ATPSiPolicyVersion",0},
    {3094,Read,windows,u"DriverSiPolicyVersion",0},
    {3095,Read,windows,u"SiPolicyOneTimeFix",0},
    {3097,Read,windows,u"CiPolicyIDs",0},
    {3098,Read,windows,u"WinSiPolicyVersion",0},
    {3099,Read,database,u"dbx",0},
    {3100,Read,database,u"db",0},
    {3110,Read,windows,u"VbsPolicyDisabled",0},
    {3111,Read,windows,u"VbsPolicy",0},
    {3123,Locate,queried_protocol,u"",0},
    {3137,Read,mirror,u"MirrorCurrent",5},
    {3138,Read,unlock,u"UnlockID",32},
    {3140,Read,unlock,u"UnlockIDCopy",32},
    {3172,Erase,windows,u"ConfigCIPolicyIndiv",0},
    {3173,Read,windows,u"Kernel_Lsa_Cfg_Flags_Cleared",0},
    {3357,Read,windows,u"Kernel_Lsa_Cfg_Flags",4},
};

class Guest {
public:
    explicit Guest(const std::filesystem::path& journal) : pc(32ULL << 20), firmware(pc,journal) {
        firmware.self_test();
        constexpr std::array<std::uint8_t,3> body{0xff,0xd0,0xf4};  // CALL RAX; HLT
        pc.cpu.memory.write_block(code,body.data(),body.size());
    }

    std::uint64_t call(std::uint64_t table, unsigned slot, std::uint64_t a, std::uint64_t b,
                       std::uint64_t c, std::uint64_t d, std::uint64_t e) {
        return invoke(pc.cpu.read64(table + 24 + slot*8),a,b,c,d,e);
    }

    std::uint64_t invoke(std::uint64_t address, std::uint64_t a, std::uint64_t b,
                         std::uint64_t c, std::uint64_t d, std::uint64_t e) {
        auto& cpu = pc.cpu;
        cpu.regs[0] = address;
        cpu.regs[1] = a; cpu.regs[2] = b; cpu.regs[8] = c; cpu.regs[9] = d;
        cpu.regs[4] = stack;
        cpu.write64(stack+32,e);
        cpu.eip = code;
        cpu.halted = false;
        pc.run(32);
        check(cpu.halted && !cpu.fault,"AMD64 EFI service did not return to the guest");
        return cpu.regs[0];
    }

    void key(const Guid& guid, std::u16string_view text) {
        pc.cpu.memory.write_block(vendor,guid.data(),guid.size());
        for (std::size_t i=0; i<text.size(); ++i) pc.cpu.write16(name+i*2,text[i]);
        pc.cpu.write16(name+text.size()*2,0);
    }

    std::uint64_t read(unsigned capacity) {
        pc.cpu.write64(size,capacity);
        return call(rt,6,name,vendor,attributes,size,capacity ? data : 0);
    }

    cosmic_pc::PcMachine pc;
    QssdUefiEntry firmware;
private:
    static constexpr std::uint64_t code = 0x90000, stack = 0x98000;
};

void replay(Guest& g) {
    std::array<std::uint8_t,32> canary;
    canary.fill(0xa5);
    auto& cpu = g.pc.cpu;
    unsigned reads=0, deletes=0, protocols=0, answered=0;
    for (const auto& r : requests) {
        g.key(r.guid,r.key);
        cpu.write32(attributes,0x5aa55aa5);
        cpu.write64(size,r.capacity);
        cpu.memory.write_block(data,canary.data(),canary.size());
        std::uint64_t result;
        switch (r.operation) {
        case Read: result = g.read(r.capacity); ++reads; break;
        case Erase: result = g.call(rt,8,name,vendor,0,0,0); ++deletes; break;
        case Locate: result = g.call(bs,19,2,vendor,0,size,0); ++protocols; break;
        }
        std::array<std::uint8_t,32> actual{};
        cpu.memory.read_block(data,actual.data(),actual.size());
#ifndef PRIME_REPLAY_V75
        if (r.sequence == 3137) {
            auto expected = canary;
            const std::array<std::uint8_t,5> capability{1,0,0,0,1}; // Version 1, no memory mirroring
            std::copy(capability.begin(),capability.end(),expected.begin());
            check(result == 0 && actual == expected && cpu.read32(attributes) == 7 &&
                  cpu.read64(size) == capability.size(),"MirrorCurrent did not report the actual memory capability");
            ++answered;
            continue;
        }
#endif
        if (result != missing || actual != canary || cpu.read32(attributes) != 0x5aa55aa5 ||
            cpu.read64(size) != r.capacity)
            throw std::runtime_error("unexpected status or guest output at trace row " + std::to_string(r.sequence));
    }
    check(reads == 32 && deletes == 5 && protocols == 1,"incomplete trace");
#ifndef PRIME_REPLAY_V75
    const auto& counts = g.firmware.evidence().not_found;
    check(answered == 1 && counts.get_variable == reads - answered && counts.set_variable == deletes && counts.locate_handle == protocols &&
          !counts.locate_handle_buffer && !counts.locate_protocol,"firmware did not account for all absent objects");
#endif
    std::cout << "TRACE_REPLAY_PASS GetVariable=" << reads << " SetVariable_delete=" << deletes
              << " LocateHandle=" << protocols << " answered=" << answered << " not_found="
              << reads+deletes+protocols-answered << " absent_data_intact=1\n";
}

void known_protocol(Guest& g) {
    constexpr Guid text_output{0xc2,0x77,0x74,0x38,0xc7,0x69,0xd2,0x11,0x8e,0x39,0x00,0xa0,0xc9,0x69,0x72,0x3b};
    g.key(text_output,u"");
    g.pc.cpu.write64(size,0);
    check(g.call(bs,19,2,vendor,0,size,0) == small && g.pc.cpu.read64(size) == 8,
          "cannot negotiate the console handle count");
    check(g.call(bs,19,2,vendor,0,size,data) == 0 && g.pc.cpu.read64(data) == QssdUefiServices::console_handle,
          "cannot enumerate the text output handle");
    check(g.call(bs,16,QssdUefiServices::console_handle,vendor,data,0,0) == 0 &&
          g.pc.cpu.read64(data) == QssdUefiServices::console_output,"console did not open its actual interface");
    const auto output = g.pc.cpu.read64(data);
    const auto query_mode = g.pc.cpu.read64(output+24);
    check(!g.invoke(query_mode,output,0,data,size,0) && g.pc.cpu.read64(data) == QssdUefiText::columns &&
          g.pc.cpu.read64(size) == QssdUefiText::rows,"could not query the real console mode");
    std::cout << "CONSOLE_DISCOVERY_PASS columns=" << g.pc.cpu.read64(data)
              << " rows=" << g.pc.cpu.read64(size) << '\n';
}

void variable_lifecycle(Guest& g) {
    constexpr unsigned nv_bs_rt=7, bs_only=2;
    g.key(windows,u"PrimeVariableReplayTest");
    g.pc.cpu.write32(data,0x78563412);
    check(g.call(rt,8,name,vendor,nv_bs_rt,4,data) == 0,"could not save test variable");
    check(g.read(0) == small && g.pc.cpu.read64(size) == 4 && g.pc.cpu.read32(attributes) == nv_bs_rt,
          "GetVariable did not return the stored length and attributes on probe");
    g.pc.cpu.write32(data,0);
    check(g.read(4) == 0 && g.pc.cpu.read32(data) == 0x78563412,"stored data changed");
    const auto erase_status = g.call(rt,8,name,vendor,bs_only,0,0);
    const auto reread = g.read(4);
    std::cout << std::hex << "MISMATCHED_DELETE status=0x" << erase_status << " reread=0x" << reread
              << std::dec << '\n';
    check(erase_status == invalid && reread == 0 && g.pc.cpu.read32(data) == 0x78563412 &&
          g.pc.cpu.read32(attributes) == nv_bs_rt,"mismatched delete must preserve existing NVRAM");
    check(g.call(rt,8,name,vendor,0,0,0) == 0 && g.read(4) == missing &&
          g.call(rt,8,name,vendor,0,0,0) == missing,"absent and present deletion results differ");
    std::cout << "VARIABLE_LIFECYCLE_PASS\n";
}

#ifndef PRIME_REPLAY_V75
void mirror_runtime(Guest& g) {
    auto& cpu = g.pc.cpu;
    g.key(mirror,u"MirrorCurrent");
    check(g.read(0) == small && cpu.read64(size) == 5 && cpu.read32(attributes) == 7,
          "cannot probe the five-byte memory mirroring report");
    cpu.write64(data,~std::uint64_t{});
    check(g.call(rt,8,name,vendor,7,5,data) == (error|8) &&
          g.call(rt,8,name,vendor,0,0,0) == (error|8),"the driver can change the firmware-owned memory report");

    // Start enumeration with the empty UTF-16 key, as required by EFI.
    g.key({},u"");
    bool reported = false;
    for (unsigned n=0; n<256; ++n) {
        cpu.write64(size,256);
        const auto status = g.call(rt,7,size,name,vendor,0,0);
        if (status == missing) break;
        check(status == 0,"variable enumeration failed");
        if (cpu.read64(size) != sizeof(u"MirrorCurrent")) continue;
        Guid returned{};
        cpu.memory.read_block(vendor,returned.data(),returned.size());
        bool match = returned == mirror;
        constexpr std::u16string_view wanted=u"MirrorCurrent";
        for (std::size_t i=0; match && i<wanted.size(); ++i) match = cpu.read16(name+i*2) == wanted[i];
        if (match) { reported = true; break; }
    }
    check(reported,"MirrorCurrent was missing from the guest's variable enumeration");

    cpu.write64(size,4096);
    check(g.call(bs,4,size,0x94000,attributes,attributes+8,attributes+16) == 0 &&
          g.call(bs,26,QssdUefiServices::image_handle,cpu.read64(attributes),0,0,0) == 0 &&
          g.firmware.evidence().exited,"failed to leave EFI boot services");
    g.key(mirror,u"MirrorCurrent");
    check(!g.read(5) && cpu.read32(attributes) == 7 && cpu.read32(data) == 1 && cpu.read8(data+4) == 1,
          "runtime EFI returned a different mirroring capability");
    std::cout << "MIRROR_CURRENT_PASS bytes=0100000001 attributes=7 protected=1 enumerated=1 runtime=1\n";
}
#endif
}

int main() try {
    TempDirectory temp;
    Guest guest(temp.path/"variables.rqvd");
    replay(guest);
    known_protocol(guest);
    variable_lifecycle(guest);
#ifndef PRIME_REPLAY_V75
    mirror_runtime(guest);
#endif
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
