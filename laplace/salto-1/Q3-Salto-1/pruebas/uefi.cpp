// Based on Prime/tests/quantum_x86_uefi_test.cpp (Q3 132.15).
// Three fresh sessions per ISO: baseline, Q3 and Q3 + Salto. Only the
// synthetic EFI program has a new loop. The legacy medium is read-only.
// A synthetic x64 EFI application, with no Windows code or external media.
// Exercise the normal USB loader, the firmware handoff and user-supplied
// machine code after ExitBootServices. Only the boot processor executes.
#include "android_boot_session.hpp"
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <fcntl.h>
#include <unistd.h>
#include <zlib.h>

namespace {
using Session=reverse_windows::AndroidBootSession;
using Cpu=cosmic_pc::Cpu;
using U=std::uint64_t;
using Bytes=std::vector<std::uint8_t>;
constexpr U image_base=16U<<20, entry=image_base+0x1000;
constexpr unsigned pre=4093, post=8191, body=6;
constexpr unsigned chain=65521;
constexpr U high_b=0xfedcba9876543210ULL, lo_d=0xdda067a31985343bULL, hi_d=0x7abcdeff00112233ULL;
struct Words { U lo,hi; };
Words a_ref{}, b_ref{};
void step_add(Words& x,Words y) {
    const U prior=x.lo;
    x.lo+=y.lo;
    x.hi+=y.hi+U(x.lo<prior);
}
constexpr char message[]="X86-UEFI-OK";

void need(bool ok,const std::string& why) { if(!ok) throw std::runtime_error(why); }
void put(std::uint8_t* p,U value,unsigned count) {
    for(unsigned i=0;i<count;++i) p[i]=std::uint8_t(value>>(8*i));
}

// The host computes the two expected words independently. Comparisons run
// in the guest. An incorrect result traps before it can reach the final HLT.
Bytes guest_program() {
    Bytes code;
    auto emit=[&](std::initializer_list<std::uint8_t> b){code.insert(code.end(),b);};
    auto mov=[&](unsigned reg,U value) {
        emit({std::uint8_t(reg<8?0x48:0x49),std::uint8_t(0xb8+(reg&7))});
        const auto at=code.size(); code.resize(at+8); put(code.data()+at,value,8);
    };
    auto matched=[&] { emit({0x74,0x02,0x0f,0x0b}); }; // JE +2 / UD2
    auto check=[&](U a,U b) {
        mov(2,a); emit({0x48,0x39,0xd0}); matched(); // CMP RAX,RDX
        mov(2,b); emit({0x48,0x39,0xd3}); matched(); // CMP RBX,RDX
    };
    auto call=[&](bool fifth=false) {
        emit({0x48,0x83,0xec,0x28}); // x64 call alignment and home space
        if(fifth) emit({0x48,0x89,0x5c,0x24,0x20}); // fifth argument in RBX
        emit({0xff,0xd0,0x48,0x83,0xc4,0x28,0x48,0x85,0xc0}); // CALL RAX, TEST RAX,RAX
        matched(); // EFI_SUCCESS
    };
    emit({0xfa,0xfc,0x49,0x89,0xcd,0x49,0x89,0xd4}); // CLI, CLD, R13=handle, R12=table
    mov(0,0x5453595320494249ULL);
    emit({0x48,0x39,0x02}); matched(); // check system table signature

    U a=0xe5b442cf105a9bfaULL,b=0x0351c789aa16fc42ULL,d=0xa992478199304dd3ULL;
    mov(0,a); mov(3,b); mov(2,d); mov(1,pre);
    emit({0x48,0x01,0xd0,0x48,0x11,0xc3,0x48,0x31,0xda, // ADD, ADC, XOR
          0x48,0x83,0xe9,1,0x48,0x83,0xf9,0,0x75,0xed}); // SUB, CMP, JNZ
    for(unsigned i=0;i<pre;++i) {
        const U prior=a; a+=d; b+=a+U(a<prior); d^=b;
    }
    check(a,b);

    emit({0x49,0x8b,0x4c,0x24,0x40,0x48,0x8b,0x41,8}); // ConOut.OutputString
    mov(2,entry+448); call();
    emit({0x4d,0x8b,0x64,0x24,0x60}); // R12=SystemTable->BootServices
    constexpr U map=entry+0x1000, size=entry+0x3000, key=size+8;
    mov(1,size); mov(2,map); mov(8,key); mov(9,size+16); mov(3,size+24);
    emit({0x48,0xc7,1,0x00,0x20,0x00,0x00}); // *size=8192
    emit({0x49,0x8b,0x44,0x24,0x38}); call(true); // GetMemoryMap
    emit({0x4c,0x89,0xe9}); mov(3,key); emit({0x48,0x8b,0x13});
    emit({0x49,0x8b,0x84,0x24,0xe8,0,0,0}); call(); // ExitBootServices(handle,key)

    mov(0,a); mov(3,b); mov(1,post);
    emit({0x48,0x31,0xd8,0x48,0xc1,0xc0,13, // XOR RAX,RBX / ROL RAX,13
          0x48,0x31,0xc3,0x48,0xc1,0xc3,29, // XOR RBX,RAX / ROL RBX,29
          0x48,0x83,0xe9,1,0x75,0xec});     // SUB RCX,1 / JNZ
    for(unsigned i=0;i<post;++i) {
        a^=b; a=(a<<13)|(a>>51); b^=a; b=(b<<29)|(b>>35);
    }
    check(a,b);
    // check() leaves RAX=a, RBX=b, RDX=b. A=(RBX:RAX), B=(RSI:RDX), D=(R9:R8).
    mov(6,high_b); mov(8,lo_d); mov(9,hi_d); mov(1,chain);
    emit({0x48,0x01,0xd0,0x48,0x11,0xf3, // ADD RAX,RDX / ADC RBX,RSI
          0x4c,0x01,0xc2,0x4c,0x11,0xce, // ADD RDX,R8  / ADC RSI,R9
          0x48,0x83,0xe9,1,0x75,0xee});  // SUB RCX,1 / JNZ -18
    a_ref={a,b}; b_ref={b,high_b};
    for(unsigned i=0;i<chain;++i) {
        step_add(a_ref,b_ref);
        step_add(b_ref,{lo_d,hi_d});
    }
    emit({0xfa,0xf4}); // CLI, HLT
    need(code.size()<=448 && sizeof(message)*2<=64,"guest exceeds text sector "+std::to_string(code.size()));
    return code;
}

// El Torito and FAT12 layout from the project's qssd_uefi_nvme_guest_test.
// The EFI file has two sectors. Its zero-filled virtual tail holds the map.
Bytes image(const Bytes& code) {
    constexpr unsigned sector=2048, lba=32, sectors=48;
    Bytes iso(256*sector);
    for(unsigned i:{16u,17u,18u}) {
        std::memcpy(iso.data()+i*sector+1,"CD001",5);
        iso[i*sector+6]=1;
    }
    iso[16*sector]=1; iso[18*sector]=255;
    std::memcpy(iso.data()+17*sector+7,"EL TORITO SPECIFICATION",23);
    put(iso.data()+17*sector+0x47,19,4);
    auto* catalog=iso.data()+19*sector;
    catalog[0]=1; catalog[1]=0xef; catalog[30]=0x55; catalog[31]=0xaa;
    put(catalog+28,0x10000-((0xef01+0xaa55)&0xffff),2);
    catalog[32]=0x88; put(catalog+38,sectors,2); put(catalog+40,lba,4);
    auto* fat=iso.data()+lba*sector;
    put(fat+11,512,2); fat[13]=1; fat[14]=1; fat[16]=1; fat[17]=16;
    fat[19]=sectors; fat[21]=0xf8; fat[22]=1; fat[510]=0x55; fat[511]=0xaa;
    put(fat+512,0xfffff8,3); put(fat+515,0xffffff,3); put(fat+518,0xfff005,3);
    auto file=[&](unsigned n,const char* name,unsigned attr,unsigned cluster,unsigned bytes) {
        auto* dir=fat+n*512;
        std::memcpy(dir,name,11); dir[11]=attr; put(dir+26,cluster,2); put(dir+28,bytes,4);
    };
    file(2,"EFI        ",16,2,0); file(3,"BOOT       ",16,3,0); file(4,"BOOTX64 EFI",0,4,1024);
    auto* p=fat+5*512;
    put(p,0x5a4d,2); put(p+0x3c,0x80,4);
    constexpr unsigned header=0x80,opt=header+24,text=opt+0xf0;
    put(p+header,0x4550,4); put(p+header+4,0x8664,2); put(p+header+6,1,2);
    put(p+header+20,0xf0,2); put(p+header+22,0x22,2);
    put(p+opt,0x20b,2); put(p+opt+16,0x1000,4); put(p+opt+24,image_base,8);
    put(p+opt+32,0x1000,4); put(p+opt+36,512,4); put(p+opt+56,0x5000,4);
    put(p+opt+60,512,4); put(p+opt+68,10,2);
    std::memcpy(p+text,".text",5); put(p+text+8,0x4000,4); put(p+text+12,0x1000,4);
    put(p+text+16,512,4); put(p+text+20,512,4); put(p+text+36,0xe0000020,4);
    std::copy(code.begin(),code.end(),p+512);
    for(unsigned i=0;i<sizeof(message);++i) p[512+448+2*i]=message[i];
    return iso;
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto pattern=(std::filesystem::temp_directory_path()/"quantum-uefi-XXXXXX").string();
        need(::mkdtemp(pattern.data())!=nullptr,"temporary directory");
        path=pattern;
    }
    ~Directory(){std::error_code ec;std::filesystem::remove_all(path,ec);}
};
struct Descriptor {
    int fd;
    ~Descriptor(){if(fd>=0)::close(fd);}
};
struct Result {
    std::array<std::uint8_t,4000> screen{};
    U steps=0,calls=0,projected=0,peak=0,rip=0,carry=0,ns=0;
    U window=0,copy=0,fill=0,rules=0,batches=0,laws=0;
    U salto=0, salto_batches=0, degree=0;
    Bytes state;
};

// Outside the timed interval, serialize fields individually so that no host
// padding or object identities enter the comparison. The pages cover the
// guest's tables, boot code, kernel, original EXE, stacks and loaded image.
void inspect(const Cpu& c,Result& out,bool legacy) {
    need(c.halted && !c.fault && c.eip==out.rip,"state at HLT");
    const auto walks=c.page_walks,hits=c.page_translation_hits,steps=c.instructions;
    auto& state=out.state;
    state.reserve(33*4096+4000);
    auto append=[&](U value) {
        const auto at=state.size();state.resize(at+8);put(state.data()+at,value,8);
    };
    for(auto x:c.regs)append(x);
    for(auto x:c.segments)append(x);
    for(const auto& row:c.xmm)state.insert(state.end(),row.begin(),row.end());
    append(c.mxcsr);append(c.eip);append(c.eflags);append(c.cr0);append(c.cr2);
    append(c.cr3);append(c.cr4);append(c.efer);append(c.fs_base);append(c.gs_base);
    append(c.cpl());append(c.instructions);append(c.clock_cycles());append(out.steps);
    state.insert(state.end(),out.screen.begin(),out.screen.end());
    auto pages=[&](unsigned first,unsigned count) {
        for(unsigned i=0;i<count;++i) {
            auto p=state.size();state.resize(p+4096);
            need(c.diagnostic_read_physical(first+i*4096,state.data()+p,4096)==
                 cosmic_pc::DiagnosticReadStatus::Ok,"Prime RAM read rejected");
        }
    };
    if(legacy) {
    pages(0x10000,6);pages(0x20000,1);pages(0x30000,3);pages(0x50000,1);
    pages(0x88000,8);pages(0x96000,8);pages(0x100000,5);
    } else {
        const auto& r=c.regs;
        need(r[0]==a_ref.lo && r[3]==a_ref.hi && r[2]==b_ref.lo && r[6]==b_ref.hi &&
             r[8]==lo_d && r[9]==hi_d && r[1]==0 && (c.eflags&0x8d5)==0x44,
             "128-bit chains or countdown flags do not match the independent reference");
    }
    need(walks==c.page_walks && hits==c.page_translation_hits && steps==c.instructions,
         "inspection changed CPU counters");
    out.laws=c.evolution_stats().memory_steps;
}

Result run(const std::filesystem::path& iso,U final_ip,bool enabled,bool salto) {
    Directory directory;
    const bool legacy=final_ip==0; // optional Invitado Prime ISO
    Descriptor file{::open(iso.c_str(),O_RDONLY|O_CLOEXEC)};
    need(file.fd>=0,"ISO file open");
    auto profile=Session::ram_profile(4ULL<<30,256ULL<<20,false,true,512ULL<<20);
    profile.ram_rule_mode=Session::RamRuleMode::Seeded;
    profile.ram_seed=0;
    const auto disk=directory.path/"target.rqvd";
    const auto source=legacy?Session::BootSource::Iso:Session::BootSource::UefiUsbInstaller;
    Session session(disk,0,source,file.fd,std::filesystem::file_size(iso),
                    profile,{},{},{},Session::kPrimeCpuTopology,true,Session::kPrimeCpuClock,
                    2'000'000'000'000ULL,Session::OpticalAccess::Direct,false,{},true,
                    reverse_windows::PcMotherboardC06::RtcClock::Standard,Cpu::EtherBranchMode::Off,
                    Cpu::LaplaceCycleMode::Act);
    session.enable_quantum_x86(enabled);
    session.diagnostic_boot_cpu().enable_salto(salto);
    bool map_ok=false,exit_ok=false;
    session.set_boot_trace([&](const reverse_windows::PrimeUefiTraceEvent& e){
        if(!e.runtime && e.service==4 && !e.status) map_ok=true;
        if(!e.runtime && e.service==26 && !e.status) exit_ok=map_ok;
    },{});
    constexpr unsigned grant=8192u;
    const auto t0=std::chrono::steady_clock::now();
    auto status=Session::Step::Running;
    for(unsigned i=0;i<4096 && status==Session::Step::Running;++i) status=session.step(grant);
    const auto elapsed=std::chrono::steady_clock::now()-t0;
    const auto guest=session.guest_diagnostic(false);
    const auto diag=session.diagnostic(false);
    Result r;
    need(status==Session::Step::Halted && session.is_stopped() &&
         guest.find("\"cpu_mode\":\"long64\"")!=std::string::npos,
         "incomplete guest exit "+guest.substr(0,400));
    const auto rip=guest.find("\"rip_hex\":\"");
    need(rip!=std::string::npos,"missing guest RIP");
    r.rip=std::stoull(guest.substr(rip+11),nullptr,16);
    need(session.copy_text(r.screen.data(),r.screen.size())==r.screen.size(),"missing VGA output");
    r.steps=session.session_steps();
    r.ns=std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    inspect(session.diagnostic_boot_cpu(),r,legacy);
    if(legacy) {
        std::string text;
        for(unsigned i=0;i<r.screen.size();i+=2) text.push_back(r.screen[i]?char(r.screen[i]):' ');
        need(text.find("INVITADO PRIME 0.1 X64")!=std::string::npos &&
             text.find("EXE X64 EN PRIME: CONSOLA OK, CPL3")!=std::string::npos &&
             text.find("PRIME SALIDA=")!=std::string::npos &&
             text.find("EXCEPCION=")==std::string::npos,"incorrect Prime output "+text);
    } else {
        need(exit_ok && r.rip==final_ip,"missing EFI handoff or wrong final RIP "+guest.substr(0,400));
        for(const auto* field:{"\"source\":\"uefi-usb3\"","\"exited_boot_services\":true",
                              "\"logical_bytes\":2000000000000","\"logical_processors\":16",
                              "\"usable_bytes\":68719476736","\"qssd_nvme\":{\"attached\":true"})
            need(diag.find(field)!=std::string::npos,std::string("missing ")+field);
        for(unsigned i=0;i<sizeof(message)-1;++i) need(r.screen[2*i]==message[i],"wrong EFI text");
        need(r.steps>=U(pre+post+chain)*body && r.steps<U(pre+post+chain)*body+256,"wrong retirement");
    }
    const auto start=diag.find("\"quantum_x86\":{");
    need(start!=std::string::npos,"no quantum diagnostics");
    const auto q=diag.substr(start,diag.find('}',start)-start);
    auto counter=[&](const std::string& name){
        const auto key='"'+name+"\":";
        const auto at=q.find(key);
        need(at!=std::string::npos,"missing "+name);
        return std::stoull(q.substr(at+key.size()));
    };
    r.calls=counter("alu_calls"); r.projected=counter("projected_steps"); r.peak=counter("peak_qubits");
    if(q.find("\"carry_steps\"")!=std::string::npos) r.carry=counter("carry_steps");
    r.salto=counter("salto_steps");
    r.salto_batches=counter("salto_batches");
    r.degree=counter("salto_max_degree");
    if(!salto)need(!r.salto && !r.salto_batches && !r.degree,"Salto active on control");
    if(!legacy && salto)need(r.salto>0 && r.salto%body==0 && r.salto<chain*body &&
                               r.salto_batches>0 && r.degree==2,"Salto did not activate "+q);
    r.rules=counter("rule_windows");
    if(q.find("\"window_steps\"")!=std::string::npos) {
        r.window=counter("window_steps");r.copy=counter("window_copy_bytes");
        r.fill=counter("window_fill_bytes");r.batches=counter("window_batches");
        need(r.window==5*r.copy+4*r.fill && (enabled || (!r.window && !r.batches)),"window ledger");
        if(legacy) {
            need(r.window<=r.laws,"duplicate window credit");
            if(enabled && grant==8192)need(r.copy>0 && r.fill>0,"missing indexed transfer");
        }
    }
    need(r.carry+r.projected+r.window+r.salto<=r.steps && counter("fallbacks")==0 &&
         (enabled?(r.calls>0 && r.peak>=64 && (legacy || r.projected>0) && r.projected<=r.steps)
                 :(!r.calls && !r.projected && !r.peak)),"wrong simulator use "+q);
    return r;
}

void same(const Result& a,const Result& b) {
    need(a.steps==b.steps && a.screen==b.screen && a.rip==b.rip && a.state==b.state,
         "architectural state divergence");
}
} // namespace

int main(int argc,char** argv) try {
    need(argc==2,"supply Invitado-Prime-0.1.iso");
    Directory dir;
    const auto path=dir.path/"synthetic.iso";
    const auto code=guest_program(), iso=image(code);
    std::ofstream source(path,std::ios::binary);
    source.write(reinterpret_cast<const char*>(iso.data()),iso.size());
    source.close();
    need(bool(source),"create ISO");
    const auto off=run(path,entry+code.size(),false,false);
    const auto q3=run(path,entry+code.size(),true,false);
    const auto on=run(path,entry+code.size(),true,true);
    same(off,q3); same(q3,on);
    need(q3.carry>on.carry,"expected fewer carry steps with Salto");
    std::cout<<"SALTO_UEFI_PASS synthetic_iso_bytes="<<iso.size()<<" mode=long64 usb3=1"
             <<" boot_cpu_only=1 configured_vcpus=16 qram_gib=64 nvme_bytes=2000000000000"
             <<" get_memory_map=1 exit_boot_services=1 output="<<message
             <<" steps="<<on.steps<<" mixed_rounds="<<pre<<" rotate_rounds="<<post
             <<" chain_rounds="<<chain<<" chain_steps="<<chain*body
             <<" q3_carry_steps="<<q3.carry<<" on_carry_steps="<<on.carry
             <<" salto_steps="<<on.salto<<" salto_batches="<<on.salto_batches
             <<" salto_max_degree="<<on.degree<<" oracle=pass modes=3 differences=0"<<std::endl;
    const std::filesystem::path prime=argv[1];
    Bytes bytes(67584);
    std::ifstream input(prime,std::ios::binary);
    input.read(reinterpret_cast<char*>(bytes.data()),bytes.size());
    need(bool(input) && input.peek()==std::char_traits<char>::eof() &&
         crc32(0,bytes.data(),bytes.size())==0x1acd80a8,"wrong Invitado Prime 0.1 fixture");
    const auto reference=run(prime,0,false,false);
    const auto previous=run(prime,0,true,false);
    const auto active=run(prime,0,true,true);
    same(reference,previous); same(previous,active);
    need(active.steps==110516,"different Invitado Prime retirement");
    std::cout<<"SALTO_PRIME_CONTROL_PASS iso_bytes="<<bytes.size()<<" mode=long64"
             <<" cpl3_console=1 steps="<<active.steps<<" rip="<<active.rip
             <<" gpr=16 xmm=16 ram_bytes=131072 screen_bytes=4000"
             <<" state_crc="<<crc32(0,active.state.data(),active.state.size())
             <<" window_steps="<<active.window<<" copy_bytes="<<active.copy
             <<" fill_bytes="<<active.fill<<" salto_steps="<<active.salto
             <<" salto_batches="<<active.salto_batches<<" salto_max_degree="<<active.degree
             <<" modes=3 differences=0"<<std::endl;
} catch(const std::exception& e) {
    std::cerr<<"SALTO_UEFI_FAIL "<<e.what()<<std::endl;
    return 1;
}
