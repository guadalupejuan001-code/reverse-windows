#pragma once

#include "qssd_file_tree.hpp"

namespace reverse_windows {

// EFI system partitions use FAT. Parse both short and VFAT long names so
// the installed Windows loader can be found at its standard path.
class QssdFatFiles final : public QssdFileTree {
 public:
    QssdFatFiles(std::uint64_t bytes,Reader reader)
        : QssdFileTree(bytes,std::move(reader)) {
        std::array<std::uint8_t,512> bpb{};
        require(at(0,bpb.data(),bpb.size()) && get(bpb.data() + 510,2) == 0xaa55,
                "Falta el BPB de la partición EFI.");
        sector_ = get(bpb.data() + 11,2);
        const auto cluster_sectors = bpb[13], copies = bpb[16];
        const auto reserved = get(bpb.data() + 14,2), root_entries = get(bpb.data() + 17,2);
        const auto total16 = get(bpb.data() + 19,2), size16 = get(bpb.data() + 22,2);
        const auto total = total16 ? total16 : get(bpb.data() + 32,4);
        const auto fat_size = size16 ? size16 : get(bpb.data() + 36,4);
        require((sector_ == 512 || sector_ == 1024 || sector_ == 2048 || sector_ == 4096) &&
                cluster_sectors && cluster_sectors <= 128 && !(cluster_sectors & (cluster_sectors - 1)) &&
                copies && copies <= 2 && reserved && fat_size && total && total <= bytes_ / sector_,
                "Geometría FAT EFI inválida.");
        const auto root_sector = reserved + copies * fat_size;
        const auto root_bytes = root_entries * 32;
        const auto data_sector = root_sector + (root_bytes + sector_ - 1) / sector_;
        require(data_sector < total,"Área de clústeres FAT EFI inválida.");
        cluster_bytes_ = sector_ * cluster_sectors;
        clusters_ = (total - data_sector) / cluster_sectors;
        data_ = data_sector * sector_;
        fat_ = reserved * sector_;
        fat_bytes_ = fat_size * sector_;
        fat_type_ = clusters_ < 4085 ? 12 : clusters_ < 65525 ? 16 : 32;
        require(clusters_ && clusters_ < 0x0ffffff5 && ((clusters_ + 2) * fat_type_ + 7) / 8 <= fat_bytes_,
                "Tabla FAT EFI demasiado corta.");
        if (fat_type_ == 32 && (bpb[40] & 0x80)) {
            const auto active = bpb[40] & 0x0f;
            require(active < copies,"Copia FAT EFI activa inválida.");
            fat_ += active * fat_bytes_;
        }
        const auto root = add({},0,true);
        if (fat_type_ == 32) {
            require(!root_entries,"Directorio raíz FAT32 inválido.");
            append_chain(root,get(bpb.data() + 44,4) & 0x0fffffff,0,true);
        } else {
            require(root_entries != 0,"Directorio raíz FAT EFI vacío.");
            append(root,root_sector * sector_,root_bytes);
        }
        walk(root,0);
        format_ = "fat";
    }

 private:
    struct LongName {
        std::u16string chars;
        unsigned remaining = 0;
        std::uint8_t checksum = 0;
        bool active = false;

        void add(const std::uint8_t* p) {
            const auto order = p[0] & 31;
            if (p[0] & 0x40) {
                active = order && order <= 20;
                chars.assign(active ? order * 13 : 0,u'\uffff');
                remaining = order;
                checksum = p[13];
            }
            if (!active || !order || order != remaining || p[12] || p[13] != checksum || p[26] || p[27]) {
                *this = {};
                return;
            }
            constexpr std::array<unsigned,13> fields{1,3,5,7,9,14,16,18,20,22,24,28,30};
            for (unsigned i = 0; i < fields.size(); ++i)
                chars[(order - 1) * 13 + i] = char16_t(p[fields[i]] | (unsigned(p[fields[i] + 1]) << 8));
            --remaining;
        }

        std::u16string take(const std::uint8_t* short_name) {
            auto result = std::u16string{};
            unsigned sum = 0;
            for (unsigned i = 0; i < 11; ++i) sum = (((sum & 1) << 7) + (sum >> 1) + short_name[i]) & 255;
            if (active && !remaining && sum == checksum) {
                const auto end = chars.find_first_of(std::u16string_view(u"\0\uffff",2));
                result = chars.substr(0,end);
            }
            *this = {};
            return result;
        }
    };

    unsigned fat_type_ = 0;
    std::uint64_t sector_ = 0, cluster_bytes_ = 0, clusters_ = 0, data_ = 0, fat_ = 0, fat_bytes_ = 0;
    std::uint64_t fat_cached_ = UINT64_MAX;
    std::array<std::uint8_t,4099> fat_cache_{};

    bool good_cluster(std::uint64_t value) const { return value >= 2 && value - 2 < clusters_; }
    std::uint64_t cluster_at(std::uint64_t value) const { return data_ + (value - 2) * cluster_bytes_; }
    std::uint64_t fat_next(std::uint64_t cluster) {
        const auto width = fat_type_ == 32 ? 4U : 2U;
        const auto offset = cluster * fat_type_ / 8;
        require(offset + width <= fat_bytes_,"La cadena EFI excede su tabla FAT.");
        const auto window = offset & ~4095ULL;
        if (window != fat_cached_) {
            require(at(fat_ + window,fat_cache_.data(),std::min<std::uint64_t>(fat_bytes_ - window,fat_cache_.size())),
                    "No se pudo leer la tabla FAT EFI.");
            fat_cached_ = window;
        }
        const auto raw = get(fat_cache_.data() + offset - window,width);
        if (fat_type_ == 12) return (raw >> ((cluster & 1) ? 4 : 0)) & 0xfff;
        if (fat_type_ == 16) return raw;
        return raw & 0x0fffffff;
    }
    void append_chain(Index file,std::uint64_t cluster,std::uint64_t length,bool directory) {
        const auto end = fat_type_ == 32 ? 0x0ffffff8U : fat_type_ == 16 ? 0xfff8U : 0xff8U;
        const auto limit = directory ? max_directory : length;
        if (!directory && !length) return;
        for (;;) {
            require(good_cluster(cluster) && entries_[file].bytes < limit,"Cadena de clústeres EFI inválida o cíclica.");
            append(file,cluster_at(cluster),std::min(cluster_bytes_,limit - entries_[file].bytes));
            cluster = fat_next(cluster);
            if (cluster >= end) break;
        }
        require(directory || entries_[file].bytes == length,"Archivo FAT EFI truncado.");
    }
    static std::u16string short_name(const std::uint8_t* p) {
        std::u16string name;
        for (unsigned i = 0; i < 8 && p[i] != ' '; ++i) name.push_back(i == 0 && p[i] == 5 ? 0xe5 : p[i]);
        if (p[8] != ' ') {
            name.push_back(u'.');
            for (unsigned i = 8; i < 11 && p[i] != ' '; ++i) name.push_back(p[i]);
        }
        return name;
    }
    void walk(Index index,unsigned depth) {
        const auto directory = directory_bytes(index,entries_[index].extents.front().offset,depth);
        LongName lfn;
        for (std::size_t pos = 0; pos + 32 <= directory.size(); pos += 32) {
            const auto* p = directory.data() + pos;
            if (!p[0]) break;
            if (p[0] == 0xe5) {
                lfn = {};
                continue;
            }
            if (p[11] == 15) {
                lfn.add(p);
                continue;
            }
            auto name = lfn.take(p);
            if ((p[11] & 8) || p[0] == '.') continue;
            if (name.empty()) name = short_name(p);
            const bool is_directory = (p[11] & 16) != 0;
            const auto start = (fat_type_ == 32 ? (get(p + 20,2) & 4095) << 16 : 0) | get(p + 26,2);
            const auto child = add(std::move(name),index,is_directory);
            append_chain(child,start,get(p + 28,4),is_directory);
            if (is_directory) walk(child,depth + 1);
        }
    }
};

} // namespace reverse_windows
