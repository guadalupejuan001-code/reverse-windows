#include "prime_pc.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <fstream>
#include <iostream>
#include <map>
#include <filesystem>
namespace fs=std::filesystem;
using namespace reverse_windows;
using namespace reverse_windows::prime_pc;
int main(int argc,char** argv) try {
    if (argc != 3) throw std::runtime_error("board NEW_SCRATCH_DIR ISO");
    fs::path temp(argv[1]);
    if (!fs::create_directory(temp)) throw std::runtime_error("Refusing an existing path");
    const bool hybrid=fs::path(argv[2]).filename()=="hybrid.iso";
    if(hybrid) {
        std::ifstream input(argv[2],std::ios::binary);
        std::vector<std::uint8_t> iso{std::istreambuf_iterator<char>(input),{}};
        if(iso.size()!=2097152) throw std::runtime_error("Unexpected hybrid image");
        QssdInstallerMedia raw(iso.size(),[&](auto pos,auto* out,auto n){
            if(pos>iso.size() || n>iso.size()-pos) return false;
            std::copy_n(iso.data()+pos,n,out);
            return true;
        },true);
        std::vector<std::uint8_t> readback(iso.size());
        if(raw.writable() || !raw.read(0,4096,readback.data()) || readback!=iso ||
           raw.write(0,1,iso.data()) || raw.source_offset(8192,4096)!=8192 ||
           raw.read_bytes(iso.size()-8,readback.data(),9))
            throw std::runtime_error("Raw USB data mismatch");
        std::cout<<"HYBRID_USB_PASS exact_bytes="<<readback.size()<<" writes_rejected=1"<<std::endl;
    }
    auto profile=Session::terminal_ram_profile(6ULL<<30,300ULL<<20,false);
    auto save=[&](std::string name, const std::string& data) {
        std::ofstream out(temp/name);
        out<<data<<'\n';
        if(!out) throw std::runtime_error("report");
    };
    auto report=post(temp,profile);
    save("post.json",report);
    std::cout<<"POST "<<report.substr(0,640)<<std::endl;
    auto before=fs::file_size(prime_pc::qssd(temp));
    bool rejected=false;
    try { auto pc=boot(temp,-1,0,profile); }
    catch (const std::runtime_error& err) {
        rejected=std::string(err.what()).find("cargador")!=std::string::npos;
        std::cout<<"Empty disk: "<<err.what()<<std::endl;
    }
    if(!rejected || fs::file_size(prime_pc::qssd(temp))!=before) throw std::runtime_error("Empty disk safety");
    // A damaged image must not trigger formatting or another boot target.
    {
        auto invalid=temp/"malformed.iso";
        std::ofstream(invalid).write("invalid",7);
        int bad=::open(invalid.c_str(),O_RDONLY|O_CLOEXEC);
        if (bad<0) throw std::runtime_error("Invalid media test setup");
        bool failed=false;
        try { auto unexpected=boot(temp,bad,7,profile); }
        catch (const std::exception&) { failed=true; }
        ::close(bad);
        if(!failed || fs::file_size(prime_pc::qssd(temp))!=before) throw std::runtime_error("Invalid media safety");
        std::cout<<"INVALID_MEDIA_REJECTED"<<std::endl;
    }
    // Only the throwaway QSSD receives this opt-in. The test EFI refuses to
    // write to a blank drive, or to any drive missing this exact marker.
    {
        QssdDisk dest(prime_pc::qssd(temp));
        std::uint8_t marker[512]="PRIME-TEST-ONLY-b899b02e-15dc-4b72-9c7c-f918af32e1e7";
        if(!dest.write(0,1,marker)||!dest.flush()) throw std::runtime_error("Test marker");
    }
    for (int media : {1,0}) {
        if (!media) {
            // The board self-test must preserve both the installed disk and
            // firmware settings, even before the first boot of the new loader.
            auto snapshot=[&]() {
                std::map<std::string, std::vector<char>> data;
                for (const auto& f : fs::directory_iterator(temp)) {
                    if (f.path().extension()!=".rqvd") continue;
                    std::ifstream file(f.path(),std::ios::binary);
                    if(!file) throw std::runtime_error("Disk snapshot");
                    auto& bytes=data[f.path().filename().string()];
                    bytes.assign(std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{});
                    if (file.bad() || bytes.empty()) throw std::runtime_error("Incomplete snapshot");
                }
                return data;
            };
            const auto first=snapshot();
            if (!first.count("pc.rqvd") || (fs::path(argv[2]).filename()!="scratch.iso" &&
                !first.count("pc.rqvd.uefi.rqvd"))) throw std::runtime_error("Missing persisted test data");
            save("post-installed.json",post(temp,profile));
            if (snapshot()!=first) throw std::runtime_error("Board diagnostics modified the disk");
            std::cout<<"POST_PRESERVED_STORAGE_PASS files="<<first.size()<<std::endl;
        }
        int fd=media ? ::open(argv[2],O_RDONLY|O_CLOEXEC) : -1;
        if (media && fd<0) throw std::runtime_error("ISO");
        auto pc=boot(temp,fd,media ? fs::file_size(argv[2]) : 0,profile);
        if (media) ::close(fd);
        pc->enable_network(UserNet::Options{});
        pc->enable_sound(std::make_shared<AudioRing>());
        std::string out;
        auto state=Session::Step::Running;
        for(unsigned i=0;i<3000;i++) {
            state=pc->step_engine_window(std::chrono::milliseconds(5));
            std::uint8_t b[256];
            while(auto n=pc->kd_serial().drain(b,sizeof b)) out.append((char*)b,n);
            if (pc->is_stopped() || state==Session::Step::Fault || state==Session::Step::Halted) break;
        }
        pc->flush();
        save(media?"usb.json":"disk.json",pc->diagnostic(false,true));
        std::cout<<(media?"USB":"QSSD")<<" steps="<<pc->session_steps()<<" state="<<int(state)<<" COM1 "<<out<<std::endl;
        if (state==Session::Step::Fault || out.find(media?"PC_INSTALL_OK":"PC_COLD_BOOT_OK")==std::string::npos)
            throw std::runtime_error("Missing guest milestone");
    }
    // A third x64 image reads ACPI from the EFI configuration table, exits
    // boot services and sets up its own IDT, local APIC and SCI route.
    for (bool reset : {false,true}) {
        const auto iso=fs::path(argv[2]).parent_path()/(reset?"acpi-reset.iso":"acpi-power.iso");
        const int fd=::open(iso.c_str(),O_RDONLY|O_CLOEXEC);
        if (fd<0) throw std::runtime_error("ACPI medium");
        auto pc=boot(temp,fd,fs::file_size(iso),profile);
        ::close(fd);
        pc->enable_network(UserNet::Options{});
        pc->enable_sound(std::make_shared<AudioRing>());
        bool pressed=false;
        std::string output;
        auto state=Session::Step::Running;
        for (unsigned i=0;i<1000;i++) {
            state=pc->step_engine_window(std::chrono::milliseconds(5));
            std::uint8_t buf[128];
            while (auto n=pc->kd_serial().drain(buf,sizeof buf)) output.append((char*)buf,n);
            if (state==Session::Step::Fault || pc->is_stopped()) break;
            if (!reset && !pressed && output.find("PC_POWER_READY")!=std::string::npos) {
                // Snapshot physical ACPI memory after the EFI guest has found
                // its tables, left Boot Services and armed the SCI handler.
                using A=AcpiC06;
                auto& ram=pc->diagnostic_boot_cpu().memory;
                std::vector<std::uint8_t> region(A::nvs_end-A::reclaim_start);
                ram.read_block(A::reclaim_start,region.data(),region.size());
                std::ofstream fw(temp/"acpi.bin",std::ios::binary);
                fw.write(reinterpret_cast<const char*>(region.data()),region.size());
                fw.close();
                if(!fw) throw std::runtime_error("ACPI export");
                std::cout<<"ACPI_BASE "<<A::reclaim_start<<std::endl;
                pc->press_power_button();
                pressed=true;
            }
        }
        pc->flush();
        save(reset?"acpi-reset.json":"acpi-power.json",pc->diagnostic(false,true));
        std::cout<<(reset?"RESET":"POWER")<<" pressed="<<pressed<<" steps="<<pc->session_steps()
            <<" state="<<int(state)<<" COM1 "<<output<<std::endl;
        if (state==Session::Step::Fault || !pc->is_stopped() ||
            output.find(reset?"PC_COLD_BOOT_OK":"PC_POWER_OK")==std::string::npos)
            throw std::runtime_error("ACPI guest milestone");
    }
    std::cout<<"PRIME_PC_CYCLE_PASS"<<std::endl;
    return 0;
} catch(const std::exception& e) { std::cerr<<e.what()<<"\n";return 1; }
