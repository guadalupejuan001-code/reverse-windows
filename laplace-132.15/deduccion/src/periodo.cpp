#include "laplace_dma.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <vector>
namespace fs=std::filesystem;
using namespace reverse_windows;
using Bytes=std::vector<std::uint8_t>;
using Port=LaplaceDma::From;
using U=std::uint64_t;
constexpr std::size_t P=LaplaceDma::page;
constexpr U base=2*1024*1024;
static void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
struct Tmp {
  char path[48]="/tmp/qr-per-XXXXXX";
  Tmp(){need(::mkdtemp(path),"temporary directory");}
  ~Tmp(){std::error_code e;fs::remove_all(path,e);}
};
static Bytes file(const fs::path& path){
  std::ifstream f(path,std::ios::binary);
  need(bool(f),"read journal");
  return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};
}
static Bytes motif(unsigned period,unsigned pages,unsigned salt=0) {
  Bytes result(pages*P);
  for(std::size_t i=0;i<result.size();++i) {
    const auto j=(i%P)%period;
    result[i]=std::uint8_t(j*37+5+((j>=8)?salt:0));
  }
  return result;
}
struct Totals { U trials=0, learned=0, reused=0, negative=0, checked=0, journals=0, commits=0; };
void exercise(bool masked,Totals& total) {
  Tmp tmp;
  auto a=fs::path(tmp.path)/"ordinary.rqvd",b=fs::path(tmp.path)/"inferred.rqvd";
  QssdDisk::create(a,1);QssdDisk::create(b,1);
  std::optional<U> seed;
  if(masked)seed=qssd_seed::system_seed;
  cosmic_pc::MemoryFabric mem(8ULL<<20,4ULL<<20);
  mem.configure_seeded_field(0x676562,1ULL<<20,masked);
  LaplaceDma link(mem);
  const auto pins=mem.pin_writes(); // retain dense pages even for constant words
  auto publish=[&](const Bytes& bytes) {
    mem.write_block(base,bytes.data(),bytes.size());
    mem.prepare_write(base,bytes.size());
    const auto view=mem.resident_read_view(base,P);
    need(view.bytes && bool(view.xor_base)==masked,"expected dense storage");
  };
  auto reject=[&](U addr,std::size_t n) {
    need(!link.operand(Port::Disk,addr,n),"incorrectly accepted");
    ++total.negative;
  };
  {
    QssdDisk ref(a,QssdDisk::Access::ReadWrite,{},seed),test(b,QssdDisk::Access::ReadWrite,{},seed);
    for(unsigned p=1;p<=32;++p) {
      auto in=motif(p,3);
      publish(in);
      const auto before=link.stats();
      auto x=link.operand(Port::Video,base,in.size());
      need(x && x->period()==p && !std::memcmp(x->data(),in.data(),P),"wrong minimum period");
      auto y=link.operand(Port::Disk,base,in.size());
      need(x==y && link.stats().dense_reused==before.dense_reused+1,"pattern was not shared");
      auto where=static_cast<U>(p)*4*P;
      for(auto n:{P,in.size()}) {
        need(ref.write_bytes(where,n,in.data()) && test.write_repeated(where,n,*y),"commit");
        ++total.commits;
      }
      for(auto at:{std::size_t(0),std::size_t(63),std::size_t(64),P-1,P,P*2-1,in.size()-1}) {
        mem.write_byte(base+at,in[at]^0x91);
        reject(base,in.size());
        need(!std::memcmp(x->data(),in.data(),P),"published value changed");
        mem.write_byte(base+at,in[at]);
      }
      if(P%p) {
        auto phased=in;
        for(std::size_t i=P;i<phased.size();++i)phased[i]=phased[i%p];
        publish(phased);
        reject(base,phased.size());
      }
    }
  }
  need(file(a)==file(b),"journal bytes changed");++total.journals;
  {
    QssdDisk test(b,QssdDisk::Access::ReadOnly,{},seed);
    for(unsigned p=1;p<=32;++p){
      Bytes out(3*P);
      need(test.read_bytes(p*4*P,out.data(),out.size())&&out==motif(p,3),"reopened content differs");
      total.checked+=out.size();
    }
  }
  auto m=motif(16,2),z=motif(16,2,3);
  publish(m);auto one=link.operand(Port::Video,base,m.size());
  publish(z);auto two=link.operand(Port::Disk,base,z.size());
  need(one && two && one!=two && one->word()==two->word() &&
       !std::memcmp(two->data(),z.data(),P),"eight-byte prefix collision");
  const U addr=base+16*P;
  mem.fill(addr,0,P);
  // Probe the compact lookup independently of dense storage.
  cosmic_pc::MemoryFabric mixed(8ULL<<20,4ULL<<20);
  mixed.configure_seeded_field(0x676562,1ULL<<20,masked);
  LaplaceDma second(mixed);
  { const auto pinned=mixed.pin_writes();mixed.write_block(base,m.data(),m.size());mixed.prepare_write(base,m.size());
    need(bool(second.operand(Port::Video,base,m.size())),"dense mixed"); }
  need(mixed.try_fill_repeating_page(addr,one->word()),"compact source");
  auto compact=second.operand(Port::Disk,addr,P);
  need(compact && compact->period()==8 && !std::memcmp(compact->data(),motif(8,1).data(),P),"wrong compact collision");
  for(unsigned p=33;p<=96;++p){auto in=motif(p,2);publish(in);reject(base,in.size());}
  std::mt19937_64 g(499);
  for(unsigned i=0;i<128;++i) {
    Bytes in(P);
    for(auto& b:in)b=std::uint8_t(g());
    if(i&1)std::fill_n(in.begin(),P-1,0),in.back()=1;
    publish(in);reject(base,P);
  }
  publish(z);
  reject(base+1,P);reject(base,P+1);reject(base,0);reject(mem.size(),P);reject(base,QssdDisk::kMaxBulkTransactionBytes+P);
  {cosmic_pc::RamLaneScope lane;reject(base,P);}
  unsigned io=0;
  mem.attach_window(base+P+200,64,[&](U){++io;return std::uint8_t{};},[&](U,std::uint8_t){++io;});
  reject(base,2*P);reject(base+P,P);
  need(!io,"unexpected device access");
  const auto s=link.stats();
  total.trials+=s.dense_trials;total.learned+=s.dense_learned;total.reused+=s.dense_reused;
}
static unsigned compacted() {
  unsigned hits=0;
  for(unsigned p:{16u,32u}){
    cosmic_pc::MemoryFabric m(8ULL<<20,4ULL<<20);
    m.configure_seeded_field(0,1ULL<<20,true);
    LaplaceDma engine(m);
    auto data=motif(p,3);
    m.write_block(base,data.data(),data.size());
    need(m.connector_pages()>=3,"no compacted pages");
    auto x=engine.operand(Port::Video,base,data.size());
    need(x && x->period()==p && !std::memcmp(x->data(),data.data(),P),"compacted proof");
    const auto pinned=m.pin_writes();
    m.prepare_write(base+P,P);
    auto y=engine.operand(Port::Disk,base,data.size());
    need(x==y,"mixed dense and compacted proof");
    m.write_byte(base+2*P-1,data[2*P-1]^1);
    need(!engine.operand(Port::Disk,base,data.size()),"compacted and mutated");
    hits+=2;
  }
  return hits;
}
int main() try {
  Totals t; const auto connectors=compacted();
  exercise(false,t);exercise(true,t);
  std::cout<<"DENSE_PERIOD_PASS periods=32 bases=2 connectors="<<connectors<<" trials="<<t.trials<<" learned="<<t.learned<<" reused="<<t.reused
    <<" rejected="<<t.negative<<" commits="<<t.commits<<" identical_journals="<<t.journals
    <<" reopened_bytes="<<t.checked<<" mmio_calls=0 mismatches=0\n";
  return 0;
} catch(const std::exception& e){std::cerr<<"DENSE_PERIOD_FAIL "<<e.what()<<"\n";return 1;}
