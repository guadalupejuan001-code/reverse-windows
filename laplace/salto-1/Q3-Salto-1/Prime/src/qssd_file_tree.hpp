#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace reverse_windows {

// Immutable, case-insensitive directory tree backed by input byte extents.
class QssdFileTree {
 public:
    using Reader = std::function<bool(std::uint64_t,std::uint8_t*,std::size_t)>;
    using Index = std::size_t;
    struct Extent { std::uint64_t offset, bytes; };
    struct File {
        std::u16string name;
        Index parent = 0;
        bool directory = false;
        std::uint64_t bytes = 0;
        std::vector<Extent> extents;
        std::vector<Index> children;
    };

    const std::vector<File>& entries() const noexcept { return entries_; }
    const char* format() const noexcept { return format_; }

    std::optional<Index> find(std::u16string_view path, Index start = 0) const {
        if (entries_.empty() || start >= entries_.size()) return std::nullopt;
        if (!path.empty() && separator(path.front())) start = 0;
        while (!path.empty()) {
            const auto cut = path.find_first_of(u"/\\");
            const auto name = path.substr(0, cut);
            if (!name.empty() && !entries_[start].directory) return std::nullopt;
            if (name == u"..") {
                start = entries_[start].parent;
            } else if (!name.empty() && name != u".") {
                const auto child = find_child(start, name);
                if (!child) return std::nullopt;
                start = *child;
            }
            if (cut == std::u16string_view::npos) break;
            path.remove_prefix(cut + 1);
        }
        return start;
    }

    // The installer has one same-size, per-session replacement for its EFI BCD.
    void replace_session_file(Index index,std::vector<std::uint8_t> bytes) {
        if(index>=entries_.size() || entries_[index].directory || bytes.size()!=entries_[index].bytes)
            throw std::invalid_argument("Tamaño de reemplazo EFI inválido.");
        session_bytes_=std::move(bytes);
        session_file_=index;
    }

    bool read(Index index, std::uint64_t offset, std::uint8_t* out, std::size_t bytes) const {
        if (index >= entries_.size() || (bytes && !out)) return false;
        const auto& file = entries_[index];
        if (offset > file.bytes || bytes > file.bytes - offset) return false;
        if(index==session_file_) {
            if(bytes) std::memcpy(out,session_bytes_.data()+offset,bytes);
            return true;
        }
        for (const auto& extent : file.extents) {
            if (!bytes) return true;
            if (offset >= extent.bytes) {
                offset -= extent.bytes;
                continue;
            }
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, extent.bytes - offset));
            if (extent.offset == sparse) {
                std::memset(out, 0, count);
            } else if (!reader_(extent.offset + offset, out, count)) return false;
            bytes -= count;
            out += count;
            offset = 0;
        }
        return !bytes;
    }

    std::optional<std::uint64_t> source_offset(Index index,std::uint64_t offset,std::size_t bytes) const {
        if (!bytes || index >= entries_.size() || index==session_file_) return std::nullopt;
        for (const auto& extent : entries_[index].extents) {
            if (offset >= extent.bytes) {
                offset -= extent.bytes;
            } else {
                if (extent.offset == sparse || bytes > extent.bytes - offset) return std::nullopt;
                return extent.offset + offset;
            }
        }
        return std::nullopt;
    }

    static char16_t uppercase(char16_t c) noexcept {
        return c >= u'a' && c <= u'z' ? c - u'a' + u'A' : c;
    }

 protected:
    QssdFileTree(std::uint64_t bytes,Reader reader)
        : bytes_(bytes),reader_(std::move(reader)) {
        if (!reader_) throw std::invalid_argument("El volumen necesita un lector.");
    }

    static constexpr auto sparse = UINT64_MAX;
    static constexpr auto max_directory = 8U << 20;
    static constexpr unsigned max_entries = 16384, max_depth = 48;
    Index session_file_=Index(-1);
    std::vector<std::uint8_t> session_bytes_;
    std::uint64_t bytes_;
    Reader reader_;
    std::vector<File> entries_;
    std::set<std::uint64_t> directories_;
    const char* format_ = "unavailable";

    static std::uint64_t get(const std::uint8_t* at, unsigned length) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < length; ++i) value |= std::uint64_t(at[i]) << (i * 8);
        return value;
    }
    static bool separator(char16_t c) noexcept { return c == u'/' || c == u'\\'; }
    static bool equal_name(std::u16string_view a, std::u16string_view b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
            [](auto x, auto y) { return uppercase(x) == uppercase(y); });
    }
    std::optional<Index> find_child(Index index, std::u16string_view name) const {
        for (const auto child : entries_[index].children)
            if (equal_name(entries_[child].name, name)) return child;
        return std::nullopt;
    }
    static void require(bool good, const char* reason) {
        if (!good) throw std::runtime_error(reason);
    }
    bool at(std::uint64_t offset, std::uint8_t* out, std::size_t size) const {
        return offset <= bytes_ && size <= bytes_ - offset && reader_(offset, out, size);
    }
    static std::uint64_t round_up(std::uint64_t n, unsigned unit) {
        return (n + unit - 1) / unit * unit;
    }
    static bool good_name(std::u16string_view name) {
        return !name.empty() && name.size() <= 255 && name != u"." && name != u".." &&
            std::all_of(name.begin(), name.end(), [](auto c) {
                return c >= 32 && c != 0xffff && std::u16string_view(u"\"*/:<>?\\|").find(c) == std::u16string_view::npos;
            });
    }
    Index add(std::u16string name, Index parent, bool directory) {
        if (!entries_.empty())
            require(good_name(name) && !find_child(parent,name), "Nombre de archivo inválido o duplicado en el volumen.");
        require(entries_.size() < max_entries, "La ISO excede el número de entradas de instalación admitidas.");
        const auto index = entries_.size();
        entries_.push_back({std::move(name),parent,directory,0,{},{}});
        if (index) entries_[parent].children.push_back(index);
        return index;
    }
    void append(Index index, std::uint64_t offset, std::uint64_t bytes) {
        if (!bytes) return;
        auto& file = entries_[index];
        require(bytes <= (1ULL << 48) - file.bytes &&
                (offset == sparse || (offset <= bytes_ && bytes <= bytes_ - offset)),
                "Extensión de archivo fuera del volumen.");
        if (!file.extents.empty()) {
            auto& last = file.extents.back();
            if ((offset == sparse && last.offset == sparse) ||
                (last.offset != sparse && last.offset + last.bytes == offset)) {
                last.bytes += bytes;
                file.bytes += bytes;
                return;
            }
        }
        file.extents.push_back({offset,bytes});
        file.bytes += bytes;
    }
    std::vector<std::uint8_t> directory_bytes(Index index, std::uint64_t identity, unsigned depth) {
        const auto size = entries_[index].bytes;
        require(depth < max_depth && size <= max_directory && directories_.insert(identity).second,
                "Jerarquía de directorios inválida en el volumen.");
        std::vector<std::uint8_t> bytes(size);
        require(read(index,0,bytes.data(),bytes.size()),"No se pudo abrir un directorio de la ISO.");
        return bytes;
    }

};

} // namespace reverse_windows
