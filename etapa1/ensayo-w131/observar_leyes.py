# Record structural graphs only. No memory contents, addresses, or code bytes.
from pathlib import Path
d=Path('deps/mundo-X/pc-android/native')
cpu=d/'x86_cpu.hpp'
s=cpu.read_text()
i=s.index('  static constexpr std::uint64_t kLocalApicAddress')
s=s[:i]+r'''  inline static std::unordered_map<std::string,std::uint64_t> shapes;
  inline static std::mutex shape_lock;
  unsigned shape_countdown=1;
  static std::string shape_report() {
    std::lock_guard<std::mutex> g(shape_lock);
    std::vector<std::pair<std::uint64_t,std::string>> out;
    for(auto& v:shapes) out.emplace_back(v.second,v.first);
    std::sort(out.rbegin(),out.rend());
    std::ostringstream stream;
    for(unsigned i=0;i<out.size() && i<48;++i) stream<<out[i].first<<" "<<out[i].second<<"\n";
    return stream.str();
  }
  template<class T> void shape_sample(const T& plan,unsigned count,unsigned steps,unsigned mask) noexcept {
    if(--shape_countdown) return;
    shape_countdown=97;
    try {
      const auto& law=plan.law();
      std::ostringstream out;
      out<<count<<"/"<<mask<<"/"<<unsigned(plan.reject())<<" ";
      for(unsigned i=0;i<law.graph.size();++i){
        const auto& item=law.graph[i];
        out<<unsigned(item.op)<<":"<<item.bits;
        for(auto arg:{item.a,item.b,item.c}) if(arg!=0xffffffffU) out<<","<<arg;
        if(unsigned(item.op)==1) out<<"r"<<(item.imm&65535);
        else if(item.imm<=64) out<<"+"<<item.imm;
        else out<<"*";
        out<<" ";
      }
      for(const auto& a:law.assigns) out<<"r"<<a.place.index<<"="<<a.value<<" ";
      for(const auto& a:law.stores) out<<"m"<<a.address<<"="<<a.value<<" ";
      out<<"?"<<law.taken;
      std::lock_guard<std::mutex> g(shape_lock);
      if(shapes.size()<4096 || shapes.count(out.str()))shapes[out.str()]+=steps;
    } catch(...) {}
  }
'''+s[i:]
cpu.write_text(s)
x=d/'x86_memory_law.inc'
a=x.read_text()
marker='  const auto projected = (rounds - 1) * count;'
assert a.count(marker)==1
x.write_text(a.replace(marker,marker+'\n  if(ordered) shape_sample(plan,count,projected,composed.memory_family_mask);'))
import subprocess as sp
mx='deps/mundo-X'
git=lambda *args: sp.check_output(['git','-C',mx,*args],text=True).strip()
old=git('rev-parse','HEAD')
git('add','pc-android/native/x86_cpu.hpp','pc-android/native/x86_memory_law.inc')
git('-c','user.name=Codex','-c','user.email=codex@users.noreply.github.com','commit','-qm','Record anonymized samples of ordered laws for test')
lock=Path('config/dependencies.lock.json')
assert lock.read_text().count(old)==1
lock.write_text(lock.read_text().replace(old,git('rev-parse','HEAD')))
