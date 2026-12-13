// Independent of a guest OS. Compare the small live program with the
// complete ordered evaluator including the last validated prefix on faults.
#include "mundo_x/laplace/plan.hpp"
#include "virtio_sound.hpp"
#include "kd_serial.hpp"
#include <thread>
#include <random>
#include <iostream>
#include <stdexcept>
#include <tuple>
#include <deque>
using namespace mundo_x::laplace;
using U=std::uint64_t;
using Bytes=std::array<std::uint8_t,64>;
using Registers=std::array<U,16>;
static void require(bool ok,const char*msg){if(!ok)throw std::runtime_error(msg);}
struct Memory {
  Bytes data{},visible{};
  std::vector<std::tuple<U,unsigned,U>> journal;
  unsigned remaining=~0U;
  bool refuse=false;
  std::size_t size()const{return journal.size();}
  bool load(U address,unsigned bytes,U& out){
    if(!remaining)return false;
    --remaining;
    out=0;
    for(unsigned i=0;i<bytes;++i)out|=U(data[(address+i)&63])<<(8*i);
    return true;
  }
  static void put(Bytes& b,U at,unsigned n,U value){
    for(unsigned i=0;i<n;++i)b[(at+i)&63]=std::uint8_t(value>>(8*i));
  }
  bool store(U address,unsigned bytes,U value){
    if(!remaining)return false;
    --remaining;
    journal.emplace_back(address,bytes,value);
    put(data,address,bytes,value);
    return true;
  }
  bool commit(std::size_t n){
    if(refuse)return false;
    require(n<=journal.size(),"commit past end of journal");
    for(std::size_t i=0;i<n;++i) {
      const auto& [a,k,x]=journal[i];
      put(visible,a,k,x);
    }
    return true;
  }
};

static Place reg(unsigned i){return {Space::Register,std::uint16_t(i),64};}
static void circuits(){
  std::mt19937_64 rng(0x5052494d45ULL);
  unsigned accepted=0,guards=0,shorts=0,ram=0;
  constexpr unsigned cases=12000;
  for(unsigned trial=0;trial<cases;++trial){
    Composer c;
    auto& g=c.graph();
    Registers r;
    for(auto& x:r)x=rng();
    r[3]=1+rng()%300;
    const auto width=8U<<(trial%4);
    auto a=c.value(reg(0)), b=c.value(reg(1)), fixed=c.value(reg(5));
    auto next=g.binary(Op::Add,c.value(reg(3)),g.constant(UINT64_MAX,64));
    auto x=g.extract(a,0,width);
    auto y=g.extract(b,0,width);
    auto invariant=g.binary(Op::Xor,g.extract(fixed,0,width),g.constant(rng(),width));
    auto rot=g.constant(rng()%130,width);
    auto shift=Op(unsigned(Op::Shl)+rng()%5);
    auto op=Op(unsigned(Op::Add)+rng()%6);
    auto v=g.binary(op,g.binary(shift,x,rot),invariant);
    auto cmp=g.compare(trial&1 ? Op::Ult:Op::Slt,y,v);
    v=g.select(cmp,g.invert(v),g.binary(Op::Add,v,y));
    if(trial%3!=0) {
      ++ram;
      auto p=c.value(reg(2));
      c.store(p,v,width);
      auto q=g.binary(Op::Add,p,g.constant(rng()%66+1,64));
      auto z=c.load(q,width);
      v=g.binary(Op::Xor,v,z);
      c.store(q,v,width);
      c.load(g.binary(Op::Add,p,g.constant(23,64)),8); // unused but may fault
      c.assign(reg(2),g.binary(Op::Add,p,g.constant(rng()%9,64)));
    }
    c.assign(reg(1),a);
    c.assign(reg(0),trial%11==0?b:g.extend(trial%2?Op::SignExtend:Op::ZeroExtend,v,64));
    c.assign(reg(3),next);
    c.assign({Space::Flags,0,1},g.opaque(7,1,a,b));
    c.branch(g.invert(g.compare(Op::Eq,next,g.constant(0,64))));
    c.work(8);
    auto plan=Plan::compile(c.finish());
    require(plan.has_circuit(),"unexpected missing circuit");
    Memory m;
    for(auto& byte:m.data)byte=std::uint8_t(rng());
    m.visible=m.data;
    if(trial%5==1)m.remaining=rng()%64;
    m.refuse=trial%17==7;
    auto other=m;
    auto save=r;
    auto l=Plan::Decline::None,d=l;
    unsigned sl=0,sd=0,limit=trial%9==8?512U:unsigned(rng()%90);
    auto n=plan.resolve_ordered(r,m,limit,4,l,&sl);
    auto k=plan.execute_circuit(save,other,limit,4,d,&sd);
    require(n==k && sl==sd && l==d && save==r && m.visible==other.visible,"circuit changed state");
    accepted+=n>0;
    guards+=l==Plan::Decline::Guard;
    shorts+=l==Plan::Decline::FewRounds;
  }
  for(auto effect:{effect::ReadsTime,effect::Device,effect::Serializes,effect::Interrupts,effect::Unknown}){
    Composer c;c.effect(effect);c.branch(c.graph().constant(1,1));
    require(!Plan::compile(c.finish()).has_circuit(),"effect entered circuit");
  }
  require(accepted+guards+shorts==cases && guards>0 && shorts>0,"coverage");
  std::cout<<"CIRCUIT_DIFFERENTIAL_PASS cases="<<cases<<" ram="<<ram<<" accepted="<<accepted
           <<" guard="<<guards<<" short="<<shorts<<" barriers=5\n";
}

static void io(){
  using namespace reverse_windows;
  using namespace std::chrono_literals;
  AudioRing ring;
  AudioRing::Format fmt;
  std::array<std::uint8_t,256> in{},out{};
  std::deque<std::uint8_t> ref;
  std::mt19937 rng(903);
  for(unsigned i=0;i<20000;++i) {
    if(i%211==0){ring.configure(32000+i,1,8,127);ref.clear();}
    auto n=rng()%256;
    if(rng()%2) {
      for(auto& b:in)b=std::uint8_t(rng());
      ring.put(in.data(),n);
      for(unsigned j=0;j<n && ref.size()<127;++j) ref.push_back(in[j]);
    } else {
      auto got=ring.consume(out.data(),n,fmt,0ms);
      require(fmt.rate==32000+i-i%211 && got==std::min<std::size_t>(n,ref.size()),"format or length");
      for(unsigned j=0;j<got;++j) {require(out[j]==ref.front(),"PCM mismatch");ref.pop_front();}
    }
    require(ring.queued()==ref.size(),"queue mismatch");
  }
  ring.configure(16000,1,16,64);
  require(!ring.consume(out.data(),16,fmt,1ms),"unexpected PCM");
  std::thread t([&]{std::this_thread::sleep_for(5ms);ring.configure(48000,2,16,64);ring.put(in.data(),16);});
  auto got=ring.consume(out.data(),16,fmt,1000ms);
  t.join();
  require(got==16 && fmt.rate==48000 && fmt.channels==2 && std::equal(in.begin(),in.begin()+16,out.begin()),"wake");
  KdSerial com;
  com.connected(true);
  for(unsigned j=0;j<300;++j){
    for(auto b:in)com.write(KdSerial::base,1,b);
    require(com.available_to_host()==256 && com.drain(out.data(),137)==137 && com.available_to_host()==119,"COM1 partial");
    require(com.drain(out.data()+137,119)==119 && out==in && !com.available_to_host(),"COM1 order");
  }
  std::cout<<"HOST_IO_PASS audio_cases=20000 changed_format=1 wake=1 timeout=1 serial_bytes=76800\n";
}
int main() try { circuits();io(); }
catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
