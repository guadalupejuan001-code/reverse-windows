// Observación limitada al huésped de prueba. No escribe en el huésped.
using TrWord = std::uint64_t;
struct WimRef { TrWord prefix, hash, full; unsigned bytes, result; };
struct TraceWatch {
  TrWord ret,sp,begin,site,source,ctx,origin,tag;
  std::array<TrWord,8> args;
  std::array<TrWord,8> before;
  WimRef ref;
};
std::vector<TraceWatch> traces_;
static TrWord trhash(const std::uint8_t* p, unsigned n){
  TrWord v=1469598103934665603ULL;
  while(n--)v=(v^*p++)*1099511628211ULL;
  return v;
}
bool trread(TrWord p,void* dest,unsigned n){
  if(p<65536 || !canonical(p))return false;
  while(n){
    const auto size=std::min(n,4096U-unsigned(p&4095));
    auto addr=firmware_ram_page(p,size,false);
    if(!addr || memory.intersects_quantum_bytes(*addr,size))return false;
    memory.read_block(*addr,(std::uint8_t*)dest,size);
    dest=(std::uint8_t*)dest+size;p+=size;n-=size;
  }
  return true;
}
TrWord trsum(TrWord p,unsigned n){
  std::array<std::uint8_t,32768> b;
  return n<=b.size() && trread(p,b.data(),n) ? trhash(b.data(),n) : 0;
}
void tracelog(const std::string& s){
  static std::ofstream file("registro/pasos-wim.txt");
  static unsigned rows=0;
  if(rows++<30000)file<<s<<std::endl;
}
bool probe_return(TrWord ip)const{
  return !traces_.empty() && ip==traces_.back().ret && regs[ESP]==traces_.back().sp+8;
}
void trcheck(){
  if(on_ram_lane())lane_board();
  auto w=traces_.back();traces_.pop_back();
  if(w.ctx!=cr3)return;
  std::ostringstream o;
  o<<"R "<<std::hex<<w.site<<" "<<w.ret<<" "<<regs[EAX]<<std::dec<<" "<<instructions-w.begin;
  for(unsigned i=0;i<8;++i){
    auto p=w.args[i];
    if(p<65536 || !canonical(p))continue;
    auto now=trsum(p,64);
    if(!now)continue;
    if(trsum(p,w.ref.result)==w.ref.full)o<<" output="<<i;
    else if(now!=w.before[i]){
       TrWord val=0;trread(p,&val,8);
       o<<" changed="<<i;
       if(std::uint32_t(val)==w.ref.result)o<<" size";
    }
  }
  TrWord n=0;
  if(w.args[5]==w.sp+0x90 || w.args[5]==w.sp+0xc8){
    if(trread(w.args[5],&n,8))o<<" length="<<unsigned(n)<<" upper_equal="<<(n>>32==w.origin>>32)<<" ctx_equal="<<(trsum(w.args[0],512)==w.tag);
  }
  tracelog(o.str());
}
void trcall(TrWord site,TrWord ret){
  if(on_ram_lane()||!is_long_mode())return;
  std::array<TrWord,8> a={regs[ECX],regs[EDX],regs[R8],regs[R9]};
  bool length=false;unsigned ptr=0;
  for(unsigned i=0;i<4;++i){
     if(a[i]>=32 && a[i]<=32768)length=true;
     if(a[i]>=65536 && canonical(a[i]))++ptr;
  }
  if(!length||!ptr)return;
  static const auto refs=[](){
    std::unordered_multimap<TrWord,WimRef> tab;
    std::ifstream f("ref.dat",std::ios::binary);WimRef w;
    while(f.read((char*)&w,sizeof(w)))tab.emplace(w.prefix,w);
    return tab;
  }();
  static std::unordered_map<TrWord,unsigned> counts;
  bool shape=false;
  for(unsigned i=0;i<4;++i)shape|=a[i]==32768;
  if(shape && ptr>=2 && counts.size()<4000){
    auto& n=counts[site];
    if(++n==4 || n==50 || n==400 || n==5000){
      std::ostringstream s;s<<"S "<<std::hex<<site<<" "<<ret<<" "<<trsum(site,64)<<std::dec<<" "<<n;
      for(unsigned i=0;i<4;++i)s<<" "<<std::hex<<a[i];
      tracelog(s.str());
    }
  }
  for(unsigned i=0;i<4;++i){
    TrWord v;if(!trread(a[i],&v,sizeof(v)))continue;
    auto range=refs.equal_range(v);
    if(range.first==range.second)continue;
    for(auto jt=range.first;jt!=range.second;++jt){
      const auto& ref=jt->second;
      if(trsum(a[i],ref.bytes)!=ref.hash)continue;
      trread(regs[ESP]+0x28,a.data()+4,32);
      if(traces_.size()==12)traces_.clear();
      TraceWatch w{ret,regs[ESP],instructions,site,a[i],cr3,0,trsum(site,64),a,{},ref};
      std::ostringstream o;
      o<<"C "<<std::hex<<site<<" "<<ret<<" "<<w.tag<<" "<<trsum(site,256)<<" "<<trsum(site,1024)<<" "<<trsum(ret-32,64)<<" "<<cr3<<" "<<w.sp<<std::dec<<" "<<instructions<<" "<<cpl()<<" "<<i<<" "<<ref.bytes<<" "<<ref.result;
      for(unsigned s=0;s<8;++s){
        w.before[s]=trsum(a[s],64);
        o<<std::hex<<" "<<a[s];
      }
      if(a[5]==w.sp+0x90 || a[5]==w.sp+0xc8){
        w.tag=trsum(a[0],512);
        if(trread(a[5],&w.origin,8))o<<std::dec<<" length="<<unsigned(w.origin);
      }
      tracelog(o.str());traces_.push_back(w);return;
    }
  }
}
