#pragma once

#include <cstdint>
#include <ios>
#include <locale>
#include <ostream>
#include <sstream>
#include <streambuf>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace reverse_windows {

// An owned, immutable-after-publication recording of a diagnostic. Numeric
// values are captured before num_put formats them. Text and scalar values are
// copied; no CPU, page map, device, stream or session pointer survives capture.
// The worker can therefore release its existing session lock before JSON
// formatting and JNI string allocation run on the diagnostic executor.
class DiagnosticSnapshot {
 public:
  using Value = std::variant<bool, long, unsigned long, long long,
                             unsigned long long, double, long double>;
  struct Number {
    std::size_t text_offset;
    std::ios_base::fmtflags flags;
    std::streamsize precision, width;
    char fill;
    Value value;
  };

  void write_json(std::ostream& out) const {
    const auto flags = out.flags();
    const auto precision = out.precision();
    const auto width = out.width();
    const auto fill = out.fill();
    std::size_t previous = 0;
    for (const auto& item : numbers_) {
      out.write(text_.data() + previous,
                static_cast<std::streamsize>(item.text_offset - previous));
      out.flags(item.flags);
      out.precision(item.precision);
      out.width(item.width);
      out.fill(item.fill);
      std::visit([&](const auto value) { out << value; }, item.value);
      previous = item.text_offset;
    }
    out.write(text_.data() + previous,
              static_cast<std::streamsize>(text_.size() - previous));
    out.flags(flags);
    out.precision(precision);
    out.width(width);
    out.fill(fill);
  }

  std::string serialize() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.exceptions(std::ios_base::badbit | std::ios_base::failbit);
    write_json(out);
    return out.str();
  }
  std::size_t scalar_count() const noexcept { return numbers_.size(); }
  std::size_t text_bytes() const noexcept { return text_.size(); }
  std::size_t storage_bytes() const noexcept {
    return sizeof(*this) + text_.capacity() + numbers_.capacity() * sizeof(Number);
  }

 private:
  friend class DiagnosticCaptureBuffer;
  std::string text_;
  std::vector<Number> numbers_;
};

class DiagnosticCaptureBuffer final : public std::streambuf {
 public:
  DiagnosticCaptureBuffer() {
    // Bounded by the report's scalar schema and its fixed-size profile rings,
    // never by the amount of resident or populated guest RAM.
    snapshot_.text_.reserve(32 * 1024);
    snapshot_.numbers_.reserve(2048);
  }
  template <typename T>
  void number(std::ios_base& format, char fill, T value) {
    snapshot_.numbers_.push_back({snapshot_.text_.size(), format.flags(),
        format.precision(), format.width(), fill, DiagnosticSnapshot::Value(value)});
    // Numeric ostream insertion consumes setw(), including on a recording.
    format.width(0);
  }
  DiagnosticSnapshot take() noexcept { return std::move(snapshot_); }

 protected:
  std::streamsize xsputn(const char* text, std::streamsize size) override {
    if (size > 0) snapshot_.text_.append(text, static_cast<std::size_t>(size));
    return size;
  }
  int_type overflow(int_type value) override {
    if (!traits_type::eq_int_type(value, traits_type::eof()))
      snapshot_.text_.push_back(traits_type::to_char_type(value));
    return traits_type::not_eof(value);
  }

 private:
  DiagnosticSnapshot snapshot_;
};

// The existing reporters (including windows_halt) keep their exact ostream
// signatures. A private locale facet records numeric operands instead of
// formatting them. Its lifetime is confined to one capture on the VM worker.
class DiagnosticNumberCapture final : public std::num_put<char> {
 public:
  explicit DiagnosticNumberCapture(DiagnosticCaptureBuffer& buffer) : buffer_(buffer) {}

 protected:
  iter_type do_put(iter_type out, std::ios_base& format, char fill, bool value) const override {
    buffer_.number(format, fill, value); return out;
  }
  iter_type do_put(iter_type out, std::ios_base& format, char fill, long value) const override {
    buffer_.number(format, fill, value); return out;
  }
  iter_type do_put(iter_type out, std::ios_base& format, char fill, unsigned long value) const override {
    buffer_.number(format, fill, value); return out;
  }
  iter_type do_put(iter_type out, std::ios_base& format, char fill, long long value) const override {
    buffer_.number(format, fill, value); return out;
  }
  iter_type do_put(iter_type out, std::ios_base& format, char fill, unsigned long long value) const override {
    buffer_.number(format, fill, value); return out;
  }
  iter_type do_put(iter_type out, std::ios_base& format, char fill, double value) const override {
    buffer_.number(format, fill, value); return out;
  }
  iter_type do_put(iter_type out, std::ios_base& format, char fill, long double value) const override {
    buffer_.number(format, fill, value); return out;
  }

 private:
  DiagnosticCaptureBuffer& buffer_;
};

class DiagnosticCaptureStream final : public std::ostream {
 public:
  DiagnosticCaptureStream() : std::ostream(nullptr) {
    rdbuf(&buffer_);
    imbue(std::locale(std::locale::classic(), new DiagnosticNumberCapture(buffer_)));
    exceptions(std::ios_base::badbit | std::ios_base::failbit);
  }
  DiagnosticSnapshot take() { flush(); return buffer_.take(); }

 private:
  DiagnosticCaptureBuffer buffer_;
};

}  // namespace reverse_windows
