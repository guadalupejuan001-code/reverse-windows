#pragma once
#include "android_boot_session.hpp"

namespace reverse_windows::prime_pc {
using Session = AndroidBootSession;
using Path = std::filesystem::path;
static_assert(Session::kPrimeRamBytes == (64ULL << 30));
static_assert(Session::kPrimeCpuTopology.cores == 8 && Session::kPrimeCpuTopology.threads_per_core == 2);
static_assert(Session::kPrimeQssdBytes == 2000000000000ULL);

inline Path qssd(const Path& dir) { return dir / "pc.rqvd"; }

// This runs the motherboard POST with a separate CPU. The disk is only opened
// read-only for the sector and NVMe Identify checks. No guest code is loaded.
inline std::string post(const Path& dir, Session::RamProfile profile) {
    auto path = qssd(dir);
    if (!std::filesystem::exists(path)) QssdDisk::create_bytes(path,Session::kPrimeQssdBytes);
    return Session::check_hardware(path,-1,0,{},profile,{},Session::kPrimeCpuTopology,true);
}

// A missing descriptor is an explicit disk-only boot. No fallback, initrd,
// injected command line, automatic partitioning, guest agent or forwarded port.
inline std::unique_ptr<Session> boot(const Path& dir, int fd, std::uint64_t bytes,
                                    Session::RamProfile profile) {
    const bool optical = fd >= 0;
    if (optical != (bytes != 0) || fd < -1)
        throw std::invalid_argument("Descriptor o tamaño de la ISO inválido.");
    const auto disk = qssd(dir);
    const bool fresh = !std::filesystem::exists(disk);
    if (fresh && !optical) throw std::runtime_error("QSSD vacío. Arranca con una ISO para instalar.");
    auto pc = std::make_unique<Session>(disk,0, optical ? Session::BootSource::UefiUsbInstaller
                                                        : Session::BootSource::UefiDisk,
        fd,bytes,profile,Path{},dir/"vram.rqvd",Path{},Session::kPrimeCpuTopology,true,
        Session::kPrimeCpuClock,fresh ? Session::kPrimeQssdBytes : 0,
        Session::OpticalAccess::EtherConnectors,false,std::vector<std::uint8_t>{},false,
        PcMotherboardC06::RtcClock::Standard,cosmic_pc::Cpu::EtherBranchMode::Prepare,
        cosmic_pc::Cpu::LaplaceCycleMode::Act,ProcessorIdentity::clamp(4));
    pc->enable_com1();
    pc->enable_open_bus();
    pc->declare_sse41();
    pc->enable_pc_details();
    pc->enable_laplace_stream();
    pc->kd_serial().connected(true);
    return pc;
}
}
