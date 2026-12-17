#pragma once
// A bounded paravirtual request, never an inference about an arbitrary guest
// instruction stream. Each transfer validates all 4 KiB mappings before use.
// The buffers and zlib state belong to one VM. No host files or sockets.
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <ostream>
#include <zlib.h>

namespace reverse_windows {
class LaplaceStream {
  static constexpr unsigned size=65536, pages=size/4096;
  static constexpr std::uint32_t magic=0x4c505831;
  using Reply=std::array<std::uint32_t,4>;
  struct Stream {
    z_stream z{};
    bool compress=false, initialized=false, member_done=false;
    std::uint64_t owner=0,last=0;
    std::uint32_t id=0;
    ~Stream() { if(initialized) { if(compress) deflateEnd(&z); else inflateEnd(&z); } }
    bool start(bool encode) {
      compress=encode;
      const int rc=compress ? deflateInit2(&z,6,Z_DEFLATED,15+16,8,Z_DEFAULT_STRATEGY)
                            : inflateInit2(&z,15+16);
      return initialized=(rc==Z_OK);
    }
  };
  std::array<std::unique_ptr<Stream>,4> slots_{};
  std::array<std::uint8_t,size> input_{}, output_{};
  std::uint64_t count_=0, rejected_=0, encoded_=0, decoded_=0, in_=0, out_=0;
  // Why pages were refused (Cpu::laplace_user_page reasons 1-5; 6 a failed RAM read).
  std::array<std::uint64_t,8> page_refusals_{};
  std::uint32_t next_=0;

  Reply reject(std::uint32_t status) {
    ++rejected_;
    return {status,0,0,0};
  }
 public:
  // EAX=magic, ECX=1 gzip / 2 gunzip [+0x100 EOF], EBX=handle (0 starts).
  // EDX=input bytes. RSI points to input. RDI points to distinct, page-aligned output.
  // Return EAX=magic, EBX=handle (0 finished), ECX=consumed, EDX=produced.
  template<class Cpu> Reply request(Cpu& cpu,std::uint32_t op) {
    if (!op) return {magic,1,size,0};
    const bool encode=(op&255)==1, eof=op&0x100;
    const auto n=std::uint32_t(cpu.regs[Cpu::EDX]), id=std::uint32_t(cpu.regs[Cpu::EBX]);
    if ((op&~0x100U)!=1 && (op&~0x100U)!=2) return reject(1);
    if (n>size || (eof ? n!=0 : n==0)) return reject(1);
    const auto src=cpu.regs[Cpu::ESI], dst=cpu.regs[Cpu::EDI];
    if (src>(1ULL<<47)-n || dst>(1ULL<<47)-size || (dst&4095)) return reject(2);
    std::array<std::uint64_t,pages> to{};
    for (unsigned i=0;i<pages;++i) {
      unsigned why=0;
      auto p=cpu.laplace_user_page(dst+4096*i,true,&why);
      if (!p) { ++page_refusals_[why & 7]; return reject(2); }
      if (std::find(to.begin(),to.begin()+i,*p)!=to.begin()+i) return reject(1);
      to[i]=*p;
    }
    for (unsigned i=0;i<n;) {
      const unsigned offset=unsigned((src+i)&4095);
      const auto bytes=std::min(4096-offset,n-i);
      unsigned why=0;
      const auto p=cpu.laplace_user_page(src+i-offset,false,&why);
      if (!p) { ++page_refusals_[why & 7]; return reject(2); }
      if (std::find(to.begin(),to.end(),*p)!=to.end()) return reject(1);
      if (!cpu.try_read_ram_block(*p+offset,input_.data()+i,bytes)) { ++page_refusals_[6]; return reject(2); }
      i+=bytes;
    }
    const auto owner=cpu.cr3 & ~std::uint64_t(4095);
    auto it=slots_.begin();
    if (id) {
      it=std::find_if(slots_.begin(),slots_.end(),[&](auto& s){
        return s && s->id==id && s->owner==owner && s->compress==encode;
      });
      if (it==slots_.end()) return reject(3);
    } else {
      it=std::min_element(slots_.begin(),slots_.end(),[](auto& a,auto& b){
        return (a ? a->last : 0)<(b ? b->last : 0);
      });
      auto fresh=std::make_unique<Stream>();
      if(!fresh->start(encode)) return reject(4);
      fresh->owner=owner;
      do { fresh->id=++next_; } while(!fresh->id);
      *it=std::move(fresh);
    }
    auto& s=**it;
    s.last=++count_;
    auto fail=[&](){ it->reset(); return reject(4); };
    unsigned consumed=0,produced=0;
    bool done=false;
    if (!encode && s.member_done && eof) {
      done=true;
    } else {
      if (!encode && s.member_done) {
        if (inflateReset(&s.z)!=Z_OK) return fail();
        s.member_done=false;
      }
      s.z.next_in=input_.data(); s.z.avail_in=n;
      s.z.next_out=output_.data(); s.z.avail_out=size;
      const int rc=encode ? deflate(&s.z,eof?Z_FINISH:Z_NO_FLUSH) : inflate(&s.z,Z_NO_FLUSH);
      consumed=n-s.z.avail_in;
      produced=size-s.z.avail_out;
      if (rc!=Z_OK && rc!=Z_STREAM_END) return fail();
      if (rc==Z_STREAM_END) {
        if (encode) done=true;
        else { s.member_done=true; done=eof; }
      }
      if (!done && !consumed && !produced) return fail();
    }
    for(unsigned i=0;i<produced;i+=4096)
      if(!cpu.try_write_ram_block(to[i/4096],output_.data()+i,std::min(4096U,produced-i))) return fail();
    in_+=consumed; out_+=produced;
    auto handle=s.id;
    if(done) {
      if(encode) ++encoded_; else ++decoded_;
      it->reset(); handle=0;
    }
    return {magic,handle,consumed,produced};
  }
  void diagnostic(std::ostream& out) const {
    out << ",\"laplace_stream\":{\"calls\":" << count_ << ",\"rejected\":" << rejected_
        << ",\"gzip_ok\":" << encoded_ << ",\"gunzip_ok\":" << decoded_
        << ",\"input_bytes\":" << in_ << ",\"output_bytes\":" << out_ << ",\"page_refusals\":[";
    for (std::size_t i=0;i<page_refusals_.size();++i) out << (i ? "," : "") << page_refusals_[i];
    out << "]}";
  }
};
} // namespace reverse_windows
