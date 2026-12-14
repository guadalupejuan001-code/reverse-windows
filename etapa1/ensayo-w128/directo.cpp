#include "laplace_codecs.hpp"
extern "C" __attribute__((visibility("default")))
int decode_wim(int codec, const std::uint8_t* in, std::size_t bytes, std::uint8_t* out, std::size_t length) {
    if (codec==1) return laplace_codecs::xpress_huffman_decode(in,bytes,out,length);
    if (codec==2) return laplace_codecs::lzx_wim_decode(in,bytes,out,length);
    return 0;
}
