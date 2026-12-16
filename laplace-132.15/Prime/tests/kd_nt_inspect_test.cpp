#include "kd_nt_inspect.hpp"
#include <iostream>
#include <map>
#include <stdexcept>

namespace nt=reverse_windows::kd_nt;
struct Memory {
  struct Result { bool success; };
  std::map<std::uint64_t,std::uint8_t> bytes;
  Result read(std::uint64_t address,std::uint8_t* out,unsigned n) const {
    for(unsigned i=0;i<n;++i) {
      auto p=bytes.find(address+i);
      if(p==bytes.end())return {false};
      out[i]=p->second;
    }
    return {true};
  }
  void put(std::uint64_t address,std::uint64_t value,unsigned n=8) {
    for(unsigned i=0;i<n;++i)bytes[address+i]=std::uint8_t(value>>(8*i));
  }
  void link(std::uint64_t a,std::uint64_t next,std::uint64_t prev){put(a,next);put(a+8,prev);}
};
void contains(const std::string& s,const char* token) {
  if(s.find(token)==s.npos)throw std::runtime_error(token);
}
int main() try {
  constexpr std::uint64_t base=0xfffff80001000000ULL, p=base+0x2000000,
    mod=p+0x1000, label=p+0x2000, cpu=p+0x3000, thread=p+0x4000;
  const auto head=base+nt::process_list;
  Memory m;
  m.link(head,p+0x448,p+0x448);m.link(p+0x448,head,head);
  m.put(p+0x440,4);m.put(p+0x5f0,12,4);
  for(unsigned i=0;i<15;++i)m.put(p+0x5a8+i,i<6?"System"[i]:0,1);
  m.link(base+nt::module_list,mod,mod);m.link(mod,base+nt::module_list,base+nt::module_list);
  m.put(mod+0x58,6,2);m.put(mod+0x5a,6,2);m.put(mod+0x60,label);
  m.put(label,'X',2);m.put(label+2,0xe9,2);m.put(label+4,'"',2);
  m.put(mod+0x30,base);m.put(mod+0x40,0x1046000,4);
  m.put(base+nt::processor_block,cpu);m.put(cpu+8,thread);
  m.put(thread+0x478,4);m.put(thread+0x480,12);
  m.put(thread+0x184,2,1);m.put(thread+0x283,23,1);
  const auto wait=thread+0x1000, object=wait+0x1000;
  m.link(p+0x5e0,thread+0x4e8,thread+0x4e8);
  m.link(thread+0x4e8,p+0x5e0,p+0x5e0);
  m.put(thread+0xd0,wait);m.put(thread+0x24b,1,1);m.put(wait+0x11,4,1);
  m.put(wait+0x18,thread);m.put(wait+0x20,object);m.put(object,2,1);
  const auto take=[&](){std::ostringstream o;nt::write_verified(o,m,base,1);return o.str();};
  auto s=take();
  contains(s,"System");contains(s,"X\\u00e9\\u0022");
  contains(s,"\"pid\":\"0x0000000000000004\",\"threads\":12");
  contains(s,"\"tid\":\"0x000000000000000c\",\"state\":2,\"wait_reason\":null");
  contains(s,"\"wait_object\":null");
  m.put(thread+0x184,5,1);contains(take(),"\"wait_reason\":23");contains(take(),"\"wait_object_type\":2");
  m.put(wait+0x18,thread-8);contains(take(),"\"wait_object\":null");m.put(wait+0x18,thread);
  m.put(thread+0x478,17);contains(take(),"\"owner_matches\":false");contains(take(),"\"wait_object\":null");m.put(thread+0x478,4);
  m.put(wait+0x11,5,1);contains(take(),"\"wait_object\":null");m.put(wait+0x11,4,1);
  m.put(p+0x450,0);contains(take(),"inconsistent_links");
  m.link(p+0x448,p+0x448,head);contains(take(),"\"status\":\"cycle\"");
  m.put(head,0);contains(take(),"uninitialized");
  m.put(head,15);contains(take(),"invalid_link");
  m.bytes.erase(head);contains(take(),"link_unreadable");
  m.bytes.erase(label);contains(take(),"\"name\":null");
  if(nt::range(UINT64_MAX-3,5) || nt::range(0x00007ffffff00000ULL,1))
    throw std::runtime_error("unchecked range");
  std::cout<<"NT_INSPECT_PASS lists=2 cpu=1 missing_reads broken_links cycles bounds unicode wait_state\n";
} catch(const std::exception& ex){std::cerr<<ex.what()<<'\n';return 1;}
