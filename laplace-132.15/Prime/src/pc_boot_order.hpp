#pragma once
#include "qssd_uefi_variables.hpp"
#include <set>

namespace reverse_windows {
// Read the disk targets the guest registered, including nonstandard loader
// names. Never guess executables by recursively scanning an EFI directory.
struct PcBootTarget {
    using Vars = QssdUefiVariables;
    using Bytes = std::vector<std::uint8_t>;
    std::optional<Vars::Guid> partition;
    std::u16string path;
    static unsigned word(const Bytes& data, std::size_t off) {
        return unsigned(data[off]) | (unsigned(data[off+1])<<8);
    }
    static std::optional<PcBootTarget> parse(const Bytes& b) {
        // EFI_LOAD_OPTION: active flag, device path list size, UTF16 description.
        if (b.size()<12 || !(b[0]&1) || (b[1]&31)) return {};
        std::size_t pos=6;
        while (pos+2<=b.size() && word(b,pos)) pos+=2;
        pos+=2;
        const auto end=pos+word(b,4);
        if (end>b.size()) return {};
        PcBootTarget target;
        while (pos+4<=end) {
            const auto len=word(b,pos+2);
            if (len<4 || pos+len>end) return {};
            if (b[pos]==127) {
                if (b[pos+1]!=255 || len!=4 || pos+len!=end || target.path.size()<5 ||
                    target.path[0]!=u'\\') return {};
                for (char16_t c : target.path) if (c<32 || c==u':' || c==u'/') return {};
                if (target.path.find(u"\\..\\")!=std::u16string::npos) return {};
                return target;
            }
            if (b[pos]==4 && b[pos+1]==1) {
                if (len!=42 || b[pos+40]!=2 || b[pos+41]!=2 || target.partition) return {};
                target.partition.emplace();
                std::copy_n(b.begin()+pos+24,16,target.partition->begin());
            } else if (b[pos]==4 && b[pos+1]==4) {
                if (len<6 || len%2 || word(b,pos+len-2)) return {};
                for (auto p=pos+4;p+2<pos+len;p+=2) {
                    // EFI_FILEPATH + UTF-16 NUL + END must fit before Block I/O at +256.
                    if (target.path.size()>=123) return {};
                    target.path.push_back(char16_t(word(b,p)));
                }
            } else if (b[pos]==4 || (b[pos]==3 && (b[pos+1]==5 || b[pos+1]==15))) {
                return {}; // Other media, USB and CD paths do not refer to the fixed NVMe.
            }
            pos+=len;
        }
        return {};
    }
    static std::vector<PcBootTarget> order(Vars& vars) {
        vars.restore_once();
        auto get=[&](const std::u16string& key) {
            Vars::Value value{};
            return vars.read({Vars::global_guid,key},false,value)==Vars::success
                ? std::move(value.data) : Bytes{};
        };
        auto order=get(u"BootOrder"), next=get(u"BootNext");
        if (next.size()==2 && vars.set({Vars::global_guid,u"BootNext"},0,{},false)==Vars::success)
            order.insert(order.begin(),next.begin(),next.end());
        std::vector<PcBootTarget> targets;
        std::set<unsigned> seen;
        for (std::size_t i=0;i+2<=order.size() && seen.size()<256;i+=2) {
            auto id=word(order,i);
            if (!seen.insert(id).second) continue;
            std::u16string name=u"Boot";
            for (int shift=12;shift>=0;shift-=4) name.push_back(u"0123456789ABCDEF"[(id>>shift)&15]);
            if (auto t=parse(get(name))) targets.push_back(std::move(*t));
        }
        return targets;
    }
};
}
