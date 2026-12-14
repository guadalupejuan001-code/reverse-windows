#pragma once
#include "qssd_file_tree.hpp"
#include <memory>
#include <mutex>

namespace reverse_windows {

// Index the normal, non-solid 32 KiB LZX resources Windows actually reads.
// The index only selects candidates. Authorization requires comparing the
// entire compressed block with a new read from the same immutable medium.
class LaplaceWimMedia {
  using U = std::uint64_t;
  using Byte = std::uint8_t;
  static constexpr unsigned chunk = 32768, max_blocks = 131072;
  struct Resource {
    U offset;
    unsigned stored, original, first, count;
    bool mapped = false;
  };
  struct Block {
    unsigned start = 0, size = 0, output = 0, next = 0;
    U position = 0;
  };
  std::vector<Resource> resources_;
  std::vector<Block> blocks_;
  std::array<unsigned,65536> heads_{};
  QssdFileTree::Reader read_;
  std::mutex mutex_;
  static U get(const Byte* p,unsigned n) noexcept {
    U v=0;
    for(unsigned i=0;i<n;++i) v|=U(p[i])<<(i*8);
    return v;
  }
  static unsigned bucket(const Byte* src, unsigned n) noexcept {
    U x=get(src,8)^get(src+8,8)^n;
    x^=x>>31;
    return unsigned((x*0x9e3779b97f4a7c15ULL)>>48);
  }
  // At most one prefix is in flight. Never invent bytes across a hole.
  // A missed or out-of-order piece costs only an acceleration opportunity.
  struct Prefix {
    U at=0;
    unsigned index=0, filled=0;
    std::array<Byte,16> bytes{};
  } pending_;
  void publish(unsigned index,U at,const Byte* prefix) noexcept {
    auto& block=blocks_[index];
    if(block.position)return;
    const auto h=bucket(prefix,block.size);
    block.position=at;
    block.next=heads_[h];
    heads_[h]=index+1;
    ++indexed_;
  }
  void finish_prefix(U at,const Byte* data,unsigned size) noexcept {
    if(!pending_.filled)return;
    if(at!=pending_.at+pending_.filled) {
      pending_.filled=0;
      return;
    }
    const auto n=std::min(size,16U-pending_.filled);
    std::memcpy(pending_.bytes.data()+pending_.filled,data,n);
    pending_.filled+=n;
    if(pending_.filled==16) {
      publish(pending_.index,pending_.at,pending_.bytes.data());
      pending_.filled=0;
    }
  }
  void observe(Resource& r,U at,const Byte* data,unsigned size) noexcept {
    const unsigned table=(r.count-1)*4;
    if(!r.mapped) {
      if(at!=r.offset || size<table)return;
      unsigned start=0;
      for(unsigned j=0;j<r.count;++j) {
        unsigned end=j+1==r.count?r.stored-table:unsigned(get(data+4*j,4));
        unsigned length=std::min(chunk,r.original-j*chunk);
        if(end<=start || end-start>length || end>r.stored-table)return;
        blocks_[r.first+j]={table+start,end-start,length,0,0};
        start=end;
      }
      r.mapped=true;
    }
    finish_prefix(at,data,size);
    auto limit=blocks_.begin()+r.first+r.count;
    auto it=std::lower_bound(blocks_.begin()+r.first,limit,at-r.offset,
        [](const Block& b,U off){return b.start<off;});
    for(;it!=limit && r.offset+it->start<at+size;++it) {
      if(it->position || it->size<16 || it->size>=it->output)continue;
      const auto pos=r.offset+it->start;
      const auto index=unsigned(it-blocks_.begin());
      const auto prefix=data+(pos-at);
      if(at+size-pos>=16) {
        publish(index,pos,prefix);
      } else {
        pending_.at=pos;
        pending_.index=index;
        pending_.filled=unsigned(at+size-pos);
        std::memcpy(pending_.bytes.data(),prefix,pending_.filled);
      }
    }
  }
  unsigned indexed_=0;
public:
  bool open(const QssdFileTree& files,QssdFileTree::Reader direct) {
    const auto slot=files.find(u"/sources/boot.wim");
    if(!slot || !direct || read_)return false;
    const auto bytes=files.entries()[*slot].bytes;
    if(bytes<208 || bytes>UINT32_MAX)return false;
    const auto base=files.source_offset(*slot,0,bytes);
    if(!base || *base>UINT64_MAX-bytes)return false;
    std::array<Byte,208> header{};
    auto h=header.data();
    if(!direct(*base,h,208) || std::memcmp(h,"MSWIM\0\0\0",8) ||
       get(h+8,4)!=208 || (get(h+16,4)&0xe0000)!=0x40000 || get(h+20,4)!=chunk ||
       get(h+40,2)!=1 || get(h+42,2)!=1)return false;
    U n=get(h+48,7),pos=get(h+56,8);
    if(!n || n%50 || n>50ULL*65536 || h[55]&4 || get(h+64,8)!=n ||
       pos<208 || pos>bytes || n>bytes-pos)return false;
    std::vector<Byte> table(n);
    if(!direct(*base+pos,table.data(),n))return false;
    std::vector<Resource> list;
    unsigned count=0;
    for(std::size_t i=0;i<n;i+=50) {
      const auto row=table.data()+i;
      if((row[7]&21)!=4)continue; // skip uncompressed, free or solid entries
      U stored=get(row,7),offset=get(row+8,8),full=get(row+16,8);
      if(!stored || !full || full>UINT32_MAX || offset<208 || offset>=bytes ||
         stored>bytes-offset || get(row+24,2)!=1)return false;
      const unsigned blocks=unsigned((full+chunk-1)/chunk);
      if(blocks>max_blocks-count || stored<=(blocks-1)*4)return false;
      list.push_back({*base+offset,unsigned(stored),unsigned(full),count,blocks});
      count+=blocks;
    }
    if(!count)return false;
    std::sort(list.begin(),list.end(),[](auto& a,auto& b){return a.offset<b.offset;});
    for(std::size_t i=1;i<list.size();++i)
      if(list[i-1].offset+list[i-1].stored>list[i].offset)return false;
    blocks_.resize(count);
    resources_=std::move(list);
    read_=std::move(direct);
    return true;
  }
  // Called only after a successful read. Missing tables and noncontiguous prefixes
  // simply leave the affected block to the guest.
  void observe(U offset,const Byte* bytes,std::size_t n) {
    if(!bytes || !n || n>UINT64_MAX-offset || resources_.empty() ||
       offset+n<=resources_.front().offset ||
       offset>=resources_.back().offset+resources_.back().stored)return;
    std::lock_guard<std::mutex> guard(mutex_);
    auto it=std::lower_bound(resources_.begin(),resources_.end(),offset,
        [](const Resource& r,U off){return r.offset+r.stored<=off;});
    for(;it!=resources_.end() && it->offset<offset+n;++it) {
      U at=std::max(offset,it->offset);
      observe(*it,at,bytes+(at-offset),unsigned(std::min(offset+n,it->offset+it->stored)-at));
    }
  }
  bool contains(const Byte* input,unsigned n,unsigned output) {
    if(!input || n<16 || n>=output || output>chunk || !read_)return false;
    std::array<Byte,chunk> original;
    std::lock_guard<std::mutex> guard(mutex_);
    unsigned attempts=0;
    for(unsigned link=heads_[bucket(input,n)];link && attempts++<16;) {
      const auto& b=blocks_[link-1];
      if(b.size==n && b.output==output) {
        if(read_(b.position,original.data(),n) && !std::memcmp(input,original.data(),n))return true;
      }
      link=b.next;
    }
    return false;
  }
  unsigned indexed() {
    std::lock_guard<std::mutex> guard(mutex_);
    return indexed_;
  }
};
} // namespace reverse_windows
