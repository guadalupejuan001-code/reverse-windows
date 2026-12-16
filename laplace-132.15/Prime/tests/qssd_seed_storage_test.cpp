#include "qssd_disk.hpp"
#include "ether_coordinate_field.hpp"

#include <fstream>
#include <iostream>

namespace {

using reverse_windows::QssdDisk;
using Access = QssdDisk::Access;
using Bytes = std::vector<std::uint8_t>;
constexpr auto page = QssdDisk::kBlockSize;
constexpr auto capacity = 2'000'000'000'000ULL;
constexpr auto seed = reverse_windows::qssd_seed::system_seed;
constexpr auto first = capacity / page - 256;
constexpr auto repeat_pages = 141U;
constexpr auto fixture_pages = repeat_pages + 10;

void need(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}

struct TempDirectory {
    std::filesystem::path path;
    TempDirectory() {
        auto name=(std::filesystem::temp_directory_path()/"qssd-seed-XXXXXX").string();
        auto* result=::mkdtemp(name.data());
        if(!result)throw std::runtime_error("Create QSSD seed test directory");
        path=result;
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path,error);
    }
};

void read_exact(QssdDisk& disk,std::uint64_t offset,const Bytes& expected,const char* message) {
    Bytes actual(expected.size());
    need(disk.read_bytes(offset,actual.data(),actual.size())&&actual==expected,message);
}

Bytes fixture() {
    Bytes data(fixture_pages*page);
    std::fill_n(data.begin(),repeat_pages*page,0x35);
    const auto dense=repeat_pages*page;
    const mundo_x::EtherCoordinateRule unrelated{seed+1,(first+repeat_pages)*page/8};
    unrelated.read(0,data.data()+dense,page);
    const mundo_x::EtherCoordinateRule generated{seed,(first+repeat_pages+1)*page/8};
    const auto exact=dense+page;
    generated.read(0,data.data()+exact,page);
    // A changed coordinate block must keep the exact correction after reopen.
    data[exact+13]^=0x83;
    data[exact+2017]^=0x27;
    std::copy_n(data.begin()+exact,page,data.begin()+exact+page);
    const auto sparse=exact+2*page;
    std::fill_n(data.begin()+sparse+601,147,0xef);
    data[sparse+3199]=0x6d;
    // The remaining zero pages overwrite a nonzero block in the old journal.
    return data;
}

void check_malformed_rule() {
    using namespace reverse_windows::qssd_seed;
    using reverse_windows::qssd_seed::detail::JointRegister;
    const mundo_x::EtherCoordinateRule origin{seed,first*page/8};
    std::array<std::uint8_t,page> expected{},actual{};
    origin.read(0,expected.data(),expected.size());
    const auto recipe=encode(expected.data(),seed,first);
    need(recipe.size()==18&&decode(recipe,actual.data())&&actual==expected,
         "QSSD reconstructs a coordinate directly from its stored seed");
    auto invalid=recipe;
    invalid.push_back(0xff);
    need(!decode(invalid,actual.data()),"Reject incomplete XOR run");
    const auto start = JointRegister::Ket::payload_bytes / 8 - 1;
    constexpr auto count = 4;
    for (std::size_t i = start; i < start + count; ++i) expected[i * 8] ^= 0x5a;
    const auto changed = encode(expected.data(), seed, first);
    need(changed.size() == 18 + 4 + count * 8 && changed[18] == start && changed[20] == count &&
         decode(changed, actual.data()) && actual == expected,
         "Joint projection preserves one exact journal run across two packed registers");

    JointRegister core(JointRegister::Ket::qubits, JointRegister::Ket::qubits,
                       sizeof(JointRegister::Ket));
    JointRegister::Ket original{}, mask{};
    std::copy_n(expected.begin(), original.bits.size(), original.bits.begin());
    mask.bits.fill(0xaa);
    core.set_basis(original);
    core.apply_xor(mask);
    for (std::size_t i = 0; i < mask.bits.size(); ++i)
        need(core.basis().bits[i] == (original.bits[i] ^ mask.bits[i]), "Exact Joint XOR permutation");
    core.apply_xor(mask);
    need(core.basis() == original, "Joint XOR inverse restores all 1024 bits");
}

void check_volume(const std::filesystem::path& directory) {
    const auto old=directory/"original.rqvd", seeded=directory/"semilla.rqvd";
    const Bytes vintage(page,0xd9);
    constexpr auto replaced=first+fixture_pages-1;
    QssdDisk::create_bytes(old,capacity);
    {
        QssdDisk disk(old);
        need(disk.write_bytes(replaced*page,vintage.size(),vintage.data())&&disk.checkpoint(),
             "Prepare pre-seed journal and v1 checkpoint");
    }
    std::filesystem::copy_file(old,seeded);
    std::filesystem::copy_file(old.string()+".rqix",seeded.string()+".rqix");
    auto expected=fixture();
    std::uint64_t legacy_bytes=0, seeded_bytes=0;
    {
        QssdDisk disk(old);
        need(disk.write_bytes(first*page,expected.size(),expected.data()),"Write legacy comparison volume");
        legacy_bytes=disk.stats().physical_bytes;
    }
    QssdDisk::SeedStats seed_stats;
    {
        QssdDisk disk(seeded,Access::ReadWrite,{},seed);
        need(disk.recovery_stats().used_checkpoint,"New reader accepts an existing v1 checkpoint");
        read_exact(disk,replaced*page,vintage,"Open an existing disk without conversion");
        need(disk.write_bytes(first*page,expected.size(),expected.data()),"Write mixed seeded, raw and zero ranges");
        read_exact(disk,first*page,expected,"Seed rules reconstruct bytes while mounted");
        const auto stats=disk.stats();
        seed_stats=stats.seeds;
        seeded_bytes=stats.physical_bytes;
        need(stats.raw_blocks==1&&seed_stats.records==4&&seed_stats.blocks==fixture_pages-1,
             "Select compact ranges, coordinate corrections and raw fallback");
        need(seeded_bytes<legacy_bytes&&disk.xor_summary().nonzero_blocks==repeat_pages+4,
             "Ranges save journal bytes and zero overwrites leave the same logical map");
        need(disk.checkpoint(),"Commit seed-aware checkpoint");
    }
    const auto index=seeded.string()+".rqix";
    {
        QssdDisk disk(seeded,Access::ReadOnly);
        need(disk.recovery_stats().used_checkpoint&&disk.stats().seeds.blocks==seed_stats.blocks&&
             disk.stats().seeds.payload_bytes==seed_stats.payload_bytes,
             "Checkpoint keeps the range index and encoding counters");
        read_exact(disk,first*page,expected,"Restore seed ranges from the checkpoint");
    }
    std::filesystem::remove(index);
    const Bytes sector(QssdDisk::kSectorSize,0x77);
    constexpr auto range_member = 72*page+QssdDisk::kSectorSize;
    constexpr auto last=capacity-QssdDisk::kSectorSize;
    {
        QssdDisk disk(seeded,Access::ReadWrite,{},seed);
        need(!disk.recovery_stats().used_checkpoint&&disk.stats().seeds.blocks==seed_stats.blocks,
             "Replay regular and seeded records without a sidecar");
        read_exact(disk,first*page,expected,"Restore content from journal alone");
        need(disk.write_bytes(first*page+range_member,sector.size(),sector.data())&&
             disk.write(disk.sectors()-1,1,sector.data())&&disk.flush(),
             "Overwrite one sector inside a range and persist the last sector of 2 TB");
        need(!disk.write(disk.sectors(),1,sector.data()),"Reject a sector beyond the disk");
    }
    std::copy(sector.begin(),sector.end(),expected.begin()+range_member);
    const auto committed_bytes=std::filesystem::file_size(seeded);
    const Bytes discarded(page,0x21);
    {
        QssdDisk disk(seeded,Access::ReadWrite,{},seed);
        Bytes range(page*2,discarded.front());
        need(disk.write_bytes(first*page,range.size(),range.data()),"Prepare interrupted seed transaction");
    }
    const auto interrupted_bytes=std::filesystem::file_size(seeded)-7;
    std::filesystem::resize_file(seeded,interrupted_bytes);
    {
        QssdDisk disk(seeded,Access::ReadOnly);
        read_exact(disk,first*page,expected,"Interrupted range is not visible in a read-only open");
        need(std::filesystem::file_size(seeded)==interrupted_bytes,"Read-only open never modifies a journal");
    }
    {
        QssdDisk disk(seeded,Access::ReadWrite,{},seed);
        need(std::filesystem::file_size(seeded)==committed_bytes,"Writable reopen removes only the incomplete tail");
        read_exact(disk,last,sector,"Last sector survives tail recovery");
    }
    const auto compact=QssdDisk::compact(seeded);
    need(compact.replaced&&compact.checkpoint_saved,"Compact and checkpoint seed records atomically");
    {
        QssdDisk disk(seeded,Access::ReadOnly);
        read_exact(disk,first*page,expected,"Compaction preserves both sides of a split seed range");
        read_exact(disk,last,sector,"Compaction preserves the final sector");
        need(disk.stats().seeds.blocks>=repeat_pages,"Compaction keeps live blocks in seed form");
    }
    const auto corrupt=directory/"corrupto.rqvd";
    std::filesystem::copy_file(seeded,corrupt);
    const auto corrupt_size=std::filesystem::file_size(corrupt);
    {
        // First compacted record is a seed range, with no legacy prefix.
        std::fstream file(corrupt,std::ios::binary|std::ios::in|std::ios::out);
        constexpr auto first_payload=64+40;
        file.seekg(first_payload);
        char byte;
        file.get(byte);
        need(bool(file),"Read seed record to test integrity");
        file.seekp(first_payload);
        file.put(char(byte^1));
        need(bool(file),"Inject damage into the test copy");
    }
    bool rejected=false;
    try { QssdDisk disk(corrupt); } catch(const std::exception&) { rejected=true; }
    need(rejected&&std::filesystem::file_size(corrupt)==corrupt_size,
         "Reject a corrupt seeded record without truncating the journal");
    std::cout<<"QSSD_SEED_STORAGE_PASS logical="<<capacity<<" legacy_bytes="<<legacy_bytes
             <<" seeded_bytes="<<seeded_bytes<<" seed_records="<<seed_stats.records
             <<" seed_blocks="<<seed_stats.blocks<<" checkpoint_v1=1 checkpoint_v2=1"
             <<" compact=1 tail_recovery=1 last_lba="<<last/QssdDisk::kSectorSize<<'\n';
}

} // namespace

int main() try {
    check_malformed_rule();
    const TempDirectory temp;
    check_volume(temp.path);
    return 0;
} catch(const std::exception& error) {
    std::cerr<<error.what()<<'\n';
    return 1;
}
