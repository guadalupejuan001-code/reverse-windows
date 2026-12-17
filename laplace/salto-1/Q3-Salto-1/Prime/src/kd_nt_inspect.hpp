#pragma once
#include "windows_bugcheck_capture.hpp"

#include <limits>
#include <optional>
#include <set>
#include <vector>
#include <sstream>

namespace reverse_windows::kd_nt {

// Windows 10 19041.2965 / ntkrnlmp.pdb, GUID and age in kBugcheck2965Profile.
// All reads run at a stopped-machine boundary and return copies.
constexpr std::uint32_t module_list=0xc2a2b0, process_list=0xc1e0a0, processor_block=0xcfdcc0;
inline bool range(std::uint64_t va, std::size_t n) {
  return n && bugcheck_detail::kernel_address(va) && n-1<=UINT64_MAX-va;
}
template<class Reader>
std::optional<std::uint64_t> number(const Reader& r,std::uint64_t address,unsigned width) {
  std::array<std::uint8_t,8> bytes{};
  if(width>bytes.size() || !range(address,width) || !r.read(address,bytes.data(),width).success) return {};
  return bugcheck_detail::le(bytes.data(),width);
}
inline void value(std::ostream& o,std::optional<std::uint64_t> n,bool hex=false) {
  if(!n) o<<"null";
  else if(hex) bugcheck_detail::hex(o,*n);
  else o<<*n;
}
template<class Reader>
void image_name(std::ostream& o,const Reader& r,std::uint64_t va) {
  std::array<std::uint8_t,15> buf{};
  if(!r.read(va,buf.data(),buf.size()).success) { o<<"null";return; }
  std::string s;
  for(auto c:buf) {if(!c) break;s.push_back(c>=32&&c<127?char(c):'?');}
  bugcheck_detail::quoted(o,s);
}
template<class Reader>
void module_name(std::ostream& o,const Reader& r,std::uint64_t va) {
  const auto len=number(r,va,2), cap=number(r,va+2,2), ptr=number(r,va+8,8);
  if(!len||!cap||!ptr||(*len&1)||*len>*cap||*len>512) {o<<"null";return;}
  if(!*len) {o<<"\"\"";return;}
  std::array<std::uint8_t,512> bytes{};
  if(!range(*ptr,*len)||!r.read(*ptr,bytes.data(),*len).success){o<<"null";return;}
  // Preserve Unicode as JSON UTF-16 escapes, including valid surrogate pairs.
  const char* digits="0123456789abcdef";
  o<<'"';
  for(std::size_t i=0;i<*len;i+=2) {
    unsigned c=bytes[i]+256u*bytes[i+1];
    if(c>=32&&c<127&&c!='"'&&c!='\\') o<<char(c);
    else o<<"\\u"<<digits[c>>12]<<digits[(c>>8)&15]<<digits[(c>>4)&15]<<digits[c&15];
  }
  o<<'"';
}
using Clock=std::chrono::steady_clock;
template<class Reader,class Visitor>
void list(std::ostream& o,const Reader& r,std::uint64_t head,unsigned link,unsigned extent,
          unsigned limit,Clock::time_point deadline,Visitor visit) {
  const char* status="ok";
  auto next=number(r,head,8);
  std::uint64_t previous=head;
  std::set<std::uint64_t> seen;
  o<<"{\"entries\":[";
  while(true) {
    if(!next){status="link_unreadable";break;}
    if(!*next){status="uninitialized";break;}
    if(*next==head) {
      if(number(r,head+8,8)!=std::optional<std::uint64_t>(previous)) status="inconsistent_links";
      break;
    }
    if(Clock::now()>=deadline){status="time_limit";break;}
    if(seen.size()>=limit){status="entry_limit";break;}
    if(*next<link || (*next&7) || !range(*next-link,extent)) {status="invalid_link";break;}
    if(!seen.insert(*next).second) {status="cycle";break;}
    if(number(r,*next+8,8)!=std::optional<std::uint64_t>(previous)){status="inconsistent_links";break;}
    if(previous!=head)o<<',';
    visit(*next-link);
    previous=*next;
    next=number(r,previous,8);
  }
  o<<"],\"status\":\""<<status<<"\"}";
}
// Examine only the first active KWAIT_BLOCK of a waiting ETHREAD. The union
// at +0x18 can also hold a queue, so require a back reference to this thread.
template<class Reader>
void thread_entry(std::ostream& o,const Reader& r,std::uint64_t thread,
                  std::optional<std::uint64_t> process_id) {
  const auto owner=number(r,thread+0x478,8);
  const bool matched=owner && process_id && owner==process_id;
  const auto state=number(r,thread+0x184,1);
  const bool waiting=matched && state && *state==5;
  std::optional<std::uint64_t> object;
  if(waiting) {
    const auto count=number(r,thread+0x24b,1);
    const auto block=number(r,thread+0xd0,8);
    if(count && *count>0 && block && range(*block,0x30) &&
        number(r,*block+0x11,1)==4 && number(r,*block+0x18,8)==thread) {
      auto candidate=number(r,*block+0x20,8);
      if(candidate && range(*candidate,0x18) && !(*candidate&7)) object=candidate;
    }
  }
  o<<"{\"thread\":";bugcheck_detail::hex(o,thread);
  o<<",\"tid\":";value(o,number(r,thread+0x480,8),true);
  o<<",\"owner_matches\":"<<(matched?"true":"false")<<",\"state\":";value(o,state);
  o<<",\"wait_reason\":";value(o,waiting?number(r,thread+0x283,1):std::nullopt);
  o<<",\"wait_object\":";value(o,object,true);
  o<<",\"wait_object_type\":";value(o,object?number(r,*object,1):std::nullopt);
  o<<'}';
}
template<class Reader>
void write_verified(std::ostream& o,const Reader& r,std::uint64_t base,unsigned processors) {
  const auto deadline=Clock::now()+std::chrono::milliseconds(60);
  o<<"{\"status\":\"identity_verified\",\"kernel_base\":";
  bugcheck_detail::hex(o,base);
  o<<",\"modules\":";
  list(o,r,base+module_list,0,0x68,256,deadline,[&](auto e) {
    o<<"{\"name\":";module_name(o,r,e+0x58);
    o<<",\"base\":";value(o,number(r,e+0x30,8),true);
    o<<",\"size\":";value(o,number(r,e+0x40,4));o<<'}';
  });
  std::vector<std::pair<std::uint64_t,std::optional<std::uint64_t>>> processes;
  o<<",\"processes\":";
  list(o,r,base+process_list,0x448,0x5f4,128,deadline,[&](auto e) {
    o<<"{\"name\":";image_name(o,r,e+0x5a8);
    const auto pid=number(r,e+0x440,8);
    processes.emplace_back(e,pid);
    o<<",\"pid\":";value(o,pid,true);
    o<<",\"threads\":";value(o,number(r,e+0x5f0,4));o<<'}';
  });
  o<<",\"current_threads\":[";
  unsigned cpu=0;
  for(;cpu<processors&&Clock::now()<deadline;++cpu) {
    if(cpu)o<<',';
    auto prcb=number(r,base+processor_block+8*cpu,8);
    auto thread=prcb&&range(*prcb,16)?number(r,*prcb+8,8):std::nullopt;
    o<<"{\"cpu\":"<<cpu<<",\"thread\":";value(o,thread,true);
    if(thread&&range(*thread,0x488)) {
      const auto state=number(r,*thread+0x184,1);
      o<<",\"pid\":";value(o,number(r,*thread+0x478,8),true);
      o<<",\"tid\":";value(o,number(r,*thread+0x480,8),true);
      o<<",\"state\":";value(o,state);
      o<<",\"wait_reason\":";value(o,state&&*state==5?number(r,*thread+0x283,1):std::nullopt);
    }
    o<<'}';
  }
  o<<"],\"thread_scan_complete\":"<<(cpu==processors?"true":"false")<<",\"thread_lists\":[";
  unsigned remaining=256, listed=0;
  for(const auto& [e,pid]:processes) {
    if(!remaining || Clock::now()>=deadline) break;
    if(listed++) o<<',';
    o<<"{\"pid\":";value(o,pid,true);o<<",\"threads\":";
    list(o,r,e+0x5e0,0x4e8,0x4f8,std::min(remaining,64u),deadline,[&](auto thread) {
      --remaining;
      thread_entry(o,r,thread,pid);
    });
    o<<'}';
  }
  o<<"],\"thread_lists_processes_visited\":"<<listed<<"}";
}
} // namespace reverse_windows::kd_nt
