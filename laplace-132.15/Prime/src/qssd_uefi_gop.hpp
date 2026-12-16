#pragma once

#include "qssd_uefi_memory.hpp"

namespace reverse_windows {

class QssdUefiGop final {
public:
    using Guid = std::array<std::uint8_t,16>;
    static constexpr Guid guid{0xde,0xa9,0x42,0x90,0xdc,0x23,0x38,0x4a,
                               0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a};
    static constexpr Guid edid_active_guid{0x56,0x10,0x8c,0xbd,0x36,0x9f,0xec,0x44,
                                           0x92,0xa8,0xa6,0x33,0x7f,0x81,0x79,0x86};
    static constexpr Guid edid_discovered_guid{0xf6,0x34,0x0c,0x1c,0x80,0xd3,0xfa,0x41,
                                               0xa0,0x49,0x8a,0xd0,0x6c,0x1a,0x66,0xaa};
    static constexpr std::uint64_t handle = 2, interface = 0x81600;
    static constexpr std::uint64_t edid_interface = 0x81720;
    static constexpr unsigned Query=100, Set=101, Blt=102;
    static constexpr std::uint64_t invalid = (1ULL << 63) | 2, no_memory = (1ULL << 63) | 9;

    explicit QssdUefiGop(cosmic_pc::PcMachine& pc) : pc_(pc) {}
    bool available() const noexcept { return cosmic_pc::PcVideo::available(pc_.cpu.memory); }
    unsigned mode() const noexcept { return mode_; }
    bool active() const noexcept { return pc_.video_info().graphics; }
    std::uint64_t blits() const noexcept { return blits_; }
    std::uint64_t controller_path() const noexcept { return path; }
    void ensure_active() { if (!active()) (void)set_mode(mode_); }

    template <class Thunk>
    void initialize(Thunk thunk) {
        mode_ = 1;
        blits_ = 0;
        if (!available()) return;
        std::array<std::uint8_t,32> protocol{};
        put(protocol.data(),thunk(Query),8);
        put(protocol.data() + 8,thunk(Set),8);
        put(protocol.data() + 16,thunk(Blt),8);
        put(protocol.data() + 24,mode_table,8);
        pc_.cpu.memory.write_block(interface,protocol.data(),protocol.size());
        // EFI hardware vendor device path for the firmware framebuffer.
        std::array<std::uint8_t,24> device_path{1,4,20,0,0x57,0x52,0x58,0x55,0x45,0x46,0x49,0x47,
                                                0x9e,0x21,0x74,0x41,0xaa,0x93,0x31,0xb0,0x7f,0xff,4,0};
        pc_.cpu.memory.write_block(path,device_path.data(),device_path.size());
        publish_mode();
        publish_edid();
    }

    std::uint64_t set_mode(std::uint64_t mode) {
        if (mode >= modes.size()) return (1ULL << 63) | 3;
        if (!pc_.set_firmware_framebuffer(modes[mode].width,modes[mode].height)) return no_memory;
        mode_ = static_cast<unsigned>(mode);
        publish_mode();
        return 0;
    }
    std::uint64_t query(QssdUefiMemory& memory,std::uint64_t mode,std::uint64_t size,std::uint64_t result) {
        if (mode >= modes.size() || !memory.can_access(size,8) || !memory.can_access(result,8)) return invalid;
        const auto address = memory.allocate(0,QssdUefiMemory::BootData,1,0,QssdUefiMemory::Owned::Pool);
        if (!address) return no_memory;
        const auto info = mode_info(static_cast<unsigned>(mode));
        pc_.cpu.memory.write_block(*address,info.data(),info.size());
        put_number(size,info.size());
        put_number(result,*address);
        return 0;
    }
    std::uint64_t blit(QssdUefiMemory& memory,std::uint64_t source,std::uint64_t operation,
                       const std::array<std::uint64_t,7>& a) {
        const auto [sx,sy,dx,dy,width,height,delta] = a;
        const auto info = pc_.video_info();
        if (!info.graphics || operation > 3 || !width || !height || width > info.width || height > info.height)
            return invalid;
        if (operation != 2 && (dx > info.width - width || dy > info.height - height)) return invalid;
        if ((operation == 1 || operation == 3) && (sx > info.width - width || sy > info.height - height))
            return invalid;
        const auto row_bytes = width * 4;
        const auto pitch = delta ? delta : row_bytes;
        const auto bx = operation == 1 ? dx : sx;
        const auto by = operation == 1 ? dy : sy;
        std::uint64_t buffer = source;
        if (operation == 0) {
            if (!memory.can_access(source,4)) return invalid;
        } else if (operation != 3) {
            if (bx > (UINT64_MAX - row_bytes) / 4 || bx * 4 + row_bytes > pitch ||
                by > UINT64_MAX - height || by + height - 1 > (UINT64_MAX - bx * 4 - row_bytes) / pitch ||
                source > UINT64_MAX - (by * pitch + bx * 4)) return invalid;
            buffer = source + by * pitch + bx * 4;
            if (!memory.can_access(buffer,(height - 1) * pitch + row_bytes)) return invalid;
        }
        auto& ram = pc_.cpu.memory;
        const auto address = [&](std::uint64_t x,std::uint64_t y) {
            return info.physical_address + y * info.pitch + x * 4;
        };
        if (operation == 0) {
            ram.read_block(source,row_.data(),4);
            for (std::uint64_t i = 4; i < row_bytes; i += 4)
                std::copy_n(row_.data(),4,row_.data() + i);
        }
        const bool backwards = operation == 3 && dy > sy && dy - sy < height;
        for (std::uint64_t i = 0; i < height; ++i) {
            const auto y = backwards ? height - i - 1 : i;
            if (operation == 1 || operation == 3) ram.read_block(address(sx,sy + y),row_.data(),row_bytes);
            if (operation == 2) ram.read_block(buffer + i * pitch,row_.data(),row_bytes);
            const auto target = operation == 1 ? buffer + i * pitch : address(dx,dy + y);
            ram.write_block(target,row_.data(),row_bytes);
        }
        ++blits_;
        return 0;
    }

private:
    struct Resolution { unsigned width,height; };
    static constexpr std::array<Resolution,5> modes{{{800,600},{1024,768},{1280,720},{1920,1080},{2340,1080}}};
    static constexpr std::uint64_t mode_table = interface + 32, info_table = mode_table + 40;
    static constexpr std::uint64_t path = 0x81700;
    static constexpr std::uint64_t edid_table = edid_interface + 16;
    cosmic_pc::PcMachine& pc_;
    std::array<std::uint8_t,2340 * 4> row_{};
    unsigned mode_ = 1;
    std::uint64_t blits_ = 0;

    static void put(std::uint8_t* p,std::uint64_t value,unsigned size) {
        for (unsigned i = 0; i < size; ++i) p[i] = std::uint8_t(value >> (i * 8));
    }
    void put_number(std::uint64_t address,std::uint64_t value) {
        std::array<std::uint8_t,8> bytes{};
        put(bytes.data(),value,8);
        pc_.cpu.memory.write_block(address,bytes.data(),bytes.size());
    }
    static std::array<std::uint8_t,36> mode_info(unsigned mode) {
        std::array<std::uint8_t,36> info{};
        put(info.data() + 4,modes[mode].width,4);
        put(info.data() + 8,modes[mode].height,4);
        put(info.data() + 12,1,4); // BGRX, one byte per channel.
        put(info.data() + 32,modes[mode].width,4);
        return info;
    }
    void publish_mode() {
        const auto info = mode_info(mode_);
        std::array<std::uint8_t,40> state{};
        put(state.data(),modes.size(),4);
        put(state.data() + 4,mode_,4);
        put(state.data() + 8,info_table,8);
        put(state.data() + 16,info.size(),8);
        put(state.data() + 24,cosmic_pc::PcVideo::kFramebufferAddress,8);
        put(state.data() + 32,std::uint64_t(modes[mode_].width) * modes[mode_].height * 4,8);
        pc_.cpu.memory.write_block(mode_table,state.data(),state.size());
        pc_.cpu.memory.write_block(info_table,info.data(),info.size());
    }
    void publish_edid() {
        // The virtual panel's preferred timing is the default GOP mode, 1024x768 at 60 Hz.
        std::array<std::uint8_t,128> edid{};
        std::fill_n(edid.begin() + 1,6,0xff);
        edid[8] = 0x4a; edid[9] = 0xd7; // Manufacturer letters RVW.
        edid[10] = 1;
        edid[16] = 1; edid[17] = 36;
        edid[18] = 1; edid[19] = 3;
        edid[20] = 0x80; edid[23] = 0xff; edid[24] = 0x02;
        edid[35] = 1; edid[36] = 8; // Supported established timings only.
        std::fill_n(edid.begin() + 38,16,1);
        constexpr std::array<std::uint8_t,18> preferred{
            0x64,0x19,0x00,0x40,0x41,0x00,0x26,0x30,0x18,0x88,0x36,0,0,0,0,0,0,0x18};
        std::copy(preferred.begin(),preferred.end(),edid.begin() + 54);
        constexpr std::array<std::uint8_t,18> name{
            0,0,0,0xfc,0,'P','r','i','m','e',' ','P','a','n','e','l','\n',' '};
        std::copy(name.begin(),name.end(),edid.begin() + 72);
        edid[93] = edid[111] = 0x10; // Unused descriptor slots.
        for (unsigned i = 0; i < edid.size() - 1; ++i) edid.back() -= edid[i];

        std::array<std::uint8_t,16> descriptor{};
        put(descriptor.data(),edid.size(),4);
        put(descriptor.data() + 8,edid_table,8);
        pc_.cpu.memory.write_block(edid_interface,descriptor.data(),descriptor.size());
        pc_.cpu.memory.write_block(edid_table,edid.data(),edid.size());
    }
};

} // namespace reverse_windows
