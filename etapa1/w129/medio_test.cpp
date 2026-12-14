#include "laplace_wim_media.hpp"
#include <iostream>
#include <thread>
#include <atomic>
using namespace reverse_windows;
using Bytes=std::vector<std::uint8_t>;
struct Tree final: QssdFileTree {
  explicit Tree(std::size_t bytes):QssdFileTree(bytes,[](auto,auto*,auto){return false;}) {
    entries_={{u"",0,true,0,{},{1}},{u"SOURCES",0,true,0,{},{2}},
              {u"BOOT.WIM",1,false,bytes,{{0,bytes}}, {}}};
  }
};
static void check(bool condition){
  static int n=0; ++n; if(!condition)throw std::runtime_error("WIM media check failed at "+std::to_string(n));
}
int main(){
  Bytes disk(16384);
  Tree tree(disk.size());
  bool present=true;
  auto direct=[&](std::uint64_t at,std::uint8_t* out,std::size_t n){
    if(!present || at>disk.size() || n>disk.size()-at)return false;
    std::memcpy(out,disk.data()+at,n);return true;
  };
  auto put=[&](unsigned at,std::uint64_t n,unsigned size=4){
    for(unsigned i=0;i<size;++i)disk.at(at+i)=std::uint8_t(n>>(i*8));
  };
  std::memcpy(disk.data(),"MSWIM",5);
  put(8,208);put(16,0x40002);put(20,32768);put(40,1,2);put(42,1,2);
  put(48,100);put(56,256);put(64,100);
  auto row=[&](unsigned at,unsigned pos,unsigned bytes,unsigned n){
    put(at,bytes);disk[at+7]=4;put(at+8,pos);put(at+16,n);put(at+24,1,2);
  };
  row(256,8192,472,1024);row(306,4096,904,32768+4096);
  put(4096,500);
  for(unsigned i=4100;i<5000;++i)disk[i]=std::uint8_t(i);
  LaplaceWimMedia map;
  check(map.open(tree,direct));
  check(!map.contains(disk.data()+4100,500,32768));
  map.observe(4096,disk.data()+4096,1);
  check(map.indexed()==0);
  map.observe(4096,disk.data()+4096,512);
  check(!map.contains(disk.data()+4600,400,4096));
  map.observe(4608,disk.data()+4608,3);
  check(!map.contains(disk.data()+4600,400,4096));
  map.observe(4611,disk.data()+4611,509);
  check(map.contains(disk.data()+4100,500,32768));
  check(!map.contains(disk.data()+4100,500,32767));
  // The full prefix arrived in three consecutive reads. Verify every split.
  check(map.contains(disk.data()+4600,400,4096));
  for(unsigned p=1;p<16;++p) {
    LaplaceWimMedia split;
    check(split.open(tree,direct));
    split.observe(4096,disk.data()+4096,504+p);
    split.observe(4601+p,disk.data()+4601+p,100);
    check(!split.contains(disk.data()+4600,400,4096)); // one byte missing
    split.observe(4600,disk.data()+4600,p);
    split.observe(4600+p,disk.data()+4600+p,16-p);
    check(split.contains(disk.data()+4600,400,4096));
    check(split.indexed()==2);
  }
  for(int i=0;i<2;++i)map.observe(0,disk.data(),disk.size());
  check(map.indexed()==3 && map.contains(disk.data()+4600,400,4096));
  check(map.contains(disk.data()+8192,472,1024));
  auto candidate=Bytes(disk.begin()+4100,disk.begin()+4600);
  candidate.back()^=1;
  check(!map.contains(candidate.data(),500,32768));
  std::atomic<bool> valid{true};
  std::array<std::thread,8> workers;
  for(auto& th:workers)th=std::thread([&] {
    for(unsigned i=0;i<256;++i) {
      map.observe(4096,disk.data()+4096,904);
      if(!map.contains(disk.data()+4100,500,32768) ||
         map.contains(candidate.data(),500,32768) || map.indexed()!=3)valid=false;
    }
  });
  for(auto& th:workers)th.join();
  check(valid);
  present=false;
  check(!map.contains(disk.data()+4100,500,32768));present=true;
  put(4096,9400);
  LaplaceWimMedia bad;
  check(bad.open(tree,direct));bad.observe(0,disk.data(),disk.size());
  check(bad.indexed()==1);
  put(306+8,8192);
  check(!LaplaceWimMedia().open(tree,direct));
  put(306+8,4096);
  for(auto pos:{8,21,40,42,48,57,64}){
    disk[pos]^=128;
    check(!LaplaceWimMedia().open(tree,direct));
    disk[pos]^=128;
  }
  std::cout<<"WIM_MEDIA_PASS blocks=3 split=15 gaps=15 concurrent=2048 stale=1 bad_table=1\n";
}
