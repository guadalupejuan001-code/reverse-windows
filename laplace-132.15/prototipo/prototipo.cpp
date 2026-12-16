// Standalone model, NOT an x86 emulator or a patch to Mundo X.
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
using U=uint64_t;
using Clock=std::chrono::steady_clock;
constexpr unsigned N=16, M=64;
void require(bool b,const char* msg){if(!b) throw std::runtime_error(msg);}
// Each cell represents one aligned word in its own simulated 64-byte line.
struct Cell {U value=0,version=0;};
struct Lane {U r=0, retired=0, generation=0; unsigned src=0,dst=0; bool active=true, nonlinear=false; U horizon=~U(0);};
struct State {std::array<Cell,M> mem{}; std::array<Lane,N> cpu{}; U code=0,mapping=0,event=0;};
struct Plan {unsigned id=0,src=0,dst=0,n=0; U r=0,retired=0,gen=0,sv=0,dv=0,source=0,code=0,mapping=0,event=0; bool nonlinear=false;};
struct Delta {U r=0,ops=0,iterations=0;};
struct Stats {U steps=0,ops=0,iterations=0,plans=0,waves=0,pool_calls=0,conflicts=0,fallbacks=0,grants=0,commits=0,invalid=0;};
// The host caller participates, as with SmpWorkers. The pool synchronizes
// the descriptor and the completed deltas, not access to the guest RAM.
class Pool {
 unsigned n; std::barrier<> begin,end; std::vector<std::thread> ts; std::function<void(unsigned,unsigned)> task; bool stop=false;
 public: explicit Pool(unsigned k):n(k),begin(k),end(k){for(unsigned i=1;i<n;++i)ts.emplace_back([&,i]{for(;;){begin.arrive_and_wait();if(stop)break;task(i,n);end.arrive_and_wait();}});}
 ~Pool(){stop=true;begin.arrive_and_wait();for(auto& t:ts)t.join();}
 void run(std::function<void(unsigned,unsigned)> f){task=std::move(f);begin.arrive_and_wait();task(0,n);end.arrive_and_wait();}
};
constexpr U A=6364136223846793005ULL;
U scalar_step(U r,U v,bool nonlinear){if(!nonlinear)return A*r+v; r^=v; r^=r>>12; r^=r<<25; r^=r>>27;return r*2685821657736338717ULL;}
// Power of affine map over Z/(2^64), without division or signed overflow.
Delta evaluate(const Plan& p,bool closed){
 if(!closed||p.nonlinear){U r=p.r;for(unsigned i=0;i<p.n;++i)r=scalar_step(r,p.source,p.nonlinear);return {r,U(p.n)*(p.nonlinear?5:2),p.n};}
 U m=A,b=p.source,rm=1,rb=0,ops=0;unsigned n=p.n;
 while(n){if(n&1){rb=m*rb+b;rm=m*rm;ops+=3;} n>>=1;if(n){b=m*b+b;m=m*m;ops+=3;}}
 return {rm*p.r+rb,ops+2,0};
}
unsigned allowance(const Lane& l,unsigned requested){return !l.active||l.retired>=l.horizon?0:unsigned(std::min<U>(requested,l.horizon-l.retired));}
Plan prepare(const State& s,unsigned id,unsigned requested){const auto& l=s.cpu[id];return {id,l.src,l.dst,allowance(l,requested),l.r,l.retired,l.generation,s.mem[l.src].version,s.mem[l.dst].version,s.mem[l.src].value,s.code,s.mapping,s.event,l.nonlinear};}
bool valid(const State& s,const Plan& p){const auto& l=s.cpu[p.id];return p.n&&allowance(l,p.n)==p.n&&l.r==p.r&&l.retired==p.retired&&l.generation==p.gen&&l.src==p.src&&l.dst==p.dst&&l.nonlinear==p.nonlinear&&s.code==p.code&&s.mapping==p.mapping&&s.event==p.event&&s.mem[p.src].version==p.sv&&s.mem[p.dst].version==p.dv;}
bool conflict(const Lane& a,const Lane& b){return a.dst==b.dst||a.dst==b.src||b.dst==a.src;}
void publish(State& s,const Plan& p,const Delta& d,Stats& st){auto& l=s.cpu[p.id];l.r=d.r;l.retired+=p.n;++l.generation; s.mem[p.dst].value=d.r;++s.mem[p.dst].version;st.steps+=p.n;st.ops+=d.ops;st.iterations+=d.iterations;++st.commits;}
// Canonical model: each iteration reads memory and immediately writes its result.
// Versions are metadata; equivalence compares guest-visible words and registers.
void reference_lane(State& s,unsigned id,unsigned requested){auto& l=s.cpu[id];unsigned n=allowance(l,requested);for(unsigned i=0;i<n;++i){l.r=scalar_step(l.r,s.mem[l.src].value,l.nonlinear);s.mem[l.dst].value=l.r;++s.mem[l.dst].version;++l.retired;}}
void fallback_lane(State& s,unsigned id,unsigned requested,Stats& st){auto& l=s.cpu[id];unsigned n=allowance(l,requested);reference_lane(s,id,requested);if(n){++l.generation;st.steps+=n;st.iterations+=n;st.ops+=U(n)*(l.nonlinear?5:2);++st.fallbacks;++st.commits;}}
// Only the coordinator may touch canonical state during the joint evaluation.
// All lanes in one wave must be independent, and no conflicting lane can
// overtake a pending earlier lane. An event/mapping mutation is modeled by
// version changes, never by unsynchronized C++ writes.
bool commit_wave(State& s,const std::array<Plan,N>& ps,const std::array<Delta,N>& ds,unsigned count,Stats& st){
 for(unsigned j=0;j<count;++j)if(!valid(s,ps[j]))return false;
 for(unsigned j=0;j<count;++j)publish(s,ps[j],ds[j],st);
 return true;
}
void joint(State& s,unsigned requested,Pool* pool,Stats& st,bool closed=true){
 unsigned pending=0;for(unsigned i=0;i<N;++i)if(allowance(s.cpu[i],requested))pending|=1U<<i;
 while(pending){
  std::array<unsigned,N> ids{};unsigned count=0,mask=0;
  for(unsigned i=0;i<N;++i)if(pending&(1U<<i)){
   bool dep=false;for(unsigned j=0;j<i;++j)if((pending&(1U<<j))&&conflict(s.cpu[i],s.cpu[j])){dep=true;++st.conflicts;break;}
   if(!dep){ids[count++]=i;mask|=1U<<i;}
  }
  require(count>0,"no progress");
  // Isolate self-aliasing loops: fixed-source affine proof is not applicable.
  if(s.cpu[ids[0]].src==s.cpu[ids[0]].dst){fallback_lane(s,ids[0],requested,st);pending&=~(1U<<ids[0]);continue;}
  unsigned k=0;mask=0;for(unsigned j=0;j<count;++j)if(s.cpu[ids[j]].src!=s.cpu[ids[j]].dst){ids[k++]=ids[j];mask|=1U<<ids[j];}count=k;
  std::array<Plan,N> ps{}; std::array<Delta,N> ds{};
  for(unsigned j=0;j<count;++j)ps[j]=prepare(s,ids[j],requested);
  st.plans+=count;++st.waves;
  auto eval=[&](unsigned worker,unsigned workers){for(unsigned j=worker;j<count;j+=workers)ds[j]=evaluate(ps[j],closed);};
  if(pool&&count>1){++st.pool_calls;pool->run(eval);}else eval(0,1);
  // Validate the whole wave before publishing ANY result. No throwing writes
  // in this fixed-size model. Production needs reserved no-fail QRAM commit.
  if(!commit_wave(s,ps,ds,count,st)){++st.invalid;for(unsigned j=0;j<count;++j)fallback_lane(s,ids[j],requested,st);}
  pending&=~mask;
 }
}
// Baseline: same evaluator, same workload, real mutex held for <=64 iterations.
// Only used on pairwise independent jobs so nondeterministic interleaving
// cannot alter guest results. The single-caller variant removes wakeup cost.
void baseline(State& s,unsigned n,Pool* pool,Stats& st,bool closed){
 std::mutex bus;std::array<Stats,N> local{};unsigned jobs=0;std::array<unsigned,N> ids{};for(unsigned i=0;i<N;++i)if(allowance(s.cpu[i],n))ids[jobs++]=i;
 auto run=[&](unsigned w,unsigned nw){for(unsigned j=w;j<jobs;j+=nw){auto id=ids[j];unsigned left=allowance(s.cpu[id],n);while(left){std::lock_guard<std::mutex> lock(bus);auto p=prepare(s,id,std::min(left,64U));auto d=evaluate(p,closed);publish(s,p,d,local[id]);++local[id].grants;left-=p.n;}}};
 if(pool&&jobs>1){++st.pool_calls;pool->run(run);}else run(0,1);
 for(auto x:local){st.steps+=x.steps;st.ops+=x.ops;st.iterations+=x.iterations;st.grants+=x.grants;st.commits+=x.commits;}
}
void equal(const State& a,const State& b){for(unsigned i=0;i<M;++i)require(a.mem[i].value==b.mem[i].value,"memory mismatch");for(unsigned i=0;i<N;++i){require(a.cpu[i].r==b.cpu[i].r,"register mismatch");require(a.cpu[i].retired==b.cpu[i].retired,"retire mismatch");}require(a.code==b.code&&a.mapping==b.mapping&&a.event==b.event,"event mismatch");}
State initial(unsigned active,bool nonlinear,U seed){State s;std::mt19937_64 rng(seed);for(auto& x:s.mem)x.value=rng();for(unsigned i=0;i<N;++i)s.cpu[i]={rng(),0,0,0,1+i,i<active,nonlinear,~U(0)};return s;}
void tests(Pool& pool){
 // Explicit stale guards; no staged result is published if ANY guard fails.
 unsigned guards=0;for(unsigned k=0;k<8;++k){auto s=initial(16,false,11);auto p=prepare(s,0,100);require(valid(s,p),"initial guard");switch(k){case 0:++s.mem[0].version;break;case 1:++s.mem[1].version;break;case 2:++s.code;break;case 3:++s.mapping;break;case 4:++s.event;break;case 5:++s.cpu[0].generation;break;case 6:s.cpu[0].active=false;break;case 7:s.cpu[0].horizon=99;break;}require(!valid(s,p),"stale accepted");++guards;}
 // Reject a stale SECOND delta before publishing a valid FIRST delta.
 {auto s=initial(2,false,11);std::array<Plan,N> ps{};std::array<Delta,N> ds{};Stats st;
 for(unsigned i=0;i<2;++i){ps[i]=prepare(s,i,100);ds[i]=evaluate(ps[i],true);}
 ++s.mem[2].version;s.mem[2].value^=7;auto unchanged=s;
 require(!commit_wave(s,ps,ds,2,st),"stale wave committed");equal(s,unchanged);require(st.steps==0&&st.commits==0,"partial retirement");
 auto ref=s;for(unsigned i=0;i<2;++i)reference_lane(ref,i,100);joint(s,100,&pool,st);equal(s,ref);}
 // Force RAW, WAR, WAW and self-alias; compare to a legal lane-ordered trace.
 std::mt19937_64 rng(0xc061);U cases=0,steps=0,conf=0,fb=0,waves=0;
 for(unsigned i=0;i<2000;++i){auto s=initial(1+rng()%16,i%3==0,rng());for(auto& l:s.cpu){if(i%2){l.src=rng()%17;l.dst=rng()%17;}if(rng()%4==0)l.horizon=rng()%192;}auto ref=s;Stats st;unsigned n=1+rng()%257;for(unsigned ep=0;ep<3;++ep){for(unsigned j=0;j<N;++j)reference_lane(ref,j,n);joint(s,n,&pool,st);equal(s,ref);}++cases;steps+=st.steps;conf+=st.conflicts;fb+=st.fallbacks;waves+=st.waves;}
 // Explicit all-16 and no-active boundaries.
 {auto s=initial(16,false,7),ref=s;Stats st;for(unsigned i=0;i<N;++i)reference_lane(ref,i,4096);joint(s,4096,&pool,st);equal(s,ref);require(st.waves==1&&st.steps==16*4096,"full wave");auto idle=initial(0,false,9);Stats z;joint(idle,4096,&pool,z);require(z.steps==0&&z.pool_calls==0,"idle work");}
 // Differential check of the affine power even for unsigned overflow and n=0.
 for(unsigned i=0;i<10000;++i){Plan p{};p.r=rng();p.source=rng();p.n=rng()%1024;require(evaluate(p,true).r==evaluate(p,false).r,"affine mismatch");}
 std::cout<<"TEST_PASS randomized_cases="<<cases<<" epochs="<<cases*3<<" modeled_steps="<<steps<<" conflict_edges_detected="<<conf<<" self_alias_fallbacks="<<fb<<" waves="<<waves<<" stale_guards="<<guards<<" atomic_rejection_checks=1 affine_checks=10000\n";
}
U fingerprint(const State& s){U h=0xfeedbabe;for(auto c:s.mem)h=(h^c.value)*1099511628211ULL;for(auto l:s.cpu){h=(h^l.r)*1099511628211ULL;h=(h^l.retired)*1099511628211ULL;}return h;}
struct Result{double wall,cpu;Stats st;U fingerprint;};
Result bench(State seed,unsigned n,unsigned epochs,Pool& pool,int mode){Stats st;auto start=Clock::now();auto c=std::clock();for(unsigned ep=0;ep<epochs;++ep){if(mode<=2)baseline(seed,n,mode==0?nullptr:&pool,st,mode!=2);else joint(seed,n,mode==4?&pool:nullptr,st,mode!=5);}auto end=Clock::now();auto cp=std::clock();return {std::chrono::duration<double,std::milli>(end-start).count(),1000.*(cp-c)/CLOCKS_PER_SEC,st,fingerprint(seed)};}
int main(int argc,char**argv){try{unsigned workers=argc>1?std::stoul(argv[1]):4;require(workers>=1&&workers<=16,"workers 1..16");Pool pool(workers);tests(pool);if(argc>2&&std::string(argv[2])=="tests")return 0;std::cout<<"workers,active,work,iterations_per_lane,epochs,mode,wall_ms_median,cpu_ms_median,guest_iterations,arithmetic_ops_model,host_loop_iterations_model,mutex_grants,waves,pool_calls,commits,state_fingerprint\n";for(unsigned active:{2U,16U})for(bool nl:{false,true})for(unsigned n:{64U,4096U}){unsigned epochs=n==64?3000:500;auto initial_state=initial(active,nl,42);auto ref=initial_state;for(unsigned i=0;i<N;++i)reference_lane(ref,i,n);U expected=0;for(int mode=0;mode<6;++mode){if(nl&&(mode==2||mode==5))continue;auto check=initial_state;Stats st;if(mode<=2)baseline(check,n,mode==0?nullptr:&pool,st,mode!=2);else joint(check,n,mode==4?&pool:nullptr,st,mode!=5);equal(check,ref);std::array<Result,5> res{};for(auto& r:res){r=bench(initial_state,n,epochs,pool,mode);if(mode==0)expected=r.fingerprint;require(r.fingerprint==expected,"bench fingerprint");}std::array<double,5> w{},c{};for(unsigned i=0;i<5;++i){w[i]=res[i].wall;c[i]=res[i].cpu;}std::sort(w.begin(),w.end());std::sort(c.begin(),c.end());const char* names[]={"mutex64_caller_law","mutex64_pool_law","mutex64_pool_scalar","joint_caller_law","joint_pool_law","joint_caller_scalar"};auto s=res[0].st;std::cout<<workers<<','<<active<<','<<(nl?"nonlinear":"affine")<<','<<n<<','<<epochs<<','<<names[mode]<<','<<std::fixed<<std::setprecision(3)<<w[2]<<','<<c[2]<<','<<s.steps<<','<<s.ops<<','<<s.iterations<<','<<s.grants<<','<<s.waves<<','<<s.pool_calls<<','<<s.commits<<','<<res[0].fingerprint<<'\n';}}}catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';return 1;}}
