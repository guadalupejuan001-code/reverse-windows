// Session-local BCD editor for the EFI Windows Setup loader. The caller owns
// a private copy. Only simple REGF leaf indexes and inline booleans are edited.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace reverse_windows {
class KdWinpeBcd {
    using Bytes = std::vector<std::uint8_t>;
    using Pos = std::size_t;
    static constexpr std::uint32_t nil = UINT32_MAX;
    Bytes& b;
    std::map<std::uint32_t,int> cells;
    static void need(bool ok) {
        if (!ok) throw std::invalid_argument("El BCD EFI de WinPE no admite la configuración automática de COM1.");
    }
    std::uint32_t get(Pos p,unsigned n=4) const {
        need(n<=4 && p<=b.size() && n<=b.size()-p);
        std::uint32_t v=0;
        for (unsigned i=0;i<n;++i) v|=std::uint32_t(b[p+i])<<(8*i);
        return v;
    }
    void put(Pos p,std::uint32_t v,unsigned n=4) {
        need(n<=4 && p<=b.size() && n<=b.size()-p);
        for(unsigned i=0;i<n;++i) b[p+i]=std::uint8_t(v>>(i*8));
    }
    Pos cell(std::uint32_t r,unsigned n,const char* signature=nullptr) const {
        const auto i=cells.find(r);
        need(i!=cells.end() && i->second<0 && unsigned(-i->second)>=4+n);
        const Pos p=4100+r;
        if(signature) need(n>=2 && std::memcmp(&b[p],signature,2)==0);
        return p;
    }
    std::uint32_t allocate(unsigned payload) {
        const int size=int((payload+4+7)&~7U);
        for (auto& [r,span]:cells) {
            if(span<size) continue;
            if(span>size) {
                put(4096+r+size,span-size);
                cells.emplace(r+size,span-size);
            }
            put(4096+r,std::uint32_t(-size));
            span=-size;
            std::fill_n(b.begin()+4100+r,size-4,0);
            return r;
        }
        throw std::invalid_argument("El BCD EFI no tiene espacio libre para activar KD.");
    }
    std::string name(std::uint32_t r) const {
        const Pos p=cell(r,76,"nk");
        const auto n=get(p+72,2);
        cell(r,76+n);
        need((get(p+2,2)&32)!=0 && n<=255);
        std::string s(b.begin()+p+76,b.begin()+p+76+n);
        for(char& c:s) if (c>='A'&&c<='Z') c=char(c+32);
        return s;
    }
    std::vector<std::uint32_t> children(std::uint32_t r) const {
        const Pos p=cell(r,76,"nk");
        const auto count=get(p+20);
        if(!count) return {};
        need(count<=4096);
        const Pos list=cell(get(p+28),4+8*count);
        need((std::memcmp(&b[list],"lf",2)==0 || std::memcmp(&b[list],"lh",2)==0) &&
             get(list+2,2)==count);
        std::vector<std::uint32_t> result;
        for(unsigned i=0;i<count;++i) {
            const auto sub=get(list+4+8*i);
            need(get(cell(sub,76,"nk")+16)==r);
            result.push_back(sub);
        }
        return result;
    }
    std::uint32_t child(std::uint32_t r,const std::string& s) const {
        for(auto c:children(r)) if(name(c)==s) return c;
        return nil;
    }
    struct Value { Pos data; std::uint32_t size,type; };
    Value element(std::uint32_t r) const {
        const Pos key=cell(r,76,"nk");
        need(get(key+36)==1);
        const auto vr=get(cell(get(key+40),4));
        const Pos vk=cell(vr,27,"vk");
        need(get(vk+2,2)==7 && (get(vk+16,2)&1) && !std::memcmp(&b[vk+20],"Element",7));
        const auto raw=get(vk+4),size=raw&0x7fffffff;
        if(raw!=size) need(size<=4);
        return {raw!=size?vk+8:cell(get(vk+8),size),size,get(vk+12)};
    }
    std::string string_at(Pos pos,unsigned size) const {
        need(size>=2 && size<=512 && size%2==0 && !get(pos+size-2,2));
        std::string s;
        for(unsigned i=0;i<size-2;i+=2) {
            const auto w=get(pos+i,2); need(w>0 && w<128);
            s.push_back(char(w>='A' && w<='Z'?w+32:w));
        }
        return s;
    }
    std::string text(Value v) const {
        need(v.type==1);
        return string_at(v.data,v.size);
    }
    std::uint32_t inherited(std::uint32_t objects,std::uint32_t owner,const char* key,unsigned depth=0) const {
        need(depth<8);
        const auto match=child(owner,key);
        if(match!=nil) return owner;
        const auto parents=child(owner,"14000006");
        if(parents==nil) return nil;
        const auto v=element(parents);
        need(v.type==7 && v.size>=4 && v.size<=1024 && v.size%2==0 && !get(v.data+v.size-2,2));
        for(unsigned i=0;i+2<v.size;) {
            const unsigned begin=i;
            while(i+2<v.size && get(v.data+i,2)) i+=2;
            need(i-begin==76);
            const auto guid=string_at(v.data+begin,78);
            const auto elements=child(child(objects,guid),"elements");
            const auto result=inherited(objects,elements,key,depth+1);
            if(result!=nil) return result;
            i+=2;
        }
        return nil;
    }
    unsigned number(std::uint32_t parent,const char* key) const {
        const auto v=element(child(parent,key)); need(v.type==3 && v.size>0 && v.size<=8);
        if(v.size>4) need(!get(v.data+4,v.size-4));
        return get(v.data,std::min(v.size,4U));
    }
    static std::uint32_t hash(const std::string& s,bool fastleaf) {
        std::uint32_t h=0;
        for(unsigned i=0;i<s.size();++i) {
            const unsigned c=s[i]>='a'&&s[i]<='z'?s[i]-32:s[i];
            if(fastleaf) { if(i<4) h|=c<<(8*i); }
            else h=37*h+c;
        }
        return h;
    }
    void enable(std::uint32_t parent,std::uint32_t prototype,const std::string& s) {
        const auto found=child(parent,s);
        if(found!=nil) {
            const auto v=element(found);
            need(v.type==3 && v.size==1); b[v.data]=1; return;
        }
        const Pos proto=cell(prototype,84,"nk");
        const auto value=element(prototype);
        need(value.type==3 && value.size==1 && b[value.data]==1 && get(proto+20)==0 &&
             get(proto+24)==0 && get(proto+48)==nil && get(proto+72,2)==8 && get(proto+74,2)==0);
        const Pos oldvk=cell(get(cell(get(proto+40),4)),27,"vk");
        need(get(oldvk+4)==0x80000001);
        const auto newkey=allocate(84),newlist=allocate(4),newval=allocate(27);
        const auto nk=cell(newkey,84),list=cell(newlist,4),vk=cell(newval,27);
        std::copy_n(b.begin()+proto,84,b.begin()+nk);
        std::copy_n(b.begin()+oldvk,27,b.begin()+vk);
        std::copy(s.begin(),s.end(),b.begin()+nk+76);
        put(nk+40,newlist); put(list,newval);
        const Pos security=cell(get(nk+44),16,"sk");
        const auto refs=get(security+12); need(refs!=nil); put(security+12,refs+1);
        const Pos p=cell(parent,76,"nk");
        auto kids=children(parent);
        const auto oldindex=get(p+28);
        const Pos old=cell(oldindex,4);
        kids.push_back(newkey);
        std::sort(kids.begin(),kids.end(),[this](auto a,auto z){return name(a)<name(z);});
        const auto fresh=allocate(4+8*kids.size());
        const auto index=cell(fresh,4+8*kids.size());
        b[index]=b[old];b[index+1]=b[old+1];
        put(index+2,kids.size(),2);
        for(unsigned i=0;i<kids.size();++i) {
            put(index+4+8*i,kids[i]); put(index+8+8*i,hash(name(kids[i]),b[index+1]=='f'));
        }
        put(p+20,kids.size()); put(p+28,fresh);
        auto& retired=cells.at(oldindex); retired=-retired; put(4096+oldindex,retired);
    }
    std::uint32_t checksum() const {
        std::uint32_t sum=0;
        for(Pos i=0;i<508;i+=4) sum^=get(i);
        return sum==nil?nil-1:sum?sum:1;
    }
    explicit KdWinpeBcd(Bytes& bytes):b(bytes) {
        need(b.size()>=8192 && b.size()<=(2U<<20) && !std::memcmp(b.data(),"regf",4) &&
             get(4)==get(8) && get(0x28)==b.size()-4096 && get(508)==checksum());
        for(Pos base=4096;base<b.size();) {
            need(base+32<=b.size() && !std::memcmp(&b[base],"hbin",4) && get(base+4)==base-4096);
            const auto size=get(base+8);
            need(size && size%4096==0 && size<=b.size()-base);
            for(Pos p=base+32;p<base+size;) {
                const auto encoded=get(p);
                const auto span=encoded<0x80000000U?encoded:0U-encoded;
                need(span>=8 && span%8==0 && span<=base+size-p);
                cells.emplace(p-4096,encoded<0x80000000U?int(span):-int(span));
                p+=span;
            }
            base+=size;
        }
    }
public:
    static void configure(Bytes& bytes) {
        KdWinpeBcd h(bytes);
        const auto objects=h.child(h.get(0x24),"objects");
        const auto boot=h.child(h.child(objects,"{9dea862c-5cdd-4e70-acc1-f32b344d4795}"),"elements");
        const auto target=h.text(h.element(h.child(boot,"23000003")));
        need(target.size()==38 && target.front()=='{' && target.back()=='}');
        const auto loader=h.child(h.child(objects,target),"elements");
        need(h.text(h.element(h.child(loader,"12000002")))=="\\windows\\system32\\boot\\winload.efi");
        need(h.number(loader,"26000022")==1); // WinPE mode.
        const auto serial=h.child(h.child(objects,"{4636856e-540f-4170-a130-a84776f4c654}"),"elements");
        for(const auto& [key,expected]:std::initializer_list<std::pair<const char*,unsigned>>{
                {"15000011",0},{"15000013",1},{"15000014",115200}}) {
            const auto provider=h.inherited(objects,loader,key);
            need(provider!=nil && h.number(provider,key)==expected);
        }
        need(serial!=nil); // Standard {dbgsettings} exists on this EFI media.
        // The loader retains its effective serial settings. Only its own boot
        // debugger and kernel debugger flags are enabled.
        const auto prototype=h.child(loader,"26000022");
        h.enable(loader,prototype,"16000010");
        h.enable(loader,prototype,"260000a0");
        const auto next=h.get(4)+1; h.put(4,next); h.put(8,next); h.put(508,h.checksum());
    }
};
} // namespace reverse_windows
