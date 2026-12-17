#include "smp_workers.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include <iostream>
#include <stdexcept>
using Pool = reverse_windows::SmpWorkers;
using Clock = std::chrono::steady_clock;
using U = std::uint64_t;
struct alignas(64) Slot { U visits = 0, result = 0; };
void check(bool b) { if (!b) throw std::runtime_error("worker invariant"); }
U cpu_ns() { return U(std::clock())*1000000000ull/CLOCKS_PER_SEC; }
int main(int argc,char** argv) {
  if (argc == 1) {
    Pool pool(7); std::array<Slot,7> slots{};
    check(pool.try_run(1,[](auto,auto){std::abort();})==0);
    for(unsigned i=0;i<30000;++i) {
      const unsigned n=2+(i*5)%6;
      const bool fail=i%167==3;
      bool caught=false;
      try {
        check(pool.try_run(n,[&](unsigned lane,unsigned size) {
          check(size==n && lane<n);
          slots[lane].visits++;slots[lane].result=i+1;
          if(lane==0 || !(i%13))check(pool.try_run(2,[](auto,auto){std::abort();})==0);
          if(fail && lane==i%n) throw i;
        })==n);
      } catch (unsigned z) { check(z==i);caught=true; }
      check(caught==fail);
      for(unsigned j=0;j<n;++j)check(slots[j].result==i+1);
      if(!(i%157)) std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    std::atomic<unsigned> success{0},total{0};
    auto run=[&]{
      for(unsigned i=0;i<5000;++i)
        if(pool.try_run(4,[&](auto,auto){total.fetch_add(1);}))++success;
    };
    std::thread t(run),u(run);run(); t.join();u.join();
    check(success>0 && total==success*4);
    auto a=cpu_ns();std::this_thread::sleep_for(std::chrono::milliseconds(150));
    std::cout<<"WORKERS_PASS waves=30000 concurrent="<<success<<" idle_cpu_ns="<<cpu_ns()-a<<" idle_ms=150\n";
    return 0;
  }
  const auto n=unsigned(std::stoul(argv[1]));
  const unsigned rounds=std::stoul(argv[2]), work=std::stoul(argv[3]);
  check(n>=2 && n<=16);
  std::array<Slot,16> data{};
  Pool pool(n);
  auto job=[&](auto lane,auto size){
    U x=data[lane].result+lane+size;
    for(unsigned k=0;k<work;++k)x=(x^(x>>21))*U(0x9e3779b185ebca87ull)+k;
    data[lane].result=x; ++data[lane].visits;
  };
  for (unsigned i=0;i<200;++i)check(pool.try_run(n,job)==n);
  auto t=cpu_ns();auto start=Clock::now();
  for(unsigned i=0;i<rounds;++i)check(pool.try_run(n,job)==n);
  U elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
  U spent=cpu_ns()-t, digest=0;
  for(unsigned i=0;i<n;++i){check(data[i].visits==200+rounds);digest+=data[i].result;}
  std::cout<<"{\"hosts\":"<<n<<",\"work\":"<<work<<",\"rounds\":"<<rounds<<",\"cpu_ns\":"<<spent
           <<",\"wall_ns\":"<<elapsed<<",\"digest\":"<<digest<<"}\n";
}
