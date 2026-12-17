// g++ -std=c++17 -I src -I deps/mundo-X/pc-android/native experiments/kd/winpe_bcd_iso_test.cpp -lz -o bcd-test
#include "qssd_installer_media.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>

using reverse_windows::QssdInstallerMedia;
using Bytes = std::vector<std::uint8_t>;
static void expect(bool ok,const char* message) { if(!ok) throw std::runtime_error(message); }

int main(int argc,char** argv) try {
    if(argc!=3) throw std::invalid_argument("Uso: bcd-test ISO DIRECTORIO_NUEVO");
    std::ifstream source(argv[1],std::ios::binary|std::ios::ate);
    expect(bool(source),"No se pudo abrir ISO");
    const auto size=source.tellg();
    const auto reader=[&](std::uint64_t pos,std::uint8_t* into,std::size_t count) {
        source.seekg(pos);
        return bool(source.read(reinterpret_cast<char*>(into),count));
    };
    QssdInstallerMedia media(size,reader);
    const auto& files=media.files();
    const auto index=files.find(u"/efi/microsoft/boot/bcd").value();
    const auto bios=files.find(u"/boot/bcd").value();
    const auto n=files.entries().at(index).bytes;
    const auto raw=files.source_offset(index,0,n).value();
    const auto disk=media.iso_lba()*512+media.filesystem()->data_offset(index);
    Bytes original(n),efi(n),block(n),bios_before(files.entries().at(bios).bytes),bios_after(bios_before.size());
    expect(files.read(index,0,original.data(),n) && media.source_offset(disk,n)==raw && files.read(bios,0,bios_before.data(),bios_before.size()),"Unexpected baseline");
    media.enable_kd_bcd();
    expect(files.read(index,0,efi.data(),n) && media.read_bytes(disk,block.data(),n) && efi==block && efi!=original,"EFI and exFAT do not expose the same debug BCD");
    expect(!media.source_offset(disk,n) && !files.source_offset(index,0,n),"Raw ISO reference would discard the overlay");
    expect(reader(raw,block.data(),n) && block==original && files.read(bios,0,bios_after.data(),bios_after.size()) && bios_before==bios_after,"Original media or BIOS BCD changed");
    // Fail closed on a dirty REGF hive. Work on local bytes just like the session.
    auto dirty=original;dirty[8]^=1;
    bool rejected=false;
    try { reverse_windows::KdWinpeBcd::configure(dirty); }
    catch(const std::invalid_argument&) {rejected=true;}
    expect(rejected,"Dirty hive accepted");
    QssdInstallerMedia next(size,reader);
    expect(next.files().read(index,0,block.data(),n) && block==original &&
           next.files().source_offset(index,0,n)==raw,"Debug view leaked into subsequent normal session");
    // These private files are for independent verification with hivexml.
    const std::filesystem::path dir(argv[2]);
    expect(std::filesystem::create_directory(dir),"Output directory exists or cannot be created");
    for(const auto& item:{std::pair{"original.bcd",&original},std::pair{"session.bcd",&efi}}) {
        std::ofstream out(dir/item.first,std::ios::binary);
        expect(bool(out.write(reinterpret_cast<const char*>(item.second->data()),n)),"Write failed");
    }
    std::cout<<"PASS size="<<n<<" original_offset="<<raw<<" efi=exfat original=next_session bios_unchanged raw_reference_excluded dirty_rejected\n";
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
