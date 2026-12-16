// Read-only KD serial peer for the native ISO lab. A transport ACK is separate
// from a validated guest state-change packet. Every byte has a direction.
#pragma once
#include "kd_serial.hpp"
#include <array>
#include <chrono>
#include <filesystem>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fstream>
#include <vector>

class KdIsoProbe {
    using Clock=std::chrono::steady_clock;
    reverse_windows::KdSerial& serial;
    std::ofstream guest,host,events;
    std::vector<std::uint8_t> frame;
    Clock::time_point next{};
    bool seen_data=false,verified=false;
    int to_peer=-1,from_peer=-1;
    std::vector<std::uint8_t> pending_out,pending_in;
    static int open_pipe(const std::string& path) {
        const int fd=::open(path.c_str(),O_RDWR|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
        struct stat stat{};
        if(fd>=0 && ::fstat(fd,&stat)==0 && S_ISFIFO(stat.st_mode)) return fd;
        if(fd>=0) ::close(fd);
        throw std::runtime_error("Se requiere una FIFO existente de laboratorio: "+path);
    }
    void transfer() {
        if(!pending_out.empty()) {
            const auto written=::write(to_peer,pending_out.data(),pending_out.size());
            if(written>0) pending_out.erase(pending_out.begin(),pending_out.begin()+written);
            if(written<0 && errno!=EAGAIN && errno!=EINTR) throw std::runtime_error("Error escribiendo COM1 a FIFO");
        }
        if(pending_in.empty()) {
            std::array<std::uint8_t,4096> bytes;
            const auto n=::read(from_peer,bytes.data(),bytes.size());
            if(n>0) pending_in.assign(bytes.begin(),bytes.begin()+n);
            if(n<0 && errno!=EAGAIN && errno!=EINTR) throw std::runtime_error("Error leyendo COM1 de FIFO");
        }
        if(!pending_in.empty()) {
            const auto n=serial.offer(pending_in.data(),pending_in.size());
            if(n) host.write(reinterpret_cast<const char*>(pending_in.data()),n).flush();
            pending_in.erase(pending_in.begin(),pending_in.begin()+n);
        }
    }
    static std::uint32_t word(const std::uint8_t* p,unsigned n) {
        std::uint32_t v=0; for(unsigned i=0;i<n;++i) v|=std::uint32_t(p[i])<<(8*i);
        return v;
    }
    void send(unsigned type,std::uint32_t id) {
        std::array<std::uint8_t,16> packet{0x69,0x69,0x69,0x69,std::uint8_t(type)};
        for(unsigned i=0;i<4;++i) packet[8+i]=std::uint8_t(id>>(8*i));
        if(serial.offer(packet.data(),packet.size())!=packet.size())
            throw std::runtime_error("Se perdió la trama KD de laboratorio.");
        host.write(reinterpret_cast<const char*>(packet.data()),packet.size()).flush();
    }
public:
    KdIsoProbe(reverse_windows::KdSerial& port,const std::filesystem::path& dir,const std::string& wire):serial(port),
        guest(dir/"kd-guest-to-host.bin",std::ios::binary),host(dir/"kd-host-to-guest.bin",std::ios::binary),
        events(dir/"kd-frames.jsonl") {
        if(!guest || !host || !events) throw std::runtime_error("No se pudo crear la captura COM1.");
        if(!wire.empty()) {
            to_peer=open_pipe(wire+".in");
            try {from_peer=open_pipe(wire+".out");}
            catch(...) {::close(to_peer);throw;}
        }
        serial.connected(true);
    }
    ~KdIsoProbe() {if(to_peer>=0) ::close(to_peer);if(from_peer>=0) ::close(from_peer);}
    bool poll(std::uint64_t steps) {
        std::array<std::uint8_t,4096> chunk{};
        if(to_peer>=0) transfer();
        const auto n=pending_out.empty()?serial.drain(chunk.data(),chunk.size()):0;
        if(n) {
            guest.write(reinterpret_cast<const char*>(chunk.data()),n).flush();
            if(to_peer>=0) pending_out.assign(chunk.begin(),chunk.begin()+n);
            frame.insert(frame.end(),chunk.begin(),chunk.begin()+n);
        }
        std::size_t offset=0;
        while(frame.size()-offset>=16) {
            const auto* p=frame.data()+offset;
            const auto lead=word(p,4),type=word(p+4,2),count=word(p+6,2),id=word(p+8,4);
            const bool control=lead==0x69696969 && type>=4 && type<=6 && !count && !word(p+12,4);
            const bool data=lead==0x30303030 && count<=4000 && type>=1 && type<=11;
            if(!control && !data) {++offset;continue;}
            const auto size=16+count+(data?1:0);
            if(frame.size()-offset<size) break;
            std::uint32_t sum=0;
            for(unsigned i=0;i<count;++i) sum+=p[16+i];
            if(data && (sum!=word(p+12,4) || p[size-1]!=0xaa)) {++offset;continue;}
            events<<"{\"direction\":\"guest_to_host\",\"steps\":"<<steps<<",\"type\":"<<type
                  <<",\"id\":"<<id<<",\"payload_bytes\":"<<count;
            if(data && type==7 && count>=32) {
                const auto state=word(p+16,4);
                events<<",\"new_state\":"<<state;
                if(state==0x3030 || state==0x3031 || state==0x3032) verified=true;
            }
            if(data && type==2 && count>=12) {
                events<<",\"api\":"<<word(p+16,4)<<",\"status\":"<<word(p+24,4);
            }
            events<<"}\n"<<std::flush;
            if(to_peer<0) {
                if(data) {seen_data=true;send(4,id&~0x800U);}
                if(control && type==6) {seen_data=true;send(6,0);}
            }
            offset+=size;
        }
        frame.erase(frame.begin(),frame.begin()+offset);
        if(to_peer<0 && !seen_data && Clock::now()>=next) {
            send(6,0);next=Clock::now()+std::chrono::seconds(5);
        }
        return to_peer<0 && verified;
    }
};
