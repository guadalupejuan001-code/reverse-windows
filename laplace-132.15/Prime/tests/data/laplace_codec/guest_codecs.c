/* Freestanding XPRESS Huffman and LZX (WIM) decoders, Windows x64 ABI.
   A guest stand-in for the decoder functions of a real Windows, used to test
   that Laplace learns and answers such a function. Same formats as
   laplace_codecs.hpp, written separately in C. */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32;
typedef unsigned long long u64; typedef long long s64; typedef int s32;
#define ABI __attribute__((ms_abi, noinline, used))

static u16 t_main[1 << 16], t_len[1 << 16], t_pre[1 << 16], t_al[1 << 16];
static unsigned b_main, b_len, b_pre, b_al;

static void fill16(u16* t, unsigned n, u16 v) { for (unsigned i = 0; i < n; ++i) t[i] = v; }
static int build(u16* t, unsigned* bits_out, const u8* lens, unsigned count) {
  unsigned maxlen = 0;
  for (unsigned i = 0; i < count; ++i) if (lens[i] > maxlen) maxlen = lens[i];
  if (maxlen > 16) return 0;
  unsigned bits = maxlen ? maxlen : 1;
  *bits_out = bits;
  fill16(t, 1u << bits, 0xffff);
  u32 code = 0;
  for (unsigned len = 1; len <= maxlen; ++len) {
    for (unsigned s = 0; s < count; ++s) {
      if (lens[s] != len) continue;
      unsigned shift = bits - len;
      u32 first = code << shift, n = 1u << shift;
      if (first + n > (1u << bits)) return 0;
      for (u32 i = 0; i < n; ++i) t[first + i] = (u16)((s << 5) | len);
      ++code;
    }
    code <<= 1;
  }
  return 1;
}

/* ---- XPRESS Huffman ---- */
ABI s64 xpress_decode(const u8* in, u64 in_size, u8* out, u64 out_size) {
  u64 ip = 0, op = 0;
  u8 lens[512];
  while (op < out_size) {
    if (ip + 256 > in_size) return 0;
    for (unsigned i = 0; i < 256; ++i) { lens[2 * i] = in[ip + i] & 15; lens[2 * i + 1] = in[ip + i] >> 4; }
    ip += 256;
    unsigned bits;
    if (!build(t_main, &bits, lens, 512)) return 0;
    u32 w0 = ip + 2 <= in_size ? (u32)in[ip] | ((u32)in[ip + 1] << 8) : 0; ip += 2;
    u32 w1 = ip + 2 <= in_size ? (u32)in[ip] | ((u32)in[ip + 1] << 8) : 0; ip += 2;
    u32 next = (w0 << 16) | w1;
    int extra = 16;
    u64 block_end = op + 65536 < out_size ? op + 65536 : out_size;
    while (op < block_end) {
      /* Table built at `bits` (<=15 for XPRESS); index with the top bits. */
      u16 e = t_main[next >> (32 - bits)];
      if (e == 0xffff) return 0;
      unsigned sym = e >> 5, len = e & 31;
      next <<= len; extra -= (int)len;
      if (extra < 0) {
        u32 w = ip + 2 <= in_size ? (u32)in[ip] | ((u32)in[ip + 1] << 8) : 0; ip += 2;
        next |= w << (-extra); extra += 16;
      }
      if (sym < 256) { out[op++] = (u8)sym; continue; }
      unsigned length = (sym - 256) & 15, obits = (sym - 256) >> 4;
      if (length == 15) {
        if (ip >= in_size) return 0;
        length = in[ip++];
        if (length == 255) {
          if (ip + 2 > in_size) return 0;
          length = (unsigned)in[ip] | ((unsigned)in[ip + 1] << 8); ip += 2;
          if (length < 15) return 0;
          length -= 15;
        }
        length += 15;
      }
      length += 3;
      u32 offset = obits ? (next >> (32 - obits)) : 0;
      offset += 1u << obits;
      if (obits) {
        next <<= obits; extra -= (int)obits;
        if (extra < 0) {
          u32 w = ip + 2 <= in_size ? (u32)in[ip] | ((u32)in[ip + 1] << 8) : 0; ip += 2;
          next |= w << (-extra); extra += 16;
        }
      }
      if (offset > op || length > out_size - op) return 0;
      for (unsigned i = 0; i < length; ++i) out[op + i] = out[op + i - offset];
      op += length;
    }
  }
  return (s64)out_size;
}

/* ---- LZX (WIM) ---- */
typedef struct { const u8* in; u64 size, pos; u32 buf; unsigned left; } Bits;
static void ensure(Bits* b, unsigned n) {
  while (b->left < n) {
    u32 w = b->pos + 2 <= b->size ? (u32)b->in[b->pos] | ((u32)b->in[b->pos + 1] << 8) : 0;
    b->pos += 2; b->buf |= w << (16 - b->left); b->left += 16;
  }
}
static u32 rd(Bits* b, unsigned n) {
  if (!n) return 0;
  if (n > 16) { u32 hi = rd(b, n - 16); return (hi << 16) | rd(b, 16); }
  ensure(b, n); u32 v = b->buf >> (32 - n); b->buf <<= n; b->left -= n; return v;
}
static int dec(Bits* b, const u16* t, unsigned bits, unsigned* sym) {
  ensure(b, 16);
  u16 e = t[b->buf >> (32 - bits)];
  if (e == 0xffff) return 0;
  *sym = e >> 5; unsigned l = e & 31; b->buf = l == 32 ? 0 : b->buf << l; b->left -= l;
  return 1;
}
static unsigned xbits(unsigned s) { return s < 4 ? 0 : ((s - 2) / 2 > 17 ? 17 : (s - 2) / 2); }
static int read_lens(Bits* b, u8* lens, unsigned count) {
  u8 pre[20];
  for (int i = 0; i < 20; ++i) pre[i] = (u8)rd(b, 4);
  if (!build(t_pre, &b_pre, pre, 20)) return 0;
  u8* p = lens; u8* end = lens + count;
  do {
    unsigned presym;
    if (!dec(b, t_pre, b_pre, &presym)) return 0;
    if (presym < 17) { int l = (int)*p - (int)presym; if (l < 0) l += 17; *p++ = (u8)l; }
    else {
      unsigned run; int l;
      if (presym == 17) { run = 4 + rd(b, 4); l = 0; }
      else if (presym == 18) { run = 20 + rd(b, 5); l = 0; }
      else {
        run = 4 + rd(b, 1);
        if (!dec(b, t_pre, b_pre, &presym) || presym > 17) return 0;
        l = (int)*p - (int)presym; if (l < 0) l += 17;
      }
      do *p++ = (u8)l; while (--run);
    }
  } while (p < end);
  return 1;
}
ABI s64 lzx_decode(const u8* in, u64 in_size, u8* out, u64 out_size) {
  static u8 main_lens[496 + 64], len_lens[249 + 64], al_lens[8];
  for (unsigned i = 0; i < sizeof main_lens; ++i) main_lens[i] = 0;
  for (unsigned i = 0; i < sizeof len_lens; ++i) len_lens[i] = 0;
  u32 bases[31]; bases[0] = 0;
  for (unsigned s = 1; s < 31; ++s) bases[s] = bases[s - 1] + (1u << xbits(s - 1));
  Bits b = {in, in_size, 0, 0, 0};
  u32 r0 = 1, r1 = 1, r2 = 1;
  u64 op = 0;
  while (op < out_size) {
    ensure(&b, 4);
    unsigned type = rd(&b, 3);
    u32 block = rd(&b, 1) ? 32768 : rd(&b, 16);
    if (block < 1 || block > out_size - op) return 0;
    if (type == 3) {
      ensure(&b, 1); b.buf = 0; b.left = 0;
      u32 r[3];
      for (int i = 0; i < 3; ++i) {
        if (b.pos + 4 > in_size) return 0;
        r[i] = (u32)in[b.pos] | ((u32)in[b.pos + 1] << 8) | ((u32)in[b.pos + 2] << 16) | ((u32)in[b.pos + 3] << 24);
        b.pos += 4;
        if (!r[i]) return 0;
      }
      r0 = r[0]; r1 = r[1]; r2 = r[2];
      if (b.pos + block > in_size) return 0;
      for (u32 i = 0; i < block; ++i) out[op + i] = in[b.pos + i];
      b.pos += block + (block & 1); op += block;
      continue;
    }
    if (type != 1 && type != 2) return 0;
    if (type == 2) for (int i = 0; i < 8; ++i) al_lens[i] = (u8)rd(&b, 3);
    if (!read_lens(&b, main_lens, 256) || !read_lens(&b, main_lens + 256, 240) || !read_lens(&b, len_lens, 249)) return 0;
    if (!build(t_main, &b_main, main_lens, 496) || !build(t_len, &b_len, len_lens, 249)) return 0;
    if (type == 2 && !build(t_al, &b_al, al_lens, 8)) return 0;
    unsigned min_al = type == 2 ? 8 : 1000;
    u64 end = op + block;
    while (op < end) {
      unsigned sym;
      if (!dec(&b, t_main, b_main, &sym)) return 0;
      if (sym < 256) { out[op++] = (u8)sym; continue; }
      sym -= 256;
      unsigned length = sym % 8, slot = sym / 8;
      if (length == 7) { unsigned l; if (!dec(&b, t_len, b_len, &l)) return 0; length += l; }
      length += 2;
      u32 offset;
      if (slot < 3) {
        if (slot == 0) offset = r0;
        else if (slot == 1) { offset = r1; r1 = r0; }
        else { offset = r2; r2 = r0; }
      } else {
        unsigned nb = xbits(slot); u32 ex;
        if (slot >= min_al) { ex = rd(&b, nb - 3) << 3; unsigned a; if (!dec(&b, t_al, b_al, &a)) return 0; ex += a; }
        else ex = rd(&b, nb);
        offset = bases[slot] + ex - 2;
        r2 = r1; r1 = r0;
      }
      r0 = offset;
      if (length > end - op || offset > op || !offset) return 0;
      for (unsigned i = 0; i < length; ++i) out[op + i] = out[op + i - offset];
      op += length;
    }
  }
  if (out_size > 10) {
    for (u64 i = 0; i < out_size - 10;) {
      if (out[i] != 0xE8) { ++i; continue; }
      s32 abs = (s32)((u32)out[i + 1] | ((u32)out[i + 2] << 8) | ((u32)out[i + 3] << 16) | ((u32)out[i + 4] << 24));
      s32 pos = (s32)i, rel = abs; int w = 0;
      if (abs >= 0) { if (abs < 12000000) { rel = abs - pos; w = 1; } }
      else if (abs >= -pos) { rel = abs + 12000000; w = 1; }
      if (w) { out[i + 1] = (u8)rel; out[i + 2] = (u8)(rel >> 8); out[i + 3] = (u8)(rel >> 16); out[i + 4] = (u8)(rel >> 24); }
      i += 5;
    }
  }
  return (s64)out_size;
}

__attribute__((ms_abi)) s64 lzms_decode(const u8* in, u64 in_size, u8* out, u64 out_size);

/* Chunk table at 0x10000: count, then {format, in, in_len, out, out_len}. */
typedef struct { u64 format, in, in_len, out, out_len; } Chunk;
__attribute__((ms_abi, used, section(".text.entry"))) void driver(void) {
  volatile u64* status = (volatile u64*)0xf000;
  u64 count = *(volatile u64*)0x10000;
  const Chunk* c = (const Chunk*)0x10008;
  for (u64 i = 0; i < count; ++i) {
    s64 r = c[i].format == 1 ? xpress_decode((const u8*)c[i].in, c[i].in_len, (u8*)c[i].out, c[i].out_len)
          : c[i].format == 2 ? lzx_decode((const u8*)c[i].in, c[i].in_len, (u8*)c[i].out, c[i].out_len)
                             : lzms_decode((const u8*)c[i].in, c[i].in_len, (u8*)c[i].out, c[i].out_len);
    status[1 + i] = (u64)r;
  }
  status[0] = 0x4c41504c41434521ULL;
  for (;;) __asm__ volatile("pause");
}
