// Instrumento de prueba del huésped, fuera del código de las APK.
#include "android_boot_session.hpp"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <atomic>
#include <thread>
#include <fcntl.h>
#include <unistd.h>
using Session=reverse_windows::AndroidBootSession;
using Clock=std::chrono::steady_clock;
namespace fs=std::filesystem;
using namespace std::chrono_literals;
using u64=std::uint64_t;

// VmBusPolicy.java. Sin señales térmicas de Android en un anfitrión Linux.
struct Bus {
    u64 trial[2]{}, ns[2]{}, last[2]{}, elapsed=0, seen=0, work=0;
    unsigned slot=0, trials=0;
    bool alone=false;
    bool coordinator() const {return slot<8 ? (slot%4==1 || slot%4==2) : alone;}
    static u64 rate(u64 steps,u64 t){return t?std::llround(double(steps)*1e9/t):0;}
    void record(u64 delta,u64 steps){
        if (!delta || !steps) return;
        elapsed+=delta;
        if(slot<8){
            const unsigned m=coordinator();
            ns[m]+=delta; trial[m]+=steps;
            if(elapsed<15000000000ULL) return;
            elapsed=0;
            if(++slot<8)return;
            ++trials;
            for(int i=0;i<2;++i){last[i]=rate(trial[i],ns[i]);trial[i]=ns[i]=0;}
            alone=alone ? last[0]<=last[1]*1.03 : last[1]>last[0]*1.03;
        }else{
            seen+=delta; work+=steps;
            if(seen>=15000000000ULL){
                if(rate(work,seen)<last[alone]/2)elapsed=600000000000ULL;
                seen=work=0;
            }
            if(elapsed>=600000000000ULL){seen=work=elapsed=slot=0;}
        }
    }
};
static void emit(const fs::path& file,const std::string& data){
    const auto tmp=file.string()+".part";
    std::ofstream o(tmp);
    o.exceptions(std::ios::badbit|std::ios::failbit);
    o<<data<<'\n';o.close();fs::rename(tmp,file);
}
void save_screen(Session& session,const std::filesystem::path& folder) {
    session.retry_video();
    std::array<std::uint8_t,4000> text{};
    const auto screen = session.capture_video(text.data(),text.size());
    if (!screen.graphics) return;
    const auto& tiles = *screen.graphics;
    std::vector<std::uint32_t> pixels(std::size_t(screen.width)*screen.height);
    std::size_t index = 1;
    for (unsigned tile = 0; tile < tiles.at(0); ++tile) {
        const auto x = tiles.at(index++), y = tiles.at(index++);
        const auto width = tiles.at(index++), height = tiles.at(index++);
        if (x > screen.width || width > screen.width-x || y > screen.height || height > screen.height-y)
            throw std::runtime_error("Rectángulo de pantalla fuera de rango.");
        for (unsigned row = 0; row < height; ++row)
            for (unsigned col = 0; col < width; ++col)
                pixels[(y+row)*screen.width+x+col] = tiles.at(index++);
    }
    const auto temporary = folder/"pantalla.tmp";
    std::ofstream image(temporary,std::ios::binary);
    image.exceptions(std::ios::badbit | std::ios::failbit);
    image << "P6\n" << screen.width << ' ' << screen.height << "\n255\n";
    for (const auto pixel : pixels) {
        const char color[]{char(pixel >> 16),char(pixel >> 8),char(pixel)};
        image.write(color,sizeof color);
    }
    image.close();
    std::filesystem::rename(temporary,folder/"pantalla.ppm");
}
int main(int argc,char** argv) try{
    if(argc!=6)throw std::runtime_error("ISO DISCO_TEMPORAL SALIDA SEGUNDOS PASOS");
    const fs::path disk(argv[2]), out(argv[3]);
    const auto seconds=std::stoul(argv[4]);const u64 limit=std::stoull(argv[5]);
    if(!seconds || !limit || !fs::create_directory(disk) || !fs::create_directory(out))
        throw std::invalid_argument("Se requieren dos directorios nuevos y límites positivos");
    auto bytes=fs::file_size(argv[1]);
    const auto iso=::open(argv[1],O_RDONLY|O_CLOEXEC);
    if(iso<0)throw std::runtime_error("No se pudo abrir el medio");
    auto ram=Session::ram_profile(6144ULL<<20,512ULL<<20,false,true);
    ram.ram_rule_mode=Session::RamRuleMode::Seeded;
    ram.ram_seed=0;
    using Cpu=cosmic_pc::Cpu;
    using Board=reverse_windows::PcMotherboardC06;
    Bus bus;
    Clock::time_point t0;
    auto ms=[&]{return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-t0).count();};
    std::atomic<long long> exit_ms{-1};
    // Guardar los códigos de finalización, sin copiar paquetes ni archivos del huésped.
    std::mutex lock;
    unsigned logged=0, normal=0;
    std::ofstream storage(out/"operaciones.csv");
    storage<<"ms,device,phase,unit,opcode,status,rejected,detail,usb_value,usb_index,usb_length,nvme_lid,nvme_cdw10"<<std::endl;
    Session session(disk/"qssd.rqvd",0,Session::BootSource::UefiUsbInstaller,iso,bytes,
        ram,{},disk/"vram.rqvd",{},Session::kPrimeCpuTopology,true,Session::kPrimeCpuClock,
        Session::kPrimeQssdBytes,Session::OpticalAccess::EtherConnectors,false,{},true,
        Board::RtcClock::Standard,Cpu::EtherBranchMode::Prepare,Cpu::LaplaceCycleMode::Act,4,4);
    t0=Clock::now();
    session.set_boot_trace([&](const auto& e){
        if(!e.runtime && e.service==26 && e.status==0 && exit_ms.load()<0)exit_ms.store(ms());
    },[&](const reverse_windows::PrimeStorageTraceEvent& e) {
        std::lock_guard<std::mutex> guard(lock);
        if(logged>=4096 || (!e.rejected && normal>=160 && !e.usb_control))return;
        if(!e.rejected)++normal;
        ++logged;
        storage<<ms()<<','<<e.device<<','<<e.phase<<','<<e.unit<<',';
        if(e.opcode)storage<<*e.opcode;
        storage<<',';
        if(e.status)storage<<*e.status;
        storage<<','<<e.rejected<<',';
        if(e.detail)storage<<*e.detail;
        storage<<',';
        if(e.usb_control)storage<<e.usb_control->value<<','<<e.usb_control->index<<','<<e.usb_control->length;
        else storage<<",,";
        storage<<',';
        if(e.nvme_log)storage<<e.nvme_log->lid;
        storage<<',';
        if(e.nvme_feature)storage<<e.nvme_feature->cdw10;
        storage<<std::endl;
    });
    auto step=Session::Step::Running;
    auto next=1s,until=std::chrono::seconds(seconds);
    unsigned n=0;
    bool handoff=false,userspace=false;
    std::ofstream timeline(out/"tiempos.csv");
    timeline<<"id,ms,steps,exit_ms,step,coordinator,trials,lanes_per_s,alone_per_s"<<std::endl;
    using Machine=cosmic_pc::PcMachine;
    const unsigned saved=Machine::disabled_batches();
    if(saved) throw std::runtime_error("Máscara inicial no vacía");
    std::ofstream ab(out/"control.csv");
    ab<<"group,index,on,steps,ns,turns,bus,elapsed_ms"<<std::endl;
    bool measuring=false, enabled=false, done=false;
    u64 work=0,ns=0,turns=0,coord=0;
    unsigned seq=0,seed=1302026,first=0;
    auto select_next=[&] {
        if(!(seq%4)) {
            seed=seed*1664525U+1013904223U;
            first=(seed>>31)&1;
        }
        enabled=bool(first ^ (seq%4==1 || seq%4==2));
        Machine::set_disabled_batches(enabled?0U:unsigned(Machine::kOffSeries));
    };
    auto capture=[&](bool final){
        auto time=ms(); auto steps=session.session_steps();
        auto tag=std::string("c")+std::to_string(10000+n++).substr(1);
        auto json=session.diagnostic(false,true);
        auto dir=out/tag;
        fs::create_directory(dir);
        emit(dir/"estado.json",json);
        if(!measuring && !final && json.find("\"windows_userspace\"")!=std::string::npos) {
            measuring=true;
            emit(out/"inicio-control",tag);
            select_next();
        }
        if(final)emit(dir/"detalle.json",session.diagnostic(true,true));
        save_screen(session,dir);
        timeline<<tag<<','<<time<<','<<steps<<','<<exit_ms.load()<<','<<int(step)<<','
                <<bus.coordinator()<<','<<bus.trials<<','<<bus.last[0]<<','<<bus.last[1]<<std::endl;
        emit(dir/"listo",std::to_string(time));
        emit(out/"ultimo",tag);
        std::cout<<tag<<" ms="<<time<<" pasos="<<steps<<" ebs="<<exit_ms.load()
                 <<" estado="<<int(step)<<" final="<<final<<std::endl;
    };
    while(Clock::now()-t0<until && session.session_steps()<limit){
        const auto was_coordinator=bus.coordinator();
        auto start=Clock::now();
        step=session.step_engine_window(Session::kDefaultEngineWindow,bus.coordinator());
        auto end=Clock::now();
        if(step==Session::Step::Running)
            bus.record(std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count(),session.last_engine_retired());
        if(step==Session::Step::Fault || step==Session::Step::Halted || session.is_stopped()) break;
        if(step==Session::Step::WaitingKey || step==Session::Step::WaitingRam)std::this_thread::sleep_for(10ms);
        if(measuring && step==Session::Step::Running) {
            work+=session.last_engine_retired();
            ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count();
            ++turns; coord+=was_coordinator;
            if(work>=2000000) {
                ab<<seq/4<<','<<seq%4<<','<<enabled<<','<<work<<','<<ns<<','<<turns<<','<<coord<<','<<ms()<<std::endl;
                work=ns=turns=coord=0;
                if(++seq==4096) { done=true; break; }
                select_next();
            }
        }
        auto user=session.sample_userspace_processors();
        if(fs::exists(disk/"detener")) break;
        if(end-t0>=next || (!handoff && exit_ms.load()>=0) || (!userspace && user && *user)){
            handoff=exit_ms.load()>=0;
            if(user && *user)userspace=true;
            capture(false);
            if(end-t0>=next) next=next<30s?30s:next+60s;
        }
    }
    Machine::set_disabled_batches(saved);
    capture(true);
    emit(out/"fin",step==Session::Step::Fault?"fault":session.is_stopped()?"stopped":
        done?"control_complete":session.session_steps()>=limit?"step_limit":"time_limit");
    return step==Session::Step::Fault?3:0;
} catch(const std::exception& e) {std::cerr<<"Prueba interrumpida: "<<e.what()<<std::endl;return 2;}
