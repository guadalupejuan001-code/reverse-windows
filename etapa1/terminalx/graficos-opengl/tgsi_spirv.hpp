// Motor OpenGL Mundo X: traductor propio de sombreadores TGSI (el texto que manda Linux) a SPIR-V
// (el binario que entiende Vulkan). Sin herramientas externas: es la pieza que vive en la tarjeta.
// Cada registro es un uvec4 de bits exactos; cada operación tiene su regla.
#pragma once
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace mundox_gl {
using W = std::uint32_t;
struct Shader { std::vector<W> spirv; bool vertex = false; unsigned consts = 0; int alto_en = -1;  /* casilla de constantes donde el motor pone el alto del lienzo */ std::set<unsigned> samplers, inputs, shadow, locations; std::map<unsigned, unsigned> dims; bool color_in = false, writes_psize = false; std::string text; };

class TgsiSpirv {
 public:
  // flat: el rasterizador pide sombreado plano (los colores no se mezclan dentro del triángulo)
  static Shader translate(const std::string& text, bool flat = false) { TgsiSpirv t; t.flat = flat; return t.run(text); }
  // Variante del sombreador de color: sombreado plano, prueba de transparencia (función 0-7 de OpenGL y su umbral) y
  // luz de dos caras (el color trasero se usa cuando el triángulo se ve por detrás).
  // stipple: punteado de polígonos (rejilla de 32x32 que llega por constantes de empuje)
  static Shader translate_fragment(const std::string& text, bool flat, unsigned alpha_func, float alpha_ref, bool twoside, bool stipple = false, unsigned stipple_at = 128) {
    TgsiSpirv t; t.stipple_at = stipple_at; t.stipple = stipple; t.flat = flat; t.alpha_func = alpha_func; t.alpha_ref = alpha_ref; t.twoside = twoside; return t.run(text);
  }
  // Variante del sombreador de vértices: tamaño de punto fijo (Vulkan lo exige al dibujar puntos) y salidas de
  // relleno (0,0,0,1) para lo que el sombreador de color lee y este no escribe (en OpenGL eso es legal).
  // clip_mask: planos de recorte del usuario encendidos (bit i = plano i); sus valores llegan por constantes de empuje
  // in_sint / in_uint: entradas que la gráfica entrega como enteros (bit i = entrada i) porque no tiene el formato
  // "escalado" que pide OpenGL; el sombreador las pasa a decimal él mismo, que es lo que ese formato significa.
  static Shader translate_vertex(const std::string& text, bool with_point_size, float point_size, const std::set<unsigned>& fill_locations, unsigned clip_mask = 0, unsigned in_sint = 0, unsigned in_uint = 0) {
    TgsiSpirv t; t.in_sint = in_sint; t.in_uint = in_uint; t.clip_mask = clip_mask & 0xff; t.emit_point_size = with_point_size; t.point_size = point_size; t.fill = fill_locations; return t.run(text);
  }

 private:
  enum : W { OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17,
             OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25, OpTypeSampledImage = 27,
             OpTypeArray = 28, OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43, OpConstantComposite = 44,
             OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpDecorate = 71,
             OpMemberDecorate = 72, OpVectorShuffle = 79, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpCompositeInsert = 82, OpImageSampleImplicitLod = 87,
             OpConvertFToU = 109, OpConvertFToS = 110, OpConvertSToF = 111, OpConvertUToF = 112, OpBitcast = 124, OpSNegate = 126, OpFNegate = 127,
             OpIAdd = 128, OpFAdd = 129, OpIMul = 132, OpFMul = 133, OpFDiv = 136, OpSelect = 169, OpIEqual = 170, OpINotEqual = 171,
             OpUGreaterThanEqual = 174, OpSGreaterThanEqual = 175, OpULessThan = 176, OpSLessThan = 177, OpFOrdEqual = 180, OpFUnordNotEqual = 183,
             OpFOrdLessThan = 184, OpFOrdGreaterThanEqual = 190, OpShiftRightLogical = 194, OpShiftRightArithmetic = 195, OpShiftLeftLogical = 196,
             OpBitwiseOr = 197, OpBitwiseXor = 198, OpBitwiseAnd = 199, OpNot = 200, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
             OpBranch = 249, OpBranchConditional = 250, OpKill = 252, OpReturn = 253,
             OpISub = 130, OpFSub = 131, OpUDiv = 134, OpSDiv = 135, OpUMod = 137, OpSRem = 138, OpDot = 148, OpAny = 154, OpFOrdGreaterThan = 186,
             OpFOrdLessThanEqual = 188, OpBitFieldInsert = 201, OpBitFieldSExtract = 202, OpBitFieldUExtract = 203, OpBitReverse = 204, OpBitCount = 205,
             OpDPdx = 207, OpDPdy = 208, OpDPdxFine = 210, OpDPdyFine = 211, OpImageSampleExplicitLod = 88, OpImageSampleProjImplicitLod = 91,
             OpImageFetch = 95, OpImage = 100, OpImageQuerySizeLod = 103, OpImageSampleDrefImplicitLod = 89, OpImageSampleDrefExplicitLod = 90 };
  std::vector<W> caps, ext, mem, entry, modes, decos, types, fn; W next = 1;
  W id() { return next++; }
  static void put(std::vector<W>& to, W op, std::initializer_list<W> a) { to.push_back(W((a.size() + 1) << 16) | op); to.insert(to.end(), a); }
  static void put(std::vector<W>& to, W op, const std::vector<W>& a) { to.push_back(W((a.size() + 1) << 16) | op); to.insert(to.end(), a.begin(), a.end()); }
  unsigned in_sint = 0, in_uint = 0;
  unsigned stipple_at = 128;  // dónde empieza la rejilla de punteado en las constantes de empuje
  W t_void, t_bool, t_uint, t_int, t_float, t_u4, t_i4, t_f4, t_b4, t_f2, t_f3, t_i2, p_fn_u4, glsl, c_u0, c_zero4, c_ones4, c_one4f, c_zero4f, c_f0, c_f1, c_half;
  bool need_query = false, need_deriv = false;
  std::map<W, W> uconst;
  W cu(W v) { auto it = uconst.find(v); if (it != uconst.end()) return it->second; W i = id(); put(types, OpConstant, {t_uint, i, v}); return uconst[v] = i; }
  struct Reg { char file; unsigned idx; std::string sw; bool neg, abs, ind; unsigned ind_addr; char ind_comp; };
  std::map<std::string, W> vars;  // "T12", "O0", "I1", "A0", "S0", "M3" (inmediato, constante)
  bool vertex = false; bool terminated = false; bool flat = false; bool has_color_in = false;
  unsigned alpha_func = 7; float alpha_ref = 0; bool twoside = false; W front_facing = 0, depth_local = 0, depth_out = 0, color0_local = 0;
  bool stipple = false; W fragcoord_var = 0; bool desde_abajo = false, centro_entero = false;
  unsigned clip_mask = 0; W clip_out = 0, clip_pc = 0, clipvertex_local = 0, p_pc_f4 = 0, p_out_float = 0; bool clipvertex_pending = false;
  bool emit_point_size = false; float point_size = 1.0f; std::set<unsigned> fill, io_locations; bool writes_psize = false;
  W ubo = 0, p_ubo_u4 = 0; unsigned consts = 0; std::map<unsigned, W> samp_var; W t_img = 0, t_simg = 0, t_img_shadow = 0, t_simg_shadow = 0;
  std::set<unsigned> shadow_samplers; std::map<unsigned, unsigned> samp_dim;  // 1 = cubo, 2 = 3D (lo demás, plano)
  W t_img_cube = 0, t_simg_cube = 0, t_img_3d = 0, t_simg_3d = 0, t_i3 = 0;
  static std::string trim(std::string s) { while (!s.empty() && s.front() == ' ') s.erase(s.begin()); while (!s.empty() && s.back() == ' ') s.pop_back(); return s; }
  std::vector<W> iface; std::vector<std::pair<W, W>> out_pairs; W position_out = 0; W psize_local = 0; bool psize_pending = false; W psize_out = 0; std::vector<W> fill_outs;
  void copy_outputs(std::vector<W>& to) {
    if (!vertex && alpha_func != 7 && color0_local) {
      W u = id(); put(to, OpLoad, {t_u4, u, color0_local}); W f = id(); put(to, OpBitcast, {t_f4, f, u}); W a = id(); put(to, OpCompositeExtract, {t_float, a, f, 3});
      W bits; std::memcpy(&bits, &alpha_ref, 4); const W ref = id(); put(types, OpConstant, {t_float, ref, bits});
      W pass = id();
      if (alpha_func == 0) put(to, OpFOrdLessThan, {t_bool, pass, c_f1, c_f0});
      else { const W code = alpha_func == 1 ? W(OpFOrdLessThan) : alpha_func == 2 ? W(OpFOrdEqual) : alpha_func == 3 ? W(OpFOrdLessThanEqual) : alpha_func == 4 ? W(OpFOrdGreaterThan) : alpha_func == 5 ? W(OpFUnordNotEqual) : W(OpFOrdGreaterThanEqual); put(to, code, {t_bool, pass, a, ref}); }
      const W kill_l = id(), go = id(); put(to, OpSelectionMerge, {go, 0}); put(to, OpBranchConditional, {pass, go, kill_l}); put(to, OpLabel, {kill_l}); put(to, OpKill, std::initializer_list<W>{}); put(to, OpLabel, {go});
    }
    if (depth_out) { W u = id(); put(to, OpLoad, {t_u4, u, depth_local}); W f = id(); put(to, OpBitcast, {t_f4, f, u}); W z = id(); put(to, OpCompositeExtract, {t_float, z, f, 2}); put(to, OpStore, {depth_out, z}); }
    for (auto& [l, g] : out_pairs) {
      W u = id(); put(to, OpLoad, {t_u4, u, l}); W f = id(); put(to, OpBitcast, {t_f4, f, u});
      if (g == position_out && clip_out) {  // distancia a cada plano encendido (negativa = fuera); apagados = 0
        W src = f; if (clipvertex_local) { W u2 = id(); put(to, OpLoad, {t_u4, u2, clipvertex_local}); src = id(); put(to, OpBitcast, {t_f4, src, u2}); }
        unsigned n = 0; for (unsigned i = 0; i < 8; ++i) if (clip_mask & (1u << i)) n = i + 1;
        for (unsigned i = 0; i < n; ++i) { W d = c_f0; if (clip_mask & (1u << i)) { W pp = id(); put(to, OpAccessChain, {p_pc_f4, pp, clip_pc, c_u0, cu(i)}); W pl = id(); put(to, OpLoad, {t_f4, pl, pp}); d = id(); put(to, OpDot, {t_float, d, src, pl}); }
          W dp = id(); put(to, OpAccessChain, {p_out_float, dp, clip_out, cu(i)}); put(to, OpStore, {dp, d}); }
      }
      if (g == position_out) {  // OpenGL deja la profundidad en -w..w; Vulkan la quiere en 0..w: z = (z + w) / 2
        W z = id(), w = id(); put(to, OpCompositeExtract, {t_float, z, f, 2}); put(to, OpCompositeExtract, {t_float, w, f, 3});
        W s = id(); put(to, OpFAdd, {t_float, s, z, w}); W h = id(); put(to, OpFMul, {t_float, h, s, c_half});
        W n = id(); put(to, OpCompositeInsert, {t_f4, n, h, f, 2}); f = n;
      }
      put(to, OpStore, {g, f});
    }
    if (psize_out) {
      W v;
      if (writes_psize && psize_local) { W u = id(); put(to, OpLoad, {t_u4, u, psize_local}); W f = id(); put(to, OpBitcast, {t_f4, f, u}); v = id(); put(to, OpCompositeExtract, {t_float, v, f, 0}); }
      else { W bits; std::memcpy(&bits, &point_size, 4); v = id(); put(types, OpConstant, {t_float, v, bits}); }
      put(to, OpStore, {psize_out, v});
    }
    if (!fill_outs.empty()) { W f = id(); put(to, OpCompositeConstruct, {t_f4, f, c_f0, c_f0, c_f0, c_f1}); for (W g : fill_outs) put(to, OpStore, {g, f}); }
  }

  static Reg parse(std::string t) {
    Reg r{}; while (!t.empty() && t.front() == ' ') t.erase(t.begin()); while (!t.empty() && t.back() == ' ') t.pop_back();
    if (!t.empty() && t[0] == '-') { r.neg = true; t.erase(t.begin()); }
    if (!t.empty() && t[0] == '|') { r.abs = true; t.erase(t.begin()); if (!t.empty() && t.back() == '|') t.pop_back(); }
    const auto lb = t.find('['); if (lb == std::string::npos) throw std::runtime_error("operando: " + t);
    const std::string file = t.substr(0, lb);
    r.file = file == "TEMP" ? 'T' : file == "IMM" ? 'M' : file == "CONST" ? 'C' : file == "IN" ? 'I' : file == "OUT" ? 'O' : file == "SV" ? 'S' : file == "ADDR" ? 'A' : file == "SAMP" ? 'P' : '?';
    if (r.file == '?') throw std::runtime_error("archivo: " + file);
    std::string in = t.substr(lb + 1);
    if (in.rfind("ADDR[", 0) == 0) {  // CONST[ADDR[0].x+N]
      r.ind = true; r.ind_addr = unsigned(std::stoul(in.substr(5))); const auto dot = in.find("].");
      r.ind_comp = in[dot + 2]; const auto plus = in.find('+', dot); const auto rb = in.find(']', dot + 2);
      r.idx = plus != std::string::npos && plus < rb ? unsigned(std::stoul(in.substr(plus + 1))) : 0; in = in.substr(rb + 1);
    } else { r.idx = unsigned(std::stoul(in)); in = in.substr(in.find(']') + 1); }
    if (!in.empty() && in[0] == '.') r.sw = in.substr(1);
    return r;
  }
  static unsigned comp(char c) { return c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : 3; }
  W var(char file, unsigned idx) {
    const std::string k = std::string(1, file) + std::to_string(idx);
    auto it = vars.find(k); if (it == vars.end()) throw std::runtime_error("registro sin declarar: " + k);
    return it->second;
  }
  W local(const std::string& k, std::vector<W>& head) { W v = id(); put(head, OpVariable, {p_fn_u4, v, 7}); vars[k] = v; return v; }
  // uvec4 con el swizzle aplicado
  W load_u(const Reg& r) {
    W v;
    if (r.file == 'M') v = var('M', r.idx);
    else if (r.file == 'C') {
      W index;
      if (r.ind) { W a = id(); put(fn, OpLoad, {t_u4, a, var('A', r.ind_addr)}); W x = id(); put(fn, OpCompositeExtract, {t_uint, x, a, comp(r.ind_comp)}); index = id(); put(fn, OpIAdd, {t_uint, index, x, cu(r.idx)}); }
      else index = cu(r.idx);
      W p = id(); put(fn, OpAccessChain, {p_ubo_u4, p, ubo, cu(0), index}); v = id(); put(fn, OpLoad, {t_u4, v, p});
    } else { v = id(); put(fn, OpLoad, {t_u4, v, var(r.file, r.idx)}); }
    if (r.sw.empty() || r.sw == "xyzw") return v;
    std::string s = r.sw; while (s.size() < 4) s.push_back(s.back());
    W o = id(); put(fn, OpVectorShuffle, {t_u4, o, v, v, comp(s[0]), comp(s[1]), comp(s[2]), comp(s[3])}); return o;
  }
  W load_f(const Reg& r) {
    W f = id(); put(fn, OpBitcast, {t_f4, f, load_u(r)});
    if (r.abs) { W a = id(); put(fn, OpExtInst, {t_f4, a, glsl, 4, f}); f = a; }
    if (r.neg) { W n = id(); put(fn, OpFNegate, {t_f4, n, f}); f = n; }
    return f;
  }
  W load_i(const Reg& r) { W i = id(); put(fn, OpBitcast, {t_i4, i, load_u(r)}); if (r.neg) { W n = id(); put(fn, OpSNegate, {t_i4, n, i}); i = n; } return i; }
  void store_u(const Reg& d, W value) {
    const W dst = var(d.file, d.idx);
    if (d.sw.empty() || d.sw == "xyzw") { put(fn, OpStore, {dst, value}); return; }
    W old = id(); put(fn, OpLoad, {t_u4, old, dst});
    W sel[4] = {0, 1, 2, 3}; for (char c : d.sw) sel[comp(c)] = 4 + comp(c);
    W o = id(); put(fn, OpVectorShuffle, {t_u4, o, old, value, sel[0], sel[1], sel[2], sel[3]}); put(fn, OpStore, {dst, o});
  }
  bool saturate = false;
  void store_f(const Reg& d, W v) { if (saturate) { W cl = id(); put(fn, OpExtInst, {t_f4, cl, glsl, 43, v, c_zero4f, c_one4f}); v = cl; } W u = id(); put(fn, OpBitcast, {t_u4, u, v}); store_u(d, u); }
  void store_i(const Reg& d, W v) { W u = id(); put(fn, OpBitcast, {t_u4, u, v}); store_u(d, u); }
  W mask(W b4) { W o = id(); put(fn, OpSelect, {t_u4, o, b4, c_ones4, c_zero4}); return o; }
  void label(W l) { put(fn, OpLabel, {l}); terminated = false; }
  void branch(W l) { if (!terminated) put(fn, OpBranch, {l}); terminated = true; }
  void live() { if (terminated) label(id()); }

  static std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out; std::string cur; int depth = 0;
    for (char c : s) { if (c == '[') ++depth; if (c == ']') --depth; if (c == ',' && !depth) { out.push_back(cur); cur.clear(); } else cur.push_back(c); }
    if (!cur.empty()) out.push_back(cur);
    return out;
  }
  static unsigned location(const std::string& sem, unsigned idx) {
    // Una gráfica deja 31 casillas entre el sombreador de vértices y el de color (124 componentes + posición).
    // Reparto fijo, igual para los dos lados: genéricos 0-19, color 20-21, color trasero 22-23, niebla 24,
    // coordenada de punto 25, coordenadas de textura 26-29, lo demás 30.
    unsigned l;
    if (sem == "GENERIC") { if (idx > 19) throw std::runtime_error("ubicacion fuera de las 31 casillas"); return idx; }
    if (sem == "COLOR") l = 20 + idx; else if (sem == "BCOLOR") l = 22 + idx; else if (sem == "FOG") l = 24; else if (sem == "PCOORD") l = 25;
    else if (sem == "TEXCOORD") { if (idx > 3) throw std::runtime_error("ubicacion fuera de las 31 casillas"); l = 26 + idx; } else l = 30;
    if ((sem == "COLOR" || sem == "BCOLOR") && idx > 1) throw std::runtime_error("ubicacion fuera de las 31 casillas");
    return l;
  }

  Shader run(const std::string& text) {
    std::vector<std::string> lines; { std::istringstream in(text); std::string l; while (std::getline(in, l)) { while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back(); size_t a = 0; while (a < l.size() && l[a] == ' ') ++a; if (a < l.size()) lines.push_back(l.substr(a)); } }
    if (lines.empty()) throw std::runtime_error("sombreador vacio");
    vertex = lines[0] == "VERT"; if (!vertex && lines[0] != "FRAG") throw std::runtime_error("etapa sin regla: " + lines[0]);
    put(caps, OpCapability, {1});
    glsl = id(); { std::vector<W> a = {glsl}; const char n[] = "GLSL.std.450"; std::vector<W> s((sizeof n + 3) / 4, 0); std::memcpy(s.data(), n, sizeof n); a.insert(a.end(), s.begin(), s.end()); put(ext, OpExtInstImport, a); }
    put(mem, OpMemoryModel, {0, 1});
    t_void = id(); put(types, OpTypeVoid, {t_void}); t_bool = id(); put(types, OpTypeBool, {t_bool});
    t_uint = id(); put(types, OpTypeInt, {t_uint, 32, 0}); t_int = id(); put(types, OpTypeInt, {t_int, 32, 1}); t_float = id(); put(types, OpTypeFloat, {t_float, 32});
    t_u4 = id(); put(types, OpTypeVector, {t_u4, t_uint, 4}); t_i4 = id(); put(types, OpTypeVector, {t_i4, t_int, 4}); t_f4 = id(); put(types, OpTypeVector, {t_f4, t_float, 4});
    t_b4 = id(); put(types, OpTypeVector, {t_b4, t_bool, 4}); t_f2 = id(); put(types, OpTypeVector, {t_f2, t_float, 2}); t_f3 = id(); put(types, OpTypeVector, {t_f3, t_float, 3}); t_i2 = id(); put(types, OpTypeVector, {t_i2, t_int, 2});
    p_fn_u4 = id(); put(types, OpTypePointer, {p_fn_u4, 7, t_u4});
    c_u0 = cu(0); c_zero4 = id(); put(types, OpConstantComposite, {t_u4, c_zero4, c_u0, c_u0, c_u0, c_u0});
    { W f = cu(0xffffffffu); c_ones4 = id(); put(types, OpConstantComposite, {t_u4, c_ones4, f, f, f, f}); }
    { c_f1 = id(); put(types, OpConstant, {t_float, c_f1, 0x3f800000u}); c_one4f = id(); put(types, OpConstantComposite, {t_f4, c_one4f, c_f1, c_f1, c_f1, c_f1});
      c_half = id(); put(types, OpConstant, {t_float, c_half, 0x3f000000u});
      c_f0 = id(); put(types, OpConstant, {t_float, c_f0, 0u}); c_zero4f = id(); put(types, OpConstantComposite, {t_f4, c_zero4f, c_f0, c_f0, c_f0, c_f0}); }
    const W t_fnv = id(); put(types, OpTypeFunction, {t_fnv, t_void});
    const W p_in_f4 = id(); put(types, OpTypePointer, {p_in_f4, 1, t_f4}); const W p_out_f4 = id(); put(types, OpTypePointer, {p_out_f4, 3, t_f4});

    // 1) declaraciones
    struct In { unsigned idx; std::string sem; unsigned sidx; std::string interp; }; std::vector<In> ins, outs; std::map<unsigned, std::string> svs; unsigned temps = 0; std::set<unsigned> addrs;
    std::map<unsigned, std::vector<W>> imms; size_t first_op = lines.size();
    for (size_t li = 1; li < lines.size(); ++li) {
      const std::string& s = lines[li];
      if (s.rfind("PROPERTY", 0) == 0) {
        if (s.find("FS_COORD_ORIGIN LOWER_LEFT") != std::string::npos) desde_abajo = true;
        if (s.find("FS_COORD_PIXEL_CENTER INTEGER") != std::string::npos) centro_entero = true;
        continue;
      }
      if (s.rfind("DCL ", 0) == 0) {
        const auto parts = split(s.substr(4)); std::string head = parts[0]; const auto lb = head.find('['); const std::string file = head.substr(0, lb);
        const std::string range = head.substr(lb + 1, head.find(']') - lb - 1); const auto dots = range.find("..");
        const unsigned a = unsigned(std::stoul(range)), b = dots == std::string::npos ? a : unsigned(std::stoul(range.substr(dots + 2)));
        std::string sem; unsigned sidx = 0;
        if (parts.size() > 1) { sem = parts[1]; while (!sem.empty() && sem[0] == ' ') sem.erase(sem.begin()); const auto q = sem.find('['); if (q != std::string::npos) { sidx = unsigned(std::stoul(sem.substr(q + 1))); sem = sem.substr(0, q); } }
        std::string interp = parts.size() > 2 ? parts[2] : ""; while (!interp.empty() && interp[0] == ' ') interp.erase(interp.begin());
        if (file == "IN") ins.push_back({a, sem, sidx, interp}); else if (file == "OUT") outs.push_back({a, sem, sidx, interp});
        else if (file == "CONST") consts = std::max(consts, b + 1); else if (file == "TEMP") temps = std::max(temps, b + 1);
        else if (file == "SAMP") { for (unsigned i = a; i <= b; ++i) samp_var[i] = 0; } else if (file == "SV") svs[a] = sem; else if (file == "ADDR") { for (unsigned i = a; i <= b; ++i) addrs.insert(i); }
        else if (file != "SVIEW") throw std::runtime_error("declaracion sin regla: " + s);
        continue;
      }
      if (s.rfind("IMM[", 0) == 0) {
        const unsigned n = unsigned(std::stoul(s.substr(4))); const auto lb = s.find('{'), rb = s.find('}'); const bool is_float = s.find("FLT32") != std::string::npos;
        std::vector<W> v; for (auto& p : split(s.substr(lb + 1, rb - lb - 1))) { size_t q = 0; while (q < p.size() && p[q] == ' ') ++q;
          if (p.compare(q, 2, "0x") == 0 || p.compare(q, 2, "0X") == 0) v.push_back(W(std::stoull(p.substr(q), nullptr, 16)));   // escrito en bits tal cual (así llegan algunos decimales)
          else if (is_float) { float f = std::stof(p); W w; std::memcpy(&w, &f, 4); v.push_back(w); } else v.push_back(W(std::stoll(p))); }
        v.resize(4, 0); imms[n] = v; continue;
      }
      first_op = li; break;
    }
    // 2) variables de interfaz
    std::vector<W> head, pre, post;  // cabecera de la función (variables), copias de entrada, copias de salida
    const W main_fn = id();
    // El sombreador pregunta en que punto del lienzo esta contando desde abajo: hace falta el alto. Va en una casilla extra.
    int alto_en = -1; if (!vertex && desde_abajo) for (auto& in : ins) if (in.sem == "POSITION") { alto_en = int(consts++); break; }
    if (consts) {
      const W arr = id(); put(types, OpTypeArray, {arr, t_u4, cu(consts)}); put(decos, OpDecorate, {arr, 6, 16});
      const W st = id(); put(types, OpTypeStruct, {st, arr}); put(decos, OpDecorate, {st, 2}); put(decos, OpMemberDecorate, {st, 0, 35, 0});
      const W pst = id(); put(types, OpTypePointer, {pst, 2, st}); ubo = id(); put(types, OpVariable, {pst, ubo, 2});
      put(decos, OpDecorate, {ubo, 34, 0}); put(decos, OpDecorate, {ubo, 33, vertex ? 0u : 1u});
      p_ubo_u4 = id(); put(types, OpTypePointer, {p_ubo_u4, 2, t_u4});
    }
    if (!samp_var.empty()) {
      t_img = id(); put(types, OpTypeImage, {t_img, t_float, 1, 0, 0, 0, 1, 0}); t_simg = id(); put(types, OpTypeSampledImage, {t_simg, t_img});
      t_img_shadow = id(); put(types, OpTypeImage, {t_img_shadow, t_float, 1, 1, 0, 0, 1, 0}); t_simg_shadow = id(); put(types, OpTypeSampledImage, {t_simg_shadow, t_img_shadow});
      const W ps = id(); put(types, OpTypePointer, {ps, 0, t_simg}); const W ps_shadow = id(); put(types, OpTypePointer, {ps_shadow, 0, t_simg_shadow});
      // qué muestreadores comparan profundidad: se mira en las operaciones antes de declararlos
      for (size_t li = first_op; li < lines.size(); ++li) { const auto sp_ = lines[li].find("SAMP["); if (sp_ == std::string::npos || lines[li].find("SHADOW") == std::string::npos) continue; shadow_samplers.insert(unsigned(std::stoul(lines[li].substr(sp_ + 5)))); }
      t_img_cube = id(); put(types, OpTypeImage, {t_img_cube, t_float, 3, 0, 0, 0, 1, 0}); t_simg_cube = id(); put(types, OpTypeSampledImage, {t_simg_cube, t_img_cube});
      t_img_3d = id(); put(types, OpTypeImage, {t_img_3d, t_float, 2, 0, 0, 0, 1, 0}); t_simg_3d = id(); put(types, OpTypeSampledImage, {t_simg_3d, t_img_3d});
      const W ps_cube = id(); put(types, OpTypePointer, {ps_cube, 0, t_simg_cube}); const W ps_3d = id(); put(types, OpTypePointer, {ps_3d, 0, t_simg_3d}); t_i3 = id(); put(types, OpTypeVector, {t_i3, t_int, 3});
      for (size_t li = first_op; li < lines.size(); ++li) { const auto sp_ = lines[li].find("SAMP["); if (sp_ == std::string::npos) continue; std::string l_ = lines[li]; while (!l_.empty() && l_.back() == ' ') l_.pop_back();
        const auto cm_ = l_.rfind(','); if (cm_ == std::string::npos) continue; const std::string k_ = trim(l_.substr(cm_ + 1)); if (k_ == "CUBE") samp_dim[unsigned(std::stoul(l_.substr(sp_ + 5)))] = 1; else if (k_ == "3D") samp_dim[unsigned(std::stoul(l_.substr(sp_ + 5)))] = 2; }
      for (auto& [i, v] : samp_var) { const bool sh_ = shadow_samplers.count(i) != 0; const unsigned dm_ = samp_dim.count(i) ? samp_dim[i] : 0; v = id(); put(types, OpVariable, {sh_ ? ps_shadow : dm_ == 1 ? ps_cube : dm_ == 2 ? ps_3d : ps, v, 0}); put(decos, OpDecorate, {v, 34, 1}); put(decos, OpDecorate, {v, 33, (vertex ? 0u : 16u) + i}); }
    }
    W p_in_i4 = 0, p_in_u4 = 0;
    for (auto& in : ins) {
      const bool as_s = vertex && in.idx < 32 && ((in_sint >> in.idx) & 1U), as_u = vertex && in.idx < 32 && !as_s && ((in_uint >> in.idx) & 1U);
      if (as_s && !p_in_i4) { p_in_i4 = id(); put(types, OpTypePointer, {p_in_i4, 1, t_i4}); }
      if (as_u && !p_in_u4) { p_in_u4 = id(); put(types, OpTypePointer, {p_in_u4, 1, t_u4}); }
      const W g = id(); put(types, OpVariable, {as_s ? p_in_i4 : as_u ? p_in_u4 : p_in_f4, g, 1}); iface.push_back(g);
      if (vertex) put(decos, OpDecorate, {g, 30, in.idx});
      else if (in.sem == "POSITION") { put(decos, OpDecorate, {g, 11, 15}); fragcoord_var = g; }
      else {
        put(decos, OpDecorate, {g, 30, location(in.sem, in.sidx)}); io_locations.insert(location(in.sem, in.sidx));
        if (in.interp == "COLOR") has_color_in = true;
        if (in.interp == "CONSTANT" || (in.interp == "COLOR" && flat)) put(decos, OpDecorate, {g, 14});  // Flat
      }
      const W l = local("I" + std::to_string(in.idx), head); W f = id();
      if (as_s || as_u) { const W raw = id(); put(pre, OpLoad, {as_s ? t_i4 : t_u4, raw, g}); put(pre, as_s ? OpConvertSToF : OpConvertUToF, {t_f4, f, raw}); }
      else put(pre, OpLoad, {t_f4, f, g});
      if (!vertex && in.sem == "POSITION" && (alto_en >= 0 || centro_entero)) {
        W x = id(), y = id(); put(pre, OpCompositeExtract, {t_float, x, f, 0}); put(pre, OpCompositeExtract, {t_float, y, f, 1});
        if (alto_en >= 0) { W p = id(); put(pre, OpAccessChain, {p_ubo_u4, p, ubo, cu(0), cu(unsigned(alto_en))}); W v = id(); put(pre, OpLoad, {t_u4, v, p}); W vf = id(); put(pre, OpBitcast, {t_f4, vf, v}); W h = id(); put(pre, OpCompositeExtract, {t_float, h, vf, 0}); W r = id(); put(pre, OpFSub, {t_float, r, h, y}); y = r; }
        if (centro_entero) { W a = id(), b = id(); put(pre, OpFSub, {t_float, a, x, c_half}); put(pre, OpFSub, {t_float, b, y, c_half}); x = a; y = b; }
        W g1 = id(), g2 = id(); put(pre, OpCompositeInsert, {t_f4, g1, x, f, 0}); put(pre, OpCompositeInsert, {t_f4, g2, y, g1, 1}); f = g2;
      }
      if (!vertex && twoside && in.sem == "COLOR") {
        const W gb = id(); put(types, OpVariable, {p_in_f4, gb, 1}); iface.push_back(gb); put(decos, OpDecorate, {gb, 30, location("BCOLOR", in.sidx)}); io_locations.insert(location("BCOLOR", in.sidx)); if (flat) put(decos, OpDecorate, {gb, 14});
        if (!front_facing) { const W p_in_b = id(); put(types, OpTypePointer, {p_in_b, 1, t_bool}); front_facing = id(); put(types, OpVariable, {p_in_b, front_facing, 1}); iface.push_back(front_facing); put(decos, OpDecorate, {front_facing, 11, 17}); }
        W fb = id(); put(pre, OpLoad, {t_f4, fb, gb}); W ff = id(); put(pre, OpLoad, {t_bool, ff, front_facing}); W b4 = id(); put(pre, OpCompositeConstruct, {t_b4, b4, ff, ff, ff, ff});
        W sel = id(); put(pre, OpSelect, {t_f4, sel, b4, f, fb}); f = sel;
      }
      W u = id(); put(pre, OpBitcast, {t_u4, u, f}); put(pre, OpStore, {l, u});
    }
    if (!vertex && stipple) {  // punto apagado en la rejilla = no se pinta
      if (!fragcoord_var) { fragcoord_var = id(); put(types, OpVariable, {p_in_f4, fragcoord_var, 1}); iface.push_back(fragcoord_var); put(decos, OpDecorate, {fragcoord_var, 11, 15}); }
      const W arr = id(); put(types, OpTypeArray, {arr, t_uint, cu(32)}); put(decos, OpDecorate, {arr, 6, 4}); const W st = id(); put(types, OpTypeStruct, {st, arr}); put(decos, OpDecorate, {st, 2}); put(decos, OpMemberDecorate, {st, 0, 35, stipple_at});
      const W pst = id(); put(types, OpTypePointer, {pst, 9, st}); const W pc = id(); put(types, OpVariable, {pst, pc, 9}); const W p_u = id(); put(types, OpTypePointer, {p_u, 9, t_uint});
      W fc = id(); put(pre, OpLoad, {t_f4, fc, fragcoord_var}); W fx = id(), fy = id(); put(pre, OpCompositeExtract, {t_float, fx, fc, 0}); put(pre, OpCompositeExtract, {t_float, fy, fc, 1});
      W ux = id(), uy = id(); put(pre, OpConvertFToU, {t_uint, ux, fx}); put(pre, OpConvertFToU, {t_uint, uy, fy}); W xm = id(), ym = id(); put(pre, OpBitwiseAnd, {t_uint, xm, ux, cu(31)}); put(pre, OpBitwiseAnd, {t_uint, ym, uy, cu(31)});
      W rp = id(); put(pre, OpAccessChain, {p_u, rp, pc, c_u0, ym}); W row = id(); put(pre, OpLoad, {t_uint, row, rp}); W xb = id(); put(pre, 198 /*OpBitwiseXor*/, {t_uint, xb, xm, cu(31)}); W sh = id(); put(pre, OpShiftRightLogical, {t_uint, sh, row, xb}); W bit = id(); put(pre, OpBitwiseAnd, {t_uint, bit, sh, cu(1)});
      W off = id(); put(pre, OpIEqual, {t_bool, off, bit, c_u0}); const W kill_l = id(), go = id(); put(pre, OpSelectionMerge, {go, 0}); put(pre, OpBranchConditional, {off, kill_l, go}); put(pre, OpLabel, {kill_l}); put(pre, OpKill, std::initializer_list<W>{}); put(pre, OpLabel, {go});
    }
    for (auto& o : outs) {
      const W g = id(); put(types, OpVariable, {p_out_f4, g, 3}); iface.push_back(g);
      if (vertex && o.sem == "POSITION") { put(decos, OpDecorate, {g, 11, 0}); position_out = g; }
      else if (vertex && o.sem == "CLIPVERTEX") { put(decos, OpDecorate, {g, 30, 29}); clipvertex_pending = true; }
      else if (vertex && o.sem == "PSIZE") { put(decos, OpDecorate, {g, 30, 30}); writes_psize = true; psize_local = 0; psize_pending = true; }
      else if (vertex) { put(decos, OpDecorate, {g, 30, location(o.sem, o.sidx)}); io_locations.insert(location(o.sem, o.sidx)); }
      else if (o.sem == "COLOR") put(decos, OpDecorate, {g, 30, o.sidx});
      else if (o.sem == "POSITION") {  // el sombreador escribe su propia profundidad
        iface.pop_back(); const W p_out_f = id(); put(types, OpTypePointer, {p_out_f, 3, t_float}); depth_out = id(); put(types, OpVariable, {p_out_f, depth_out, 3}); iface.push_back(depth_out); put(decos, OpDecorate, {depth_out, 11, 22});
        depth_local = local("O" + std::to_string(o.idx), head); put(pre, OpStore, {depth_local, c_zero4}); continue;
      }
      else throw std::runtime_error("salida sin regla: " + o.sem);
      const W l = local("O" + std::to_string(o.idx), head); put(pre, OpStore, {l, c_zero4});
      if (!vertex && o.sem == "COLOR" && o.sidx == 0) color0_local = l;
      if (psize_pending) { psize_local = l; psize_pending = false; }
      if (clipvertex_pending) { clipvertex_local = l; clipvertex_pending = false; }
      out_pairs.push_back({l, g});
    }
    for (auto& [i, sem] : svs) {
      const W p_in_int = id(); put(types, OpTypePointer, {p_in_int, 1, t_int}); const W g = id(); put(types, OpVariable, {p_in_int, g, 1}); iface.push_back(g);
      put(decos, OpDecorate, {g, 11, sem == "VERTEXID" ? 42u : sem == "INSTANCEID" ? 43u : 42u});
      const W l = local("S" + std::to_string(i), head); W v = id(); put(pre, OpLoad, {t_int, v, g}); W u = id(); put(pre, OpBitcast, {t_uint, u, v});
      W c = id(); put(pre, OpCompositeConstruct, {t_u4, c, u, u, u, u}); put(pre, OpStore, {l, c});
    }
    if (vertex && emit_point_size) {
      const W p_out_f = id(); put(types, OpTypePointer, {p_out_f, 3, t_float}); psize_out = id(); put(types, OpVariable, {p_out_f, psize_out, 3}); iface.push_back(psize_out); put(decos, OpDecorate, {psize_out, 11, 1});
    }
    if (vertex && clip_mask) {
      unsigned n = 0; for (unsigned i = 0; i < 8; ++i) if (clip_mask & (1u << i)) n = i + 1;
      put(caps, OpCapability, {32});  // ClipDistance
      const W arr = id(); put(types, OpTypeArray, {arr, t_float, cu(n)}); const W p_arr = id(); put(types, OpTypePointer, {p_arr, 3, arr}); clip_out = id(); put(types, OpVariable, {p_arr, clip_out, 3}); iface.push_back(clip_out); put(decos, OpDecorate, {clip_out, 11, 3});
      p_out_float = id(); put(types, OpTypePointer, {p_out_float, 3, t_float});
      const W parr = id(); put(types, OpTypeArray, {parr, t_f4, cu(8)}); put(decos, OpDecorate, {parr, 6, 16}); const W pst = id(); put(types, OpTypeStruct, {pst, parr}); put(decos, OpDecorate, {pst, 2}); put(decos, OpMemberDecorate, {pst, 0, 35, 0});
      const W ppst = id(); put(types, OpTypePointer, {ppst, 9, pst}); clip_pc = id(); put(types, OpVariable, {ppst, clip_pc, 9}); p_pc_f4 = id(); put(types, OpTypePointer, {p_pc_f4, 9, t_f4});
    }
    if (vertex) for (unsigned loc : fill) if (!io_locations.count(loc)) { const W g = id(); put(types, OpVariable, {p_out_f4, g, 3}); iface.push_back(g); put(decos, OpDecorate, {g, 30, loc}); fill_outs.push_back(g); }
    for (auto& [i, v] : imms) { const W c = id(); put(types, OpConstantComposite, {t_u4, c, cu(v[0]), cu(v[1]), cu(v[2]), cu(v[3])}); vars["M" + std::to_string(i)] = c; }
    for (unsigned i = 0; i < temps; ++i) { const W l = local("T" + std::to_string(i), head); put(pre, OpStore, {l, c_zero4}); }
    for (unsigned i : addrs) { const W l = local("A" + std::to_string(i), head); put(pre, OpStore, {l, c_zero4}); }

    // 3) operaciones
    struct Block { bool loop; W other, merge; bool has_else; W header, cont; }; std::vector<Block> stack;
    for (size_t li = first_op; li < lines.size(); ++li) {
      std::string s = lines[li]; const auto colon = s.find(':'); if (colon == std::string::npos) continue;
      s = s.substr(colon + 1); while (!s.empty() && s[0] == ' ') s.erase(s.begin());
      const auto tgt = s.rfind(" :"); if (tgt != std::string::npos && s.find_first_not_of("0123456789", tgt + 2) == std::string::npos) s = s.substr(0, tgt);
      const auto sp = s.find(' '); std::string op = s.substr(0, sp); saturate = op.size() > 4 && op.compare(op.size() - 4, 4, "_SAT") == 0; if (saturate) op.resize(op.size() - 4); const auto a = sp == std::string::npos ? std::vector<std::string>{} : split(s.substr(sp + 1));
      auto R = [&](size_t i) { return parse(a.at(i)); };
      if (op == "END") break;
      if (op == "UIF" || op == "IF") {
        live(); W c;
        if (op == "UIF") { W v = load_u(R(0)); W x = id(); put(fn, OpCompositeExtract, {t_uint, x, v, 0}); c = id(); put(fn, OpINotEqual, {t_bool, c, x, c_u0}); }
        else { W v = load_f(R(0)); W x = id(); put(fn, OpCompositeExtract, {t_float, x, v, 0}); W z = id(); put(fn, OpBitcast, {t_uint, z, x}); W m = id(); put(fn, OpBitwiseAnd, {t_uint, m, z, cu(0x7fffffffu)}); c = id(); put(fn, OpINotEqual, {t_bool, c, m, c_u0}); }
        const W then_l = id(), else_l = id(), merge_l = id();
        put(fn, OpSelectionMerge, {merge_l, 0}); put(fn, OpBranchConditional, {c, then_l, else_l}); label(then_l);
        stack.push_back({false, else_l, merge_l, false, 0, 0}); continue;
      }
      if (op == "ELSE") { auto& b = stack.back(); branch(b.merge); label(b.other); b.has_else = true; continue; }
      if (op == "ENDIF") { auto b = stack.back(); stack.pop_back(); branch(b.merge); if (!b.has_else) { label(b.other); branch(b.merge); } label(b.merge); continue; }
      if (op == "BGNLOOP") {
        live(); const W header = id(), body = id(), cont = id(), merge_l = id();
        branch(header); label(header); put(fn, OpLoopMerge, {merge_l, cont, 0}); put(fn, OpBranch, {body}); terminated = true; label(body);
        stack.push_back({true, 0, merge_l, false, header, cont}); continue;
      }
      if (op == "ENDLOOP") { auto b = stack.back(); stack.pop_back(); branch(b.cont); label(b.cont); branch(b.header); label(b.merge); continue; }
      if (op == "BRK" || op == "CONT") { live(); for (auto it = stack.rbegin(); it != stack.rend(); ++it) if (it->loop) { branch(op == "BRK" ? it->merge : it->cont); break; } continue; }
      live();
      auto fbin = [&](W code) { W o = id(); put(fn, code, {t_f4, o, load_f(R(1)), load_f(R(2))}); store_f(R(0), o); };
      auto fext = [&](W code, size_t n) { std::vector<W> v = {t_f4, id(), glsl, code}; for (size_t i = 1; i <= n; ++i) v.push_back(load_f(R(i))); put(fn, OpExtInst, v); store_f(R(0), v[1]); };
      auto fcmp = [&](W code) { W o = id(); put(fn, code, {t_b4, o, load_f(R(1)), load_f(R(2))}); store_u(R(0), mask(o)); };
      auto ucmp = [&](W code) { W o = id(); put(fn, code, {t_b4, o, load_u(R(1)), load_u(R(2))}); store_u(R(0), mask(o)); };
      auto icmp = [&](W code) { W o = id(); put(fn, code, {t_b4, o, load_i(R(1)), load_i(R(2))}); store_u(R(0), mask(o)); };
      auto ubin = [&](W code) { W o = id(); put(fn, code, {t_u4, o, load_u(R(1)), load_u(R(2))}); store_u(R(0), o); };
      if (op == "MOV") { const Reg r = R(1); if (r.neg || r.abs || saturate) store_f(R(0), load_f(r)); else store_u(R(0), load_u(r)); }
      else if (op == "MUL") fbin(OpFMul); else if (op == "ADD") fbin(OpFAdd); else if (op == "DIV") fbin(OpFDiv);
      else if (op == "MAX") fext(40, 2); else if (op == "MIN") fext(37, 2); else if (op == "FRC") fext(10, 1); else if (op == "FLR") fext(8, 1);
      else if (op == "ABS") fext(4, 1); else if (op == "SQRT") fext(31, 1);
      else if (op == "RSQ") { W v = load_f(R(1)); W x = id(); put(fn, OpCompositeExtract, {t_float, x, v, 0}); W q = id(); put(fn, OpExtInst, {t_float, q, glsl, 32, x}); W o = id(); put(fn, OpCompositeConstruct, {t_f4, o, q, q, q, q}); store_f(R(0), o); }
      else if (op == "RCP") { W o = id(); put(fn, OpFDiv, {t_f4, o, c_one4f, load_f(R(1))}); store_f(R(0), o); }
      else if (op == "LRP") { W o = id(); put(fn, OpExtInst, {t_f4, o, glsl, 46, load_f(R(3)), load_f(R(2)), load_f(R(1))}); store_f(R(0), o); }
      else if (op == "FSLT") fcmp(OpFOrdLessThan); else if (op == "FSGE") fcmp(OpFOrdGreaterThanEqual); else if (op == "FSEQ") fcmp(OpFOrdEqual); else if (op == "FSNE") fcmp(OpFUnordNotEqual);
      else if (op == "USEQ") ucmp(OpIEqual); else if (op == "USNE") ucmp(OpINotEqual); else if (op == "USLT") ucmp(OpULessThan); else if (op == "USGE") ucmp(OpUGreaterThanEqual);
      else if (op == "ISGE") icmp(OpSGreaterThanEqual); else if (op == "ISLT") icmp(OpSLessThan);
      else if (op == "UCMP") { W c = id(); put(fn, OpINotEqual, {t_b4, c, load_u(R(1)), c_zero4}); W o = id(); put(fn, OpSelect, {t_u4, o, c, load_u(R(2)), load_u(R(3))}); store_u(R(0), o); }
      else if (op == "NOT") { W o = id(); put(fn, OpNot, {t_u4, o, load_u(R(1))}); store_u(R(0), o); }
      else if (op == "AND") ubin(OpBitwiseAnd); else if (op == "OR") ubin(OpBitwiseOr); else if (op == "XOR") ubin(OpBitwiseXor);
      else if (op == "UADD") ubin(OpIAdd); else if (op == "UMUL") ubin(OpIMul); else if (op == "USHR") ubin(OpShiftRightLogical); else if (op == "SHL") ubin(OpShiftLeftLogical);
      else if (op == "ISHR") { W o = id(); put(fn, OpShiftRightArithmetic, {t_i4, o, load_i(R(1)), load_u(R(2))}); store_i(R(0), o); }
      else if (op == "I2F") { W o = id(); put(fn, OpConvertSToF, {t_f4, o, load_i(R(1))}); store_f(R(0), o); }
      else if (op == "U2F") { W o = id(); put(fn, OpConvertUToF, {t_f4, o, load_u(R(1))}); store_f(R(0), o); }
      else if (op == "F2I") { W o = id(); put(fn, OpConvertFToS, {t_i4, o, load_f(R(1))}); store_i(R(0), o); }
      else if (op == "F2U") { W o = id(); put(fn, OpConvertFToU, {t_u4, o, load_f(R(1))}); store_u(R(0), o); }
      else if (op == "UARL") store_u(R(0), load_u(R(1)));
      else if (op == "ARL") { W fl = id(); put(fn, OpExtInst, {t_f4, fl, glsl, 8, load_f(R(1))}); W o = id(); put(fn, OpConvertFToS, {t_i4, o, fl}); store_i(R(0), o); }
      else if (op == "SUB") fbin(OpFSub);
      else if (op == "MAD" || op == "FMA") { W m = id(); put(fn, OpFMul, {t_f4, m, load_f(R(1)), load_f(R(2))}); W o = id(); put(fn, OpFAdd, {t_f4, o, m, load_f(R(3))}); store_f(R(0), o); }
      else if (op == "UMAD") { W m = id(); put(fn, OpIMul, {t_u4, m, load_u(R(1)), load_u(R(2))}); W o = id(); put(fn, OpIAdd, {t_u4, o, m, load_u(R(3))}); store_u(R(0), o); }
      else if (op == "DP2" || op == "DP3" || op == "DP4" || op == "DPH") {
        W x = load_f(R(1)), y = load_f(R(2)); W d;
        if (op == "DP4") { d = id(); put(fn, OpDot, {t_float, d, x, y}); }
        else if (op == "DPH") { W x3 = id(); put(fn, OpVectorShuffle, {t_f4, x3, x, c_one4f, 0, 1, 2, 7}); d = id(); put(fn, OpDot, {t_float, d, x3, y}); }
        else { const W t = op == "DP2" ? t_f2 : t_f3; W x3 = id(), y3 = id();
          if (op == "DP2") { put(fn, OpVectorShuffle, {t, x3, x, x, 0, 1}); put(fn, OpVectorShuffle, {t, y3, y, y, 0, 1}); }
          else { put(fn, OpVectorShuffle, {t, x3, x, x, 0, 1, 2}); put(fn, OpVectorShuffle, {t, y3, y, y, 0, 1, 2}); }
          d = id(); put(fn, OpDot, {t_float, d, x3, y3}); }
        W o = id(); put(fn, OpCompositeConstruct, {t_f4, o, d, d, d, d}); store_f(R(0), o);
      }
      else if (op == "SLT" || op == "SGE" || op == "SEQ" || op == "SGT" || op == "SLE" || op == "SNE") {
        const W code = op == "SLT" ? W(OpFOrdLessThan) : op == "SGE" ? W(OpFOrdGreaterThanEqual) : op == "SEQ" ? W(OpFOrdEqual) : op == "SGT" ? W(OpFOrdGreaterThan) : op == "SLE" ? W(OpFOrdLessThanEqual) : W(OpFUnordNotEqual);
        W c = id(); put(fn, code, {t_b4, c, load_f(R(1)), load_f(R(2))}); W o = id(); put(fn, OpSelect, {t_f4, o, c, c_one4f, c_zero4f}); store_f(R(0), o);
      }
      else if (op == "CMP") { W c = id(); put(fn, OpFOrdLessThan, {t_b4, c, load_f(R(1)), c_zero4f}); W o = id(); put(fn, OpSelect, {t_f4, o, c, load_f(R(2)), load_f(R(3))}); store_f(R(0), o); }
      else if (op == "EX2") fext(29, 1); else if (op == "LG2") fext(30, 1); else if (op == "POW") fext(26, 2);
      else if (op == "COS") fext(14, 1); else if (op == "SIN") fext(13, 1); else if (op == "CEIL") fext(9, 1); else if (op == "ROUND") fext(2, 1);
      else if (op == "TRUNC") fext(3, 1); else if (op == "SSG") fext(6, 1);
      else if (op == "DDX" || op == "DDY" || op == "DDX_FINE" || op == "DDY_FINE") {
        if (vertex) throw std::runtime_error("derivada fuera del sombreador de puntos");
        const bool fine = op.size() > 3; if (fine) need_deriv = true;
        W o = id(); put(fn, op[2] == 'X' ? (fine ? W(OpDPdxFine) : W(OpDPdx)) : (fine ? W(OpDPdyFine) : W(OpDPdy)), {t_f4, o, load_f(R(1))}); store_f(R(0), o);
      }
      else if (op == "DST") { W x = load_f(R(1)), y = load_f(R(2)); W m = id(); put(fn, OpFMul, {t_f4, m, x, y}); W t = id(); put(fn, OpVectorShuffle, {t_f4, t, m, x, 1, 1, 6, 6}); W t2 = id(); put(fn, OpVectorShuffle, {t_f4, t2, t, y, 0, 1, 2, 7}); W o = id(); put(fn, OpVectorShuffle, {t_f4, o, t2, c_one4f, 4, 1, 2, 3}); store_f(R(0), o); }
      else if (op == "XPD") { W x = load_f(R(1)), y = load_f(R(2)); W x3 = id(), y3 = id(); put(fn, OpVectorShuffle, {t_f3, x3, x, x, 0, 1, 2}); put(fn, OpVectorShuffle, {t_f3, y3, y, y, 0, 1, 2}); W cr = id(); put(fn, OpExtInst, {t_f3, cr, glsl, 68, x3, y3}); W o = id(); put(fn, OpVectorShuffle, {t_f4, o, cr, c_one4f, 0, 1, 2, 3}); store_f(R(0), o); }
      else if (op == "LIT") {
        W v = load_f(R(1)); W x = id(), y = id(), w = id(); put(fn, OpCompositeExtract, {t_float, x, v, 0}); put(fn, OpCompositeExtract, {t_float, y, v, 1}); put(fn, OpCompositeExtract, {t_float, w, v, 3});
        W mx = id(); put(fn, OpExtInst, {t_float, mx, glsl, 40, x, c_f0}); W my = id(); put(fn, OpExtInst, {t_float, my, glsl, 40, y, c_f0});
        W lo = id(), hi = id(); put(types, OpConstant, {t_float, lo, 0xc3000000u}); put(types, OpConstant, {t_float, hi, 0x43000000u});
        W cw = id(); put(fn, OpExtInst, {t_float, cw, glsl, 43, w, lo, hi}); W pw = id(); put(fn, OpExtInst, {t_float, pw, glsl, 26, my, cw});
        W st = id(); put(fn, OpExtInst, {t_float, st, glsl, 48, c_f0, x}); W z = id(); put(fn, OpFMul, {t_float, z, st, pw});
        W o = id(); put(fn, OpCompositeConstruct, {t_f4, o, c_f1, mx, z, c_f1}); store_f(R(0), o);
      }
      else if (op == "KILL") { if (vertex) throw std::runtime_error("KILL fuera del sombreador de puntos"); put(fn, OpKill, std::initializer_list<W>{}); terminated = true; }
      else if (op == "KILL_IF") {
        if (vertex) throw std::runtime_error("KILL_IF fuera del sombreador de puntos");
        W c = id(); put(fn, OpFOrdLessThan, {t_b4, c, load_f(R(0)), c_zero4f}); W any = id(); put(fn, OpAny, {t_bool, any, c});
        const W kill_l = id(), go = id(); put(fn, OpSelectionMerge, {go, 0}); put(fn, OpBranchConditional, {any, kill_l, go}); label(kill_l); put(fn, OpKill, std::initializer_list<W>{}); label(go);
      }
      else if (op == "RET") { copy_outputs(fn); put(fn, OpReturn, std::initializer_list<W>{}); terminated = true; }
      else if (op == "NOP") {}
      else if (op == "IDIV") { W o = id(); put(fn, OpSDiv, {t_i4, o, load_i(R(1)), load_i(R(2))}); store_i(R(0), o); }
      else if (op == "MOD") { W o = id(); put(fn, OpSRem, {t_i4, o, load_i(R(1)), load_i(R(2))}); store_i(R(0), o); }
      else if (op == "UDIV") ubin(OpUDiv); else if (op == "UMOD") ubin(OpUMod);
      else if (op == "IMAX" || op == "IMIN") { W o = id(); put(fn, OpExtInst, {t_i4, o, glsl, op == "IMAX" ? 42u : 39u, load_i(R(1)), load_i(R(2))}); store_i(R(0), o); }
      else if (op == "UMAX" || op == "UMIN") { W o = id(); put(fn, OpExtInst, {t_u4, o, glsl, op == "UMAX" ? 41u : 38u, load_u(R(1)), load_u(R(2))}); store_u(R(0), o); }
      else if (op == "INEG") { W o = id(); put(fn, OpSNegate, {t_i4, o, load_i(R(1))}); store_i(R(0), o); }
      else if (op == "IABS" || op == "ISSG") { W o = id(); put(fn, OpExtInst, {t_i4, o, glsl, op == "IABS" ? 5u : 7u, load_i(R(1))}); store_i(R(0), o); }
      else if (op == "BREV") { W o = id(); put(fn, OpBitReverse, {t_u4, o, load_u(R(1))}); store_u(R(0), o); }
      else if (op == "POPC") { W o = id(); put(fn, OpBitCount, {t_u4, o, load_u(R(1))}); store_u(R(0), o); }
      else if (op == "LSB" || op == "UMSB") { W o = id(); put(fn, OpExtInst, {t_i4, o, glsl, op == "LSB" ? 73u : 75u, load_u(R(1))}); store_i(R(0), o); }
      else if (op == "IMSB") { W o = id(); put(fn, OpExtInst, {t_i4, o, glsl, 74, load_i(R(1))}); store_i(R(0), o); }
      else if (op == "ARR") { W r = id(); put(fn, OpExtInst, {t_f4, r, glsl, 2, load_f(R(1))}); W o = id(); put(fn, OpConvertFToS, {t_i4, o, r}); store_i(R(0), o); }
      else if (op == "TEX" || op == "TXP" || op == "TXB" || op == "TXL" || op == "TXF" || op == "TXQ") {
        // Familia de texturas. El último dato dice la clase: 1D, 2D, RECT (medidas en puntos), SHADOW* (compara profundidad).
        const Reg sr = R(2); auto it = samp_var.find(sr.idx); if (it == samp_var.end()) throw std::runtime_error("muestreador sin declarar");
        const std::string kind = a.size() > 3 ? trim(a[3]) : "2D";
        const bool shadow = kind.rfind("SHADOW", 0) == 0; const std::string base = shadow ? kind.substr(6) : kind;
        const unsigned dimk = base == "CUBE" ? 1u : base == "3D" ? 2u : 0u;
        if ((base != "1D" && base != "2D" && base != "RECT" && !dimk) || (dimk && shadow)) throw std::runtime_error("textura sin regla: " + kind);
        if (dimk != (samp_dim.count(sr.idx) ? samp_dim[sr.idx] : 0u) || (shadow != (shadow_samplers.count(sr.idx) != 0))) throw std::runtime_error("un muestreador usado con dos clases de textura");
        const W t_si = shadow ? t_simg_shadow : dimk == 1 ? t_simg_cube : dimk == 2 ? t_simg_3d : t_simg, t_im = shadow ? t_img_shadow : dimk == 1 ? t_img_cube : dimk == 2 ? t_img_3d : t_img;
        W si = id(); put(fn, OpLoad, {t_si, si, it->second});
        if (op == "TXQ") {
          need_query = true; W im = id(); put(fn, OpImage, {t_im, im, si}); W lod = id(); { W v = load_i(R(1)); put(fn, OpCompositeExtract, {t_int, lod, v, 0}); }
          W sz = id(); put(fn, OpImageQuerySizeLod, {dimk == 2 ? t_i3 : t_i2, sz, im, lod}); W x = id(), y = id(); put(fn, OpCompositeExtract, {t_int, x, sz, 0}); put(fn, OpCompositeExtract, {t_int, y, sz, 1});
          W one = id(); put(fn, OpBitcast, {t_int, one, cu(1)}); W z = one; if (dimk == 2) { z = id(); put(fn, OpCompositeExtract, {t_int, z, sz, 2}); }
          W o = id(); put(fn, OpCompositeConstruct, {t_i4, o, x, y, z, one}); store_i(R(0), o);
        } else if (op == "TXF") {
          W v = load_i(R(1)); W lod = id(); put(fn, OpCompositeExtract, {t_int, lod, v, 3}); W c2 = id();
          if (base == "1D") { W x = id(); put(fn, OpCompositeExtract, {t_int, x, v, 0}); W zero = id(); put(fn, OpBitcast, {t_int, zero, c_u0}); put(fn, OpCompositeConstruct, {t_i2, c2, x, zero}); }
          else if (dimk == 2) put(fn, OpVectorShuffle, {t_i3, c2, v, v, 0, 1, 2});
          else if (dimk == 1) throw std::runtime_error("TXF sobre un cubo");
          else put(fn, OpVectorShuffle, {t_i2, c2, v, v, 0, 1});
          W im = id(); put(fn, OpImage, {t_im, im, si}); W o = id(); put(fn, OpImageFetch, {t_f4, o, im, c2, 2, lod}); store_f(R(0), o);
        } else {
          W cf = load_f(R(1)); W w = id(); put(fn, OpCompositeExtract, {t_float, w, cf, 3});
          if (op == "TXP") { W w4 = id(); put(fn, OpCompositeConstruct, {t_f4, w4, w, w, w, w}); W d = id(); put(fn, OpFDiv, {t_f4, d, cf, w4}); cf = d; }
          W c2 = id();
          if (base == "1D") { W x = id(); put(fn, OpCompositeExtract, {t_float, x, cf, 0}); put(fn, OpCompositeConstruct, {t_f2, c2, x, c_half}); }
          else if (dimk) put(fn, OpVectorShuffle, {t_f3, c2, cf, cf, 0, 1, 2});
          else put(fn, OpVectorShuffle, {t_f2, c2, cf, cf, 0, 1});
          if (base == "RECT") {  // medidas en puntos -> de 0 a 1
            need_query = true; W im = id(); put(fn, OpImage, {t_im, im, si}); W zero = id(); put(fn, OpBitcast, {t_int, zero, c_u0});
            W sz = id(); put(fn, OpImageQuerySizeLod, {t_i2, sz, im, zero}); W szf = id(); put(fn, OpConvertSToF, {t_f2, szf, sz}); W n = id(); put(fn, OpFDiv, {t_f2, n, c2, szf}); c2 = n;
          }
          W o = id();
          if (shadow) {
            W ref = id(); put(fn, OpCompositeExtract, {t_float, ref, cf, 2}); W d = id();
            if (vertex || op == "TXL") put(fn, OpImageSampleDrefExplicitLod, {t_float, d, si, c2, ref, 2, op == "TXL" ? w : c_f0});
            else if (op == "TXB") put(fn, OpImageSampleDrefImplicitLod, {t_float, d, si, c2, ref, 1, w});
            else put(fn, OpImageSampleDrefImplicitLod, {t_float, d, si, c2, ref});
            put(fn, OpCompositeConstruct, {t_f4, o, d, d, d, c_f1});
          }
          else if (op == "TXL" || (vertex && op != "TXB")) put(fn, OpImageSampleExplicitLod, {t_f4, o, si, c2, 2, op == "TXL" ? w : c_f0});
          else if (op == "TXB") { if (vertex) throw std::runtime_error("TXB fuera del sombreador de puntos"); put(fn, OpImageSampleImplicitLod, {t_f4, o, si, c2, 1, w}); }
          else put(fn, OpImageSampleImplicitLod, {t_f4, o, si, c2});
          store_f(R(0), o);
        }
      } else throw std::runtime_error("operacion sin regla: " + op);
    }
    // 4) módulo
    { std::vector<W> a = {vertex ? 0u : 4u, main_fn}; const char n[] = "main"; std::vector<W> sv((sizeof n + 3) / 4, 0); std::memcpy(sv.data(), n, sizeof n); a.insert(a.end(), sv.begin(), sv.end()); a.insert(a.end(), iface.begin(), iface.end()); put(entry, OpEntryPoint, a); }
    if (!vertex) put(modes, OpExecutionMode, {main_fn, 7});
    if (depth_out) put(modes, OpExecutionMode, {main_fn, 12});
    Shader out; out.vertex = vertex; out.consts = consts; out.alto_en = alto_en; out.color_in = has_color_in; out.text = text; out.shadow = shadow_samplers; out.dims = samp_dim; out.locations = io_locations; out.writes_psize = writes_psize; if (vertex) for (auto& in : ins) out.inputs.insert(in.idx); for (auto& [i, v] : samp_var) out.samplers.insert(i);
    std::vector<W> body; put(body, OpFunction, {t_void, main_fn, 0, t_fnv}); put(body, OpLabel, {id()});
    body.insert(body.end(), head.begin(), head.end()); body.insert(body.end(), pre.begin(), pre.end()); body.insert(body.end(), fn.begin(), fn.end());
    if (terminated) put(body, OpLabel, {id()});
    copy_outputs(post); body.insert(body.end(), post.begin(), post.end()); put(body, OpReturn, std::initializer_list<W>{}); put(body, OpFunctionEnd, std::initializer_list<W>{});
    if (need_query) put(caps, OpCapability, {50}); if (need_deriv) put(caps, OpCapability, {51});
    out.spirv = {0x07230203u, 0x00010000u, 0x4d58474cu, next, 0};
    for (auto* sec : {&caps, &ext, &mem, &entry, &modes, &decos, &types, &body}) out.spirv.insert(out.spirv.end(), sec->begin(), sec->end());
    return out;
  }
};
}  // namespace mundox_gl
