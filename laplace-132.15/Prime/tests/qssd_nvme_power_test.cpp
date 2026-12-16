#include "qssd_nvme_installer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using reverse_windows::QssdNvme;
constexpr unsigned depth = 8, asq = 0x1000, acq = 0x2000, iosq = 0x3000, iocq = 0x4000, data = 0x5000;

struct Disk final : reverse_windows::BlockDisk {
    std::array<std::uint8_t,512> sector{};
    std::uint64_t sectors() const noexcept override { return 1; }
    std::uint64_t bytes() const noexcept override { return sector.size(); }
    bool read_bytes(std::uint64_t offset, std::uint8_t* dest, std::size_t n) override {
        if (offset > bytes() || n > bytes() - offset) return false;
        std::memcpy(dest,sector.data() + offset,n);
        return true;
    }
    bool read(std::uint64_t lba, std::uint16_t count, std::uint8_t* dest) override {
        return lba == 0 && count == 1 && read_bytes(0,dest,sector.size());
    }
    bool write(std::uint64_t lba, std::uint16_t count, const std::uint8_t* src) override {
        if (lba || count != 1) return false;
        std::memcpy(sector.data(),src,sector.size());
        return true;
    }
    bool flush() override { return true; }
};
}

int main() {
    Disk disk;
    std::array<std::uint8_t,0x6000> ram{};
    const auto fits = [&](std::uint64_t at,std::size_t n) { return at <= ram.size() && n <= ram.size() - at; };
    QssdNvme device(disk,[&](auto at,auto dest,auto n) {
        if (!fits(at,n)) return false;
        std::memcpy(dest,ram.data() + at,n);
        return true;
    },[&](auto at,auto src,auto n) {
        if (!fits(at,n)) return false;
        std::memcpy(ram.data() + at,src,n);
        return true;
    },{}, {},QssdNvme::Access::ReadWrite);

    const auto get = [&](unsigned at,unsigned n) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < n; ++i) value |= std::uint32_t(ram.at(at+i)) << (i*8);
        return value;
    };
    const auto put = [&](unsigned at,std::uint64_t value,unsigned n) {
        for (unsigned i = 0; i < n; ++i) ram.at(at+i) = std::uint8_t(value >> (i*8));
    };
    const auto reg = [&](unsigned off,unsigned width,std::uint64_t value) {
        device.write_mmio(QssdNvme::initial_bar + off,width,value);
    };
    std::array<unsigned,2> positions{};
    unsigned submitted = 0, failures = 0;
    const auto enable = [&] {
        positions.fill(0);
        std::fill(ram.begin(),ram.end(),0);
        device.set_config(4,2,6);
        reg(0x24,4,((depth-1) << 16) | (depth-1));
        reg(0x28,8,asq);
        reg(0x30,8,acq);
        reg(0x14,4,0x00460001);
    };
    const auto command = [&](unsigned qid,unsigned opcode,std::uint32_t nsid,std::uint32_t cdw10,
                             std::uint32_t cdw11,unsigned prp,unsigned status) {
        const auto index = positions.at(qid)++, slot = index % depth, head = (slot+1) % depth;
        const auto cmd = (qid ? iosq : asq) + slot*64;
        const auto cqe = (qid ? iocq : acq) + slot*16;
        const auto cid = ++submitted;
        std::fill_n(ram.data()+cmd,64,0);
        ram[cmd] = std::uint8_t(opcode);
        put(cmd+2,cid,2);
        put(cmd+4,nsid,4);
        put(cmd+24,prp,8);
        put(cmd+40,cdw10,4);
        put(cmd+44,cdw11,4);
        reg(0x1000+qid*8,4,head);
        const auto raw = get(cqe+14,2);
        if ((raw & 1) != (1U ^ ((index / depth) & 1)) || get(cqe+12,2) != cid ||
            get(cqe+10,2) != qid || get(cqe+8,2) != head) throw std::runtime_error("invalid CQE");
        if ((raw >> 1) != status) {
            ++failures;
            std::cerr << "CID " << cid << " CDW10 " << cdw10 << " CDW11 " << cdw11
                      << " returned " << (raw >> 1) << ", expected " << status << '\n';
        }
        reg(0x1004+qid*8,4,head);
        return get(cqe,4);
    };
    const auto set = [&](unsigned cdw11,unsigned status) { command(0,9,0,2,cdw11,0,status); };
    const auto current = [&](unsigned expected,unsigned nsid = 0) {
        const auto actual = command(0,10,nsid,2,0,0,0);
        if (actual != expected) {
            ++failures;
            std::cerr << "Get Current returned " << actual << ", expected " << expected << '\n';
        }
    };

    enable();
    command(0,6,0,1,0,data,0);
    if (get(data+263,1) != 0 || (get(data+520,2) & 16) || (get(data+265,1) & 1))
        throw std::runtime_error("Identify disagrees with PS0-only, volatile power management without APST");
    command(0,2,UINT32_MAX,0x007f00c1,0,data,2);
    command(0,10,0,12,0,0,2);
    command(0,2,UINT32_MAX,0x007f0002,0,data,0);
    current(0);
    for (unsigned wh = 0; wh <= 2; ++wh) {
        set(wh << 5,0);
        current(wh << 5);
    }
    for (unsigned ps = 1; ps <= 31; ++ps) {
        set(32 | ps,2);
        current(64);
    }
    for (unsigned wh = 3; wh <= 7; ++wh) {
        set(wh << 5,2);
        current(64);
    }
    set(1U << 8,2);
    set(1U << 31,2);
    command(0,9,0,0x80000002,0,0,0x10d);
    for (unsigned sel = 1; sel <= 7; ++sel) command(0,10,0,(sel << 8) | 2,0,0,2);
    command(0,9,1,2,0,0,0x10f);
    command(0,9,2,2,0,0,0x0b);
    command(0,10,2,2,0,0,0x0b);
    current(64,1);
    current(64,UINT32_MAX);
    command(0,9,UINT32_MAX,2,32,0,0);
    current(32);

    const auto q = ((depth-1) << 16) | 1;
    command(0,5,0,q,1,iocq,0);
    command(0,1,0,q,(1U << 16) | 1,iosq,0);
    std::array<std::uint8_t,512> pattern{};
    for (unsigned i = 0; i < pattern.size(); ++i) pattern[i] = std::uint8_t(i ^ (i >> 3));
    std::copy(pattern.begin(),pattern.end(),ram.begin()+data);
    command(1,1,1,0,0,data,0);
    std::fill_n(ram.data()+data,pattern.size(),0);
    command(1,2,1,0,0,data,0);
    if (!std::equal(pattern.begin(),pattern.end(),ram.begin()+data)) throw std::runtime_error("I/O mismatch");
    reg(0x14,4,0);
    enable();
    current(0);
    set(64,0);
    device.reset();
    enable();
    current(0);
    std::cout << "commands=" << submitted << " unsupported_ps_tested=31 legal_wh_tested=3"
              << " reserved_wh_tested=5 io_write_read_bytes=512 mismatches=" << failures << '\n';
    return failures != 0;
}
