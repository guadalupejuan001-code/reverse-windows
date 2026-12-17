#pragma once

#include "pc_machine.hpp"

#include <string_view>

namespace reverse_windows {

class QssdUefiText {
public:
    static constexpr std::uint64_t mode_address = 0x80150;
    static constexpr unsigned columns = 80, rows = 25;

    explicit QssdUefiText(cosmic_pc::PcMachine& pc) : pc_(pc) {}

    void reset() {
        attribute_ = 7;
        visible_ = true;
        clear();
    }

    bool set_attribute(std::uint64_t attribute) {
        if (attribute > 0x7f) return false;
        attribute_ = static_cast<unsigned>(attribute);
        publish();
        return true;
    }

    bool set_cursor(std::uint64_t column,std::uint64_t row) {
        if (column >= columns || row >= rows) return false;
        column_ = static_cast<unsigned>(column);
        row_ = static_cast<unsigned>(row);
        publish();
        return true;
    }

    void show_cursor(bool visible) {
        visible_ = visible;
        publish();
    }

    void clear() {
        clear_rows(0,rows);
        column_ = row_ = 0;
        publish();
    }

    static bool supports(char16_t code) noexcept {
        return (code >= u' ' && code <= u'~') || code == u'\b' || code == u'\n' || code == u'\r';
    }

    bool write(std::u16string_view text) {
        bool supported = true;
        for (const auto code : text) {
            if (code == u'\r') {
                column_ = 0;
            } else if (code == u'\n') {
                advance_row();
            } else if (code == u'\b') {
                if (column_) --column_;
            } else {
                const auto representable = supports(code);
                supported &= representable;
                pc_.cpu.write16(cell(column_,row_),static_cast<std::uint16_t>(
                    (attribute_ << 8) | (representable ? code : u'?')));
                if (++column_ == columns) {
                    column_ = 0;
                    advance_row();
                }
            }
        }
        publish();
        return supported;
    }

private:
    cosmic_pc::PcMachine& pc_;
    unsigned column_ = 0, row_ = 0, attribute_ = 7;
    bool visible_ = true;

    static constexpr std::uint64_t cell(unsigned column,unsigned row) {
        return 0xb8000 + (row * columns + column) * 2;
    }
    void publish() {
        pc_.cpu.write32(mode_address,1); // One supported mode, 80 x 25.
        pc_.cpu.write32(mode_address + 4,0);
        pc_.cpu.write32(mode_address + 8,attribute_);
        pc_.cpu.write32(mode_address + 12,column_);
        pc_.cpu.write32(mode_address + 16,row_);
        pc_.cpu.write8(mode_address + 20,visible_);
    }
    void clear_rows(unsigned first,unsigned last) {
        for (unsigned row = first; row < last; ++row)
            for (unsigned column = 0; column < columns; ++column)
                pc_.cpu.write16(cell(column,row),static_cast<std::uint16_t>((attribute_ << 8) | ' '));
    }
    void advance_row() {
        if (row_ + 1 < rows) {
            ++row_;
            return;
        }
        for (unsigned row = 1; row < rows; ++row)
            for (unsigned column = 0; column < columns; ++column)
                pc_.cpu.write16(cell(column,row - 1),pc_.cpu.read16(cell(column,row)));
        clear_rows(rows - 1,rows);
    }
};

} // namespace reverse_windows
