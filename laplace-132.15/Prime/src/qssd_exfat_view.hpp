#pragma once

#include "qssd_iso_files.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace reverse_windows {

// exFAT directory and allocation metadata are generated locally. File data
// stays in the original ISO and is read through its indexed extents.
class QssdExfatView final {
 public:
    static constexpr std::uint64_t sector_bytes = 512;

    QssdExfatView(const QssdIsoFiles& files, std::uint64_t partition_lba)
        : files_(files), nodes_(files.entries().size()) {
        if (nodes_.empty()) throw std::invalid_argument("El medio exFAT necesita un árbol de archivos.");
        const auto& files_list = files_.entries();
        std::uint64_t planned = 0;
        for (std::size_t index = 0; index < nodes_.size(); ++index) {
            const auto& file = files_list[index];
            auto& node = nodes_[index];
            if (file.directory) {
                const auto entries = (index ? 1U : 4U) + directory_records(file);
                node.bytes = clusters(entries * 32) * cluster_bytes;
            } else node.bytes = file.bytes;
            planned += clusters(node.bytes);
        }
        if (planned > 0xffffffe0ULL) throw std::runtime_error("El medio exFAT excede los clústeres representables.");
        // The bitmap includes itself and the spare clusters at the end.
        auto bitmap_clusters = std::uint64_t(1);
        for (;;) {
            const auto required = clusters((planned + bitmap_clusters + upcase_clusters + spare_clusters + 7) / 8);
            if (required == bitmap_clusters) break;
            bitmap_clusters = required;
        }
        auto next = std::uint64_t(2);
        bitmap_ = {next,bitmap_clusters,(planned + bitmap_clusters + upcase_clusters + spare_clusters + 7) / 8};
        next += bitmap_.clusters;
        upcase_ = {next,upcase_clusters,0};
        build_upcase();
        next += upcase_.clusters;
        for (auto& node : nodes_) {
            node.clusters = clusters(node.bytes);
            node.first = node.clusters ? next : 0;
            next += node.clusters;
        }
        allocated_ = next - 2;
        total_clusters_ = allocated_ + spare_clusters;
        if (total_clusters_ > 0xfffffff5ULL) throw std::runtime_error("Tamaño del medio exFAT inválido.");
        fat_sectors_ = ((total_clusters_ + 2) * 4 + sector_bytes - 1) / sector_bytes;
        heap_lba_ = ((fat_lba + fat_sectors_ + cluster_sectors - 1) / cluster_sectors) * cluster_sectors;
        build_boot(partition_lba);
        directories_.resize(nodes_.size());
        regions_.reserve(nodes_.size() + 2);
        regions_.push_back({bitmap_.first,bitmap_.clusters,Kind::Bitmap,0});
        regions_.push_back({upcase_.first,upcase_.clusters,Kind::Upcase,0});
        for (std::size_t index = 0; index < nodes_.size(); ++index) {
            const auto& node = nodes_[index];
            const auto dir = files_list[index].directory;
            if (dir) build_directory(index);
            if (node.clusters) regions_.push_back({node.first,node.clusters,dir ? Kind::Directory : Kind::File,index});
        }
    }

    std::uint64_t sectors() const noexcept { return heap_lba_ + total_clusters_ * cluster_sectors; }
    std::uint64_t bytes() const noexcept { return sectors() * sector_bytes; }
    std::uint64_t data_offset(QssdIsoFiles::Index file) const {
        const auto first = nodes_.at(file).first;
        if (!first) throw std::invalid_argument("El archivo exFAT está vacío.");
        return heap_lba_ * sector_bytes + (first - 2) * cluster_bytes;
    }

    std::optional<std::uint64_t> source_offset(std::uint64_t offset,std::size_t bytes) const {
        const auto heap = heap_lba_ * sector_bytes;
        if (!bytes || offset < heap || offset >= this->bytes() || bytes > this->bytes() - offset)
            return std::nullopt;
        const auto& region = heap_region(offset - heap);
        if (region.kind != Kind::File) return std::nullopt;
        return files_.source_offset(region.index,offset - heap - (region.first - 2) * cluster_bytes,bytes);
    }

    bool read_bytes(std::uint64_t offset, std::uint8_t* out, std::size_t count) const {
        if (offset > bytes() || count > bytes() - offset || (count && !out)) return false;
        const auto fat = fat_lba * sector_bytes, end_fat = fat + fat_sectors_ * sector_bytes;
        const auto heap = heap_lba_ * sector_bytes;
        while (count) {
            auto step = count;
            if (offset < boot_.size()) {
                step = std::min<std::uint64_t>(step,boot_.size() - offset);
                std::memcpy(out,boot_.data() + offset,step);
            } else if (offset < fat) {
                step = std::min<std::uint64_t>(step,fat - offset);
                std::memset(out,0,step);
            } else if (offset < end_fat) {
                step = std::min<std::uint64_t>(step,end_fat - offset);
                read_fat(offset - fat,out,step);
            } else if (offset < heap) {
                step = std::min<std::uint64_t>(step,heap - offset);
                std::memset(out,0,step);
            } else {
                if (!read_heap(offset - heap,out,step)) return false;
            }
            offset += step;
            out += step;
            count -= step;
        }
        return true;
    }

 private:
    static constexpr std::uint64_t cluster_sectors = 64, cluster_bytes = cluster_sectors * sector_bytes;
    static constexpr std::uint64_t fat_lba = 128, upcase_clusters = 1, spare_clusters = 16;
    enum class Kind { Bitmap, Upcase, Directory, File };
    struct Allocation { std::uint64_t first = 0, clusters = 0, bytes = 0; };
    struct Region { std::uint64_t first, clusters; Kind kind; QssdIsoFiles::Index index; };

    const QssdIsoFiles& files_;
    std::vector<Allocation> nodes_;
    std::vector<Region> regions_;
    std::vector<std::vector<std::uint8_t>> directories_;
    std::array<std::uint8_t,24 * sector_bytes> boot_{};
    std::vector<std::uint8_t> upcase_data_;
    Allocation bitmap_, upcase_;
    std::uint64_t allocated_ = 0, total_clusters_ = 0, fat_sectors_ = 0, heap_lba_ = 0;

    static std::uint64_t clusters(std::uint64_t bytes) { return (bytes + cluster_bytes - 1) / cluster_bytes; }
    static void put(std::uint8_t* out, std::uint64_t value, unsigned bytes) {
        for (unsigned i = 0; i < bytes; ++i) out[i] = std::uint8_t(value >> (i * 8));
    }
    static std::uint32_t rotate_checksum(std::uint32_t value, std::uint8_t byte) {
        return ((value >> 1) | (value << 31)) + byte;
    }
    static std::uint16_t rotate16(std::uint16_t value, std::uint8_t byte) {
        return std::uint16_t(((value >> 1) | (std::uint32_t(value) << 15)) + byte);
    }
    static unsigned name_entries(std::u16string_view name) { return (name.size() + 14) / 15; }
    unsigned directory_records(const QssdIsoFiles::File& directory) const {
        unsigned count = 0;
        for (auto child : directory.children) count += 2 + name_entries(files_.entries()[child].name);
        return count;
    }
    void build_upcase() {
        auto word = [&](unsigned value) {
            upcase_data_.push_back(std::uint8_t(value));
            upcase_data_.push_back(std::uint8_t(value >> 8));
        };
        word(0xffff); word(u'a');
        for (unsigned c = u'a'; c <= u'z'; ++c) word(QssdIsoFiles::uppercase(char16_t(c)));
        word(0xffff); word(65536 - (u'z' + 1));
        upcase_.bytes = upcase_data_.size();
    }
    void build_boot(std::uint64_t partition) {
        auto* p = boot_.data();
        p[0] = 0xeb; p[1] = 0x76; p[2] = 0x90;
        std::memcpy(p + 3,"EXFAT   ",8);
        put(p + 64,partition,8); put(p + 72,sectors(),8);
        put(p + 80,fat_lba,4); put(p + 84,fat_sectors_,4);
        put(p + 88,heap_lba_,4); put(p + 92,total_clusters_,4);
        put(p + 96,nodes_.front().first,4); put(p + 100,0x51535344,4);
        put(p + 104,0x0100,2); p[108] = 9; p[109] = 6; p[110] = 1; p[111] = 0x80;
        p[112] = std::uint8_t(100 * allocated_ / total_clusters_);
        // exFAT §3.1.19 requires HLT bytes when no legacy boot code is supplied.
        std::fill(p + 120,p + 510,0xf4);
        put(p + 510,0xaa55,2);
        for (unsigned i = 1; i <= 8; ++i) put(p + i * sector_bytes + 508,0xaa550000,4);
        std::uint32_t checksum = 0;
        for (std::size_t i = 0; i < 11 * sector_bytes; ++i)
            if (i != 106 && i != 107 && i != 112) checksum = rotate_checksum(checksum,p[i]);
        for (unsigned i = 0; i < sector_bytes; i += 4) put(p + 11 * sector_bytes + i,checksum,4);
        std::memcpy(p + 12 * sector_bytes,p,12 * sector_bytes);
    }
    void build_directory(QssdIsoFiles::Index index) {
        auto& data = directories_[index];
        data.resize(((index ? 1U : 4U) + directory_records(files_.entries()[index])) * 32);
        auto* p = data.data();
        if (index == 0) {
            constexpr char16_t label[] = u"REVERSE ISO";
            p[0] = 0x83; p[1] = 11;
            for (unsigned i = 0; i < 11; ++i) put(p + 2 + i * 2,label[i],2);
            p += 32;
            p[0] = 0x81; put(p + 20,bitmap_.first,4); put(p + 24,bitmap_.bytes,8);
            p += 32;
            std::uint32_t checksum = 0;
            for (const auto byte : upcase_data_) checksum = rotate_checksum(checksum,byte);
            p[0] = 0x82; put(p + 4,checksum,4); put(p + 20,upcase_.first,4); put(p + 24,upcase_.bytes,8);
            p += 32;
        }
        for (auto child : files_.entries()[index].children) {
            const auto& file = files_.entries()[child];
            const auto& node = nodes_[child];
            const auto names = name_entries(file.name);
            p[0] = 0x85; p[1] = std::uint8_t(names + 1);
            put(p + 4,file.directory ? 0x11 : 0x21,2);
            for (unsigned time : {8U,12U,16U}) put(p + time,0x00210000,4);
            auto* stream = p + 32;
            stream[0] = 0xc0;
            stream[1] = node.first ? 3 : 1;
            stream[3] = std::uint8_t(file.name.size());
            std::uint16_t name_hash = 0;
            for (const auto c : file.name) {
                const auto upper = QssdIsoFiles::uppercase(c);
                name_hash = rotate16(rotate16(name_hash,std::uint8_t(upper)),std::uint8_t(upper >> 8));
            }
            put(stream + 4,name_hash,2); put(stream + 8,node.bytes,8);
            put(stream + 20,node.first,4); put(stream + 24,node.bytes,8);
            for (unsigned n = 0; n < names; ++n) {
                auto* name = stream + (n + 1) * 32;
                name[0] = 0xc1;
                const auto length = std::min<std::size_t>(15,file.name.size() - n * 15);
                for (unsigned i = 0; i < length; ++i) put(name + 2 + i * 2,file.name[n * 15 + i],2);
            }
            const auto record_bytes = (names + 2) * 32;
            std::uint16_t checksum = 0;
            for (unsigned i = 0; i < record_bytes; ++i)
                if (i != 2 && i != 3) checksum = rotate16(checksum,p[i]);
            put(p + 2,checksum,2);
            p += record_bytes;
        }
    }
    std::uint32_t fat_entry(std::uint64_t cluster) const {
        if (!cluster) return 0xfffffff8;
        if (cluster == 1) return UINT32_MAX;
        for (const auto* allocation : {&bitmap_,&upcase_,&nodes_.front()})
            if (cluster >= allocation->first && cluster - allocation->first < allocation->clusters)
                return cluster + 1 == allocation->first + allocation->clusters ? UINT32_MAX : cluster + 1;
        return 0;
    }
    void read_fat(std::uint64_t offset, std::uint8_t* out, std::size_t count) const {
        for (std::size_t pos = 0; pos < count;) {
            std::array<std::uint8_t,4> word{};
            put(word.data(),fat_entry(offset / 4),4);
            const auto begin = offset % 4;
            const auto n = std::min<std::size_t>(4 - begin,count - pos);
            std::memcpy(out + pos,word.data() + begin,n);
            pos += n;
            offset += n;
        }
    }
    const Region& heap_region(std::uint64_t offset) const {
        const auto cluster = offset / cluster_bytes + 2;
        const auto next = std::upper_bound(regions_.begin(),regions_.end(),cluster,
            [](auto id, const Region& region) { return id < region.first; });
        return *(next - 1); // The bitmap starts at cluster 2.
    }
    bool read_heap(std::uint64_t offset, std::uint8_t* out, std::size_t& count) const {
        const auto& region = heap_region(offset);
        const auto relative = offset - (region.first - 2) * cluster_bytes;
        const auto allocation = region.clusters * cluster_bytes;
        if (relative >= allocation) {
            std::memset(out,0,count);
            return true;
        }
        count = std::min<std::uint64_t>(count,allocation - relative);
        if (region.kind == Kind::Bitmap) {
            const auto used_bytes = (allocated_ + 7) / 8;
            const auto available = relative < used_bytes ? used_bytes - relative : 0;
            const auto used = std::min<std::uint64_t>(count,available);
            std::memset(out,0xff,used);
            if (used && used == available && (allocated_ & 7)) out[used - 1] = (1U << (allocated_ & 7)) - 1;
            std::memset(out + used,0,count - used);
            return true;
        }
        const auto size = region.kind == Kind::Upcase ? upcase_.bytes :
                          region.kind == Kind::Directory ? directories_[region.index].size() : nodes_[region.index].bytes;
        const auto copied = std::min<std::uint64_t>(count,relative < size ? size - relative : 0);
        if (copied) {
            if (region.kind == Kind::File) {
                if (!files_.read(region.index,relative,out,copied)) return false;
            } else {
                const auto& data = region.kind == Kind::Upcase ? upcase_data_ : directories_[region.index];
                std::memcpy(out,data.data() + relative,copied);
            }
        }
        std::memset(out + copied,0,count - copied);
        return true;
    }
};

} // namespace reverse_windows
