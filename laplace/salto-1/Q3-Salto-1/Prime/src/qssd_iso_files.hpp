#pragma once

#include "qssd_file_tree.hpp"

namespace reverse_windows {

class QssdIsoFiles final : public QssdFileTree {
 public:
    QssdIsoFiles(std::uint64_t bytes,Reader reader)
        : QssdFileTree(bytes,std::move(reader)) {
        if (!read_udf()) read_iso9660();
    }

 private:
    static constexpr auto block = 2048ULL;
    struct Partition { std::uint32_t first, blocks; };
    struct Address { std::uint32_t lba; std::uint16_t partition; };
    using Sector = std::array<std::uint8_t,block>;
    std::vector<Partition> udf_partitions_;

    static unsigned tag(const std::uint8_t* p, std::size_t count) {
        if (count < 16 || (get(p + 2,2) != 2 && get(p + 2,2) != 3)) return 0;
        unsigned sum = 0;
        for (unsigned i = 0; i < 16; ++i) if (i != 4) sum += p[i];
        const auto length = get(p + 10,2);
        if ((sum & 255) != p[4] || length > count - 16) return 0;
        unsigned crc = 0;
        for (std::size_t i = 16; i < length + 16; ++i) {
            crc ^= unsigned(p[i]) << 8;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 65535;
        }
        return crc == get(p + 8,2) ? get(p,2) : 0;
    }
    static Address long_address(const std::uint8_t* p) {
        return {static_cast<std::uint32_t>(get(p + 4,4)),static_cast<std::uint16_t>(get(p + 8,2))};
    }
    std::uint64_t udf_offset(Address address, std::uint64_t bytes) const {
        require(address.partition < udf_partitions_.size(),"Mapa de partición UDF desconocido.");
        const auto& part = udf_partitions_[address.partition];
        require(address.lba < part.blocks && bytes <= (part.blocks - address.lba) * block,
                "Extensión UDF fuera de su partición.");
        return (std::uint64_t(part.first) + address.lba) * block;
    }
    bool read_udf() {
        Sector anchor{}, lvd{};
        if (!at(256 * block,anchor.data(),anchor.size()) || tag(anchor.data(),anchor.size()) != 2)
            return false;
        const auto length = get(anchor.data() + 16,4);
        const auto first = get(anchor.data() + 20,4);
        require(length >= block && length <= 1024 * block && !(length % block),
                "Secuencia de volumen UDF inválida.");
        std::vector<std::pair<unsigned,Partition>> partitions;
        bool logical = false;
        for (std::uint64_t n = 0; n < length / block; ++n) {
            Sector descriptor{};
            require(at((first + n) * block,descriptor.data(),descriptor.size()),"Descriptor UDF fuera de la ISO.");
            const auto* p = descriptor.data();
            const auto kind = tag(p,descriptor.size());
            if (kind == 8) break;
            if (kind == 5) {
                Partition partition{static_cast<std::uint32_t>(get(p + 188,4)),
                                    static_cast<std::uint32_t>(get(p + 192,4))};
                require(partition.blocks && (std::uint64_t(partition.first) + partition.blocks) * block <= bytes_,
                        "Partición UDF fuera de la ISO.");
                partitions.emplace_back(get(p + 22,2),partition);
            } else if (kind == 6) {
                lvd = descriptor;
                logical = true;
            }
        }
        require(logical && get(lvd.data() + 212,4) == block,
                "Se requiere un volumen UDF con bloques de 2048 bytes.");
        const auto maps = get(lvd.data() + 268,4), map_bytes = get(lvd.data() + 264,4);
        require(maps && maps <= 8 && maps * 6 == map_bytes && 440 + map_bytes <= lvd.size(),
                "El instalador requiere un mapa UDF de particiones físicas.");
        for (unsigned i = 0; i < maps; ++i) {
            const auto* map = lvd.data() + 440 + i * 6;
            require(map[0] == 1 && map[1] == 6,"Mapa de partición UDF distinto del físico.");
            const auto id = get(map + 4,2);
            const auto found = std::find_if(partitions.begin(),partitions.end(),
                [id](const auto& item) { return item.first == id; });
            require(found != partitions.end(),"Falta el descriptor de partición UDF.");
            udf_partitions_.push_back(found->second);
        }
        Sector fsd{};
        const auto fsd_address = long_address(lvd.data() + 248);
        require(at(udf_offset(fsd_address,block),fsd.data(),fsd.size()) &&
                tag(fsd.data(),fsd.size()) == 256,"Falta el descriptor de archivos UDF.");
        const auto root = long_address(fsd.data() + 400);
        udf_file(add({},0,true), root, 0);
        format_ = "udf";
        return true;
    }
    void udf_extents(Index index, Address locator, const std::uint8_t* p, std::size_t amount,
                     unsigned type, std::uint64_t total, unsigned depth = 0) {
        const auto stride = type == 0 ? 8U : 16U;
        require(depth < max_depth && !(amount % stride),"Lista UDF de extensiones inválida.");
        for (std::size_t pos = 0; pos < amount && entries_[index].bytes < total; pos += stride) {
            const auto value = get(p + pos,4);
            const auto length = value & 0x3fffffff;
            if (!length) continue;
            auto address = Address{static_cast<std::uint32_t>(get(p + pos + 4,4)),locator.partition};
            if (type == 1) address = long_address(p + pos);
            if ((value >> 30) == 3) {
                Sector more{};
                require(length == block && at(udf_offset(address,block),more.data(),more.size()) &&
                        tag(more.data(),more.size()) == 258,"Continuación UDF inválida.");
                const auto ad_bytes = get(more.data() + 20,4);
                require(ad_bytes <= more.size() - 24,"Extensiones UDF truncadas.");
                udf_extents(index,address,more.data() + 24,ad_bytes,type,total,depth + 1);
            } else {
                const auto count = std::min(length,total - entries_[index].bytes);
                append(index,(value >> 30) ? sparse : udf_offset(address,count),count);
            }
        }
    }
    static std::u16string udf_name(const std::uint8_t* p, unsigned size) {
        require(size > 1 && (p[0] == 8 || (p[0] == 16 && (size & 1))),"Nombre comprimido UDF inválido.");
        std::u16string name;
        const unsigned stride = p[0] / 8;
        for (unsigned i = 1; i < size; i += stride)
            name.push_back(stride == 1 ? p[i] : (unsigned(p[i]) << 8) | p[i + 1]);
        return name;
    }
    void udf_file(Index index, Address locator, unsigned depth) {
        const auto source = udf_offset(locator,block);
        Sector entry{};
        require(at(source,entry.data(),entry.size()),"Entrada UDF ilegible.");
        const auto* p = entry.data();
        const auto kind = tag(p,entry.size());
        const auto is_directory = entries_[index].directory;
        require((kind == 261 || kind == 266) && p[27] == (is_directory ? 4 : 5),
                "Tipo de archivo UDF incompatible con el instalador.");
        const auto start = kind == 261 ? 176U : 216U;
        const auto extras = get(p + start - 8,4), ad_bytes = get(p + start - 4,4);
        const auto length = get(p + 56,8), type = get(p + 34,2) & 7;
        require(start + extras <= block && ad_bytes <= block - start - extras,
                "Entrada UDF con descriptores truncados.");
        if (type == 3) {
            require(length <= ad_bytes,"Archivo UDF inmediato truncado.");
            append(index,source + start + extras,length);
        } else {
            require(type <= 1,"Tipo de extensión UDF incompatible.");
            udf_extents(index,locator,p + start + extras,ad_bytes,type,length);
            require(entries_[index].bytes == length,"Archivo UDF incompleto.");
        }
        if (!is_directory) return;
        const auto data = directory_bytes(index,source,depth);
        for (std::size_t pos = 0; pos < data.size();) {
            const auto* fid = data.data() + pos;
            require(data.size() - pos >= 38,"Identificador de archivo UDF truncado.");
            const auto skip = get(fid + 36,2);
            const auto record = round_up(38 + skip + fid[19],4);
            require(record <= data.size() - pos && tag(fid,record) == 257,"Identificador de archivo UDF inválido.");
            if (!(fid[18] & 12)) {
                const auto child = add(udf_name(fid + 38 + skip,fid[19]),index,(fid[18] & 2) != 0);
                udf_file(child,long_address(fid + 20),depth + 1);
            }
            pos += record;
        }
    }

    void read_iso9660() {
        Sector primary{}, joliet{};
        for (unsigned lba = 16; lba < 256; ++lba) {
            Sector descriptor{};
            if (!at(lba * block,descriptor.data(),descriptor.size()) ||
                std::memcmp(descriptor.data() + 1,"CD001",5)) break;
            if (descriptor[0] == 255) break;
            if (descriptor[0] == 1) primary = descriptor;
            if (descriptor[0] == 2 && descriptor[88] == '%' && descriptor[89] == '/' &&
                (descriptor[90] == '@' || descriptor[90] == 'C' || descriptor[90] == 'E'))
                joliet = descriptor;
        }
        const bool unicode = joliet[156] >= 34;
        const auto& volume = unicode ? joliet : primary;
        if (volume[156] < 34) return;
        require(get(volume.data() + 128,2) == block,"Bloques ISO9660 incompatibles.");
        const auto root = add({},0,true);
        const auto* record = volume.data() + 156;
        append(root,get(record + 2,4) * block,get(record + 10,4));
        iso_directory(root,unicode,0);
        format_ = unicode ? "joliet" : "iso9660";
    }
    void iso_directory(Index index, bool unicode, unsigned depth) {
        require(!entries_[index].extents.empty(),"Directorio ISO9660 vacío.");
        const auto data = directory_bytes(index,entries_[index].extents.front().offset,depth);
        std::optional<Index> continued;
        for (std::size_t pos = 0; pos < data.size();) {
            const auto* p = data.data() + pos;
            if (!p[0]) {
                pos = round_up(pos + 1,block);
                continue;
            }
            require(p[0] >= 34 && p[0] <= data.size() - pos && p[0] <= block - pos % block &&
                    33U + p[32] <= p[0] && !p[1] && !p[26] && !p[27],
                    "Directorio ISO9660 con registro inválido.");
            if (!(p[32] == 1 && p[33] < 2)) {
                const bool directory = (p[25] & 2) != 0;
                require(!unicode || !(p[32] & 1),"Nombre Joliet truncado.");
                std::u16string name;
                const auto stride = unicode ? 2U : 1U;
                for (unsigned i = 0; i < p[32]; i += stride)
                    name.push_back(unicode ? (unsigned(p[33 + i]) << 8) | p[34 + i] : p[33 + i]);
                if (const auto version = name.find(u';'); version != std::u16string::npos) name.resize(version);
                if (!name.empty() && name.back() == u'.') name.pop_back();
                if (continued) require(!directory && entries_[*continued].name == name,"Extensiones ISO9660 discontinuas.");
                const auto child = continued ? *continued : add(std::move(name),index,directory);
                append(child,get(p + 2,4) * block,get(p + 10,4));
                continued.reset();
                if (p[25] & 128) {
                    require(!directory,"Directorio ISO9660 con extensiones múltiples.");
                    continued = child;
                } else if (directory) iso_directory(child,unicode,depth + 1);
            }
            pos += p[0];
        }
        require(!continued,"Archivo ISO9660 incompleto.");
    }
};

} // namespace reverse_windows
