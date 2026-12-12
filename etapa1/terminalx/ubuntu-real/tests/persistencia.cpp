// Test fixture only. Reopen the QSSD read-only after the VM process exits,
// replay its committed epochs and locate the ext4 upper-layer marker. This
// reader rejects unsupported layouts instead of inferring a successful save.
#include "qssd_disk.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

using Disk = reverse_windows::QssdDisk;
using Block = std::array<std::uint8_t,4096>;
using Inode = std::array<std::uint8_t,256>;

void require(bool ok, const char* detail) {
  if (!ok) throw std::runtime_error(detail);
}

template<class B> std::uint64_t le(const B& bytes, std::size_t pos, unsigned n) {
  require(n <= 8 && pos <= bytes.size() && n <= bytes.size()-pos,"field bounds");
  std::uint64_t result=0;
  for(unsigned i=0;i<n;++i) result |= std::uint64_t(bytes[pos+i]) << (8*i);
  return result;
}

struct Ext4Test {
  Disk disk;
  std::uint64_t ipg, desc;
  template<class B> B read(std::uint64_t offset) {
    B b{};
    require(disk.read_bytes(offset, b.data(), b.size()), "QSSD read");
    return b;
  }
  explicit Ext4Test(const char* path):disk(path, Disk::Access::ReadOnly) {
    const auto sb=read<Block>(1024);
    require(le(sb,56,2)==0xef53 && le(sb,24,4)==2 && le(sb,88,2)==256, "ext4 4K/256");
    ipg=le(sb,40,4);
    desc=le(sb,254,2);
    require(ipg && desc==64 && disk.bytes()==2000000000000ULL,"group layout");
  }
  Inode inode(std::uint64_t ino) {
    require(ino>0 && ino<=0xffffffff,"invalid inode");
    const auto g=read<std::array<std::uint8_t,64>>(4096+((ino-1)/ipg)*desc);
    const auto it=le(g,8,4)+(le(g,40,4)<<32);
    require(it && it<disk.bytes()/4096,"invalid inode table");
    return read<Inode>(it*4096+((ino-1)%ipg)*256);
  }
  Block first(const Inode& i) {
    require((le(i,32,4)&0x80000) && le(i,40,2)==0xf30a && le(i,46,2)==0 &&
            le(i,42,2)>0 && le(i,52,4)==0 && le(i,56,2)>0 && le(i,56,2)<=0x8000,
            "expected written leaf extent");
    const auto block=le(i,60,4)+(le(i,58,2)<<32);
    return read<Block>(block*4096);
  }
  std::uint64_t lookup(std::uint64_t parent, std::string_view name) {
    const auto i=inode(parent);
    require((le(i,0,2)&0xf000)==0x4000, "not a directory");
    const auto b=first(i);
    for(std::size_t pos=0;pos<b.size();) {
      const auto ino=le(b,pos,4), rec=le(b,pos+4,2), count=le(b,pos+6,1);
      require(rec>=8 && !(rec&3) && rec<=b.size()-pos && count<=rec-8, "invalid directory");
      if (ino && name==std::string_view(reinterpret_cast<const char*>(b.data()+pos+8),count)) return ino;
      pos+=rec;
    }
    throw std::runtime_error("entry not in first directory block: "+std::string(name));
  }
};

int main(int argc,char** argv) try {
  require(argc==3, "usage: persistencia PATH.rqvd EXPECTED_LINE");
  Ext4Test fs(argv[1]);
  std::uint64_t ino=2;
  for(auto name:{"upper","root","tx-prueba"}) ino=fs.lookup(ino,name);
  const auto i=fs.inode(ino);
  const std::string expected=std::string(argv[2])+"\n";
  require((le(i,0,2)&0xf000)==0x8000 && le(i,4,4)==expected.size() && !le(i,108,4), "length/type");
  const auto b=fs.first(i);
  require(expected.size()<=b.size() && !std::memcmp(b.data(),expected.data(),expected.size()), "contents");
  std::cout<<"TX_PERSISTENCE_PASS bytes="<<fs.disk.bytes()<<" inode="<<ino<<" line_bytes="<<expected.size()<<"\n";
  return 0;
} catch(const std::exception& e) {
  std::cerr << e.what() << "\n";
  return 1;
}
