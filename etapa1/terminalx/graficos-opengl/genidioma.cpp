extern "C" {
#include "/home/claude/work/virgl/virglrenderer-1.0.0/src/virgl_hw.h"
#include "/home/claude/work/virgl/virglrenderer-1.0.0/src/virgl_protocol.h"
}
#include <cstdio>
#include <cstring>
#include <vector>
int main() {
  std::printf("// Idioma con el que Linux le habla OpenGL a la tarjeta (virgl): tabla propia de Mundo X.\n// Solo los numeros de las palabras que el motor usa y la hoja de capacidades que la tarjeta anuncia.\n#pragma once\n#include <cstdint>\n\nenum : std::uint32_t {\n");
#define P(n) std::printf("  " #n " = %u,\n", unsigned(n));
  P(VIRGL_CCMD_CREATE_OBJECT) P(VIRGL_CCMD_BIND_OBJECT) P(VIRGL_CCMD_DESTROY_OBJECT) P(VIRGL_CCMD_SET_VIEWPORT_STATE) P(VIRGL_CCMD_SET_FRAMEBUFFER_STATE) P(VIRGL_CCMD_SET_VERTEX_BUFFERS)
  P(VIRGL_CCMD_DRAW_VBO) P(VIRGL_CCMD_SET_INDEX_BUFFER) P(VIRGL_CCMD_SET_CONSTANT_BUFFER) P(VIRGL_CCMD_SET_BLEND_COLOR) P(VIRGL_CCMD_SET_SCISSOR_STATE) P(VIRGL_CCMD_SET_SAMPLER_VIEWS)
  P(VIRGL_CCMD_BIND_SAMPLER_STATES) P(VIRGL_CCMD_BIND_SHADER)
  P(VIRGL_OBJECT_BLEND) P(VIRGL_OBJECT_RASTERIZER) P(VIRGL_OBJECT_SHADER) P(VIRGL_OBJECT_VERTEX_ELEMENTS) P(VIRGL_OBJECT_SAMPLER_VIEW) P(VIRGL_OBJECT_SAMPLER_STATE) P(VIRGL_OBJECT_SURFACE)
  P(VIRGL_FORMAT_B8G8R8A8_UNORM) P(VIRGL_FORMAT_B8G8R8X8_UNORM) P(VIRGL_FORMAT_R8_UNORM) P(VIRGL_FORMAT_R8G8B8A8_UNORM) P(VIRGL_FORMAT_R8_UINT) P(VIRGL_FORMAT_R32_FLOAT) P(VIRGL_FORMAT_R32G32_FLOAT)
  P(VIRGL_FORMAT_R32G32B32_FLOAT) P(VIRGL_FORMAT_R32G32B32A32_FLOAT) P(VIRGL_FORMAT_R16G16_SSCALED) P(VIRGL_FORMAT_R16G16_USCALED) P(VIRGL_FORMAT_R16G16B16A16_SSCALED)
  P(VIRGL_FORMAT_A8R8G8B8_UNORM) P(VIRGL_FORMAT_X8R8G8B8_UNORM) P(VIRGL_FORMAT_L8_UNORM) P(VIRGL_FORMAT_A8_UNORM) P(VIRGL_FORMAT_I8_UNORM) P(VIRGL_FORMAT_L8A8_UNORM) P(VIRGL_FORMAT_Z16_UNORM) P(VIRGL_FORMAT_Z32_UNORM) P(VIRGL_FORMAT_Z32_FLOAT) P(VIRGL_FORMAT_Z24_UNORM_S8_UINT) P(VIRGL_FORMAT_S8_UINT_Z24_UNORM) P(VIRGL_FORMAT_Z24X8_UNORM) P(VIRGL_FORMAT_X8Z24_UNORM) P(VIRGL_FORMAT_R16_FLOAT) P(VIRGL_FORMAT_R16G16_FLOAT) P(VIRGL_FORMAT_R16G16B16A16_FLOAT) P(VIRGL_FORMAT_R8G8_UNORM) P(VIRGL_FORMAT_R8G8B8X8_UNORM) P(VIRGL_FORMAT_R8G8B8A8_SRGB) P(VIRGL_FORMAT_B8G8R8A8_SRGB) P(VIRGL_FORMAT_B8G8R8X8_SRGB) P(VIRGL_FORMAT_R16G16_UNORM) P(VIRGL_FORMAT_R16G16B16A16_UNORM) P(VIRGL_FORMAT_R16G16B16_SSCALED) P(VIRGL_FORMAT_R16_SSCALED) P(VIRGL_FORMAT_R8G8B8A8_USCALED) P(VIRGL_FORMAT_R8G8B8A8_SSCALED) P(VIRGL_FORMAT_R8G8B8A8_SNORM) P(VIRGL_FORMAT_R16G16B16A16_SNORM) P(VIRGL_FORMAT_R16G16_SNORM) P(VIRGL_FORMAT_R32_UINT) P(VIRGL_FORMAT_R32_SINT) P(VIRGL_FORMAT_R32G32B32A32_UINT) P(VIRGL_FORMAT_R32G32B32A32_SINT) P(VIRGL_FORMAT_R32G32_SINT)
  P(VIRGL_CCMD_CLEAR) P(VIRGL_CCMD_RESOURCE_INLINE_WRITE) P(VIRGL_CCMD_BLIT) P(VIRGL_CCMD_RESOURCE_COPY_REGION) P(VIRGL_OBJECT_DSA) P(VIRGL_CCMD_SET_STENCIL_REF) P(VIRGL_CCMD_SET_UNIFORM_BUFFER) P(VIRGL_CCMD_SET_CLIP_STATE) P(VIRGL_CCMD_SET_POLYGON_STIPPLE) P(VIRGL_CCMD_BEGIN_QUERY) P(VIRGL_CCMD_END_QUERY) P(VIRGL_CCMD_GET_QUERY_RESULT) P(VIRGL_CCMD_SET_SAMPLE_MASK) P(VIRGL_CCMD_SET_MIN_SAMPLES) P(VIRGL_CCMD_CLEAR_TEXTURE) P(VIRGL_CCMD_SET_STREAMOUT_TARGETS) P(VIRGL_CCMD_SET_RENDER_CONDITION) P(VIRGL_OBJECT_QUERY) P(VIRGL_OBJECT_STREAMOUT_TARGET)
  std::printf("};\n\n");
  virgl_caps_v2 c{}; auto& a = c.v1; a.max_version = 2;
  // La hoja dice SOLO lo que el motor sabe hacer: lo demás Linux lo convierte antes de mandarlo.
  auto set = [](virgl_supported_format_mask& m, std::initializer_list<unsigned> fs) { for (unsigned f : fs) m.bitmask[f / 32] |= 1u << (f % 32); };
  set(a.sampler, {VIRGL_FORMAT_B8G8R8A8_UNORM, VIRGL_FORMAT_B8G8R8X8_UNORM, VIRGL_FORMAT_R8G8B8A8_UNORM, VIRGL_FORMAT_R8G8B8X8_UNORM, VIRGL_FORMAT_B8G8R8A8_SRGB, VIRGL_FORMAT_B8G8R8X8_SRGB, VIRGL_FORMAT_R8G8B8A8_SRGB,
                  VIRGL_FORMAT_R8_UNORM, VIRGL_FORMAT_R8G8_UNORM, VIRGL_FORMAT_R8_UINT, VIRGL_FORMAT_R16_FLOAT, VIRGL_FORMAT_R16G16_FLOAT, VIRGL_FORMAT_R16G16B16A16_FLOAT, VIRGL_FORMAT_R32_FLOAT, VIRGL_FORMAT_R32G32_FLOAT,
                  VIRGL_FORMAT_R32G32B32A32_FLOAT, VIRGL_FORMAT_Z16_UNORM, VIRGL_FORMAT_Z24_UNORM_S8_UINT, VIRGL_FORMAT_Z24X8_UNORM, VIRGL_FORMAT_Z32_FLOAT});
  set(a.render, {VIRGL_FORMAT_B8G8R8A8_UNORM, VIRGL_FORMAT_B8G8R8X8_UNORM, VIRGL_FORMAT_R8G8B8A8_UNORM, VIRGL_FORMAT_R8G8B8X8_UNORM, VIRGL_FORMAT_B8G8R8A8_SRGB, VIRGL_FORMAT_B8G8R8X8_SRGB, VIRGL_FORMAT_R8G8B8A8_SRGB,
                 VIRGL_FORMAT_R8_UNORM, VIRGL_FORMAT_R8G8_UNORM, VIRGL_FORMAT_R16G16B16A16_FLOAT});
  set(a.depthstencil, {VIRGL_FORMAT_Z16_UNORM, VIRGL_FORMAT_Z24_UNORM_S8_UINT, VIRGL_FORMAT_Z24X8_UNORM, VIRGL_FORMAT_Z32_FLOAT});
  set(a.vertexbuffer, {VIRGL_FORMAT_R32_FLOAT, VIRGL_FORMAT_R32G32_FLOAT, VIRGL_FORMAT_R32G32B32_FLOAT, VIRGL_FORMAT_R32G32B32A32_FLOAT, VIRGL_FORMAT_R16_SSCALED, VIRGL_FORMAT_R16G16_SSCALED, VIRGL_FORMAT_R16G16_USCALED,
                       VIRGL_FORMAT_R16G16B16_SSCALED, VIRGL_FORMAT_R16G16B16A16_SSCALED, VIRGL_FORMAT_R16G16_SNORM, VIRGL_FORMAT_R16G16B16A16_SNORM, VIRGL_FORMAT_R16G16_UNORM, VIRGL_FORMAT_R16G16B16A16_UNORM,
                       VIRGL_FORMAT_R8G8B8A8_UNORM, VIRGL_FORMAT_B8G8R8A8_UNORM, VIRGL_FORMAT_R8G8B8A8_USCALED, VIRGL_FORMAT_R8G8B8A8_SSCALED, VIRGL_FORMAT_R8G8B8A8_SNORM, VIRGL_FORMAT_R32_UINT, VIRGL_FORMAT_R32_SINT,
                       VIRGL_FORMAT_R32G32_SINT, VIRGL_FORMAT_R32G32B32A32_UINT, VIRGL_FORMAT_R32G32B32A32_SINT});
  // Interruptores: SOLO lo que el motor hace de verdad hoy (nivel OpenGL 2.1). Lo demás queda apagado para que los
  // programas no pidan cosas que saldrían mal; se irán encendiendo según se construyan.
  std::memset(&a.bset, 0, sizeof a.bset);
  a.bset.blend_eq_sep = 1; a.bset.occlusion_query = 1; a.bset.poly_stipple = 1; a.bset.vertex_element_instance_divisor = 1; a.bset.start_instance = 1;
  a.bset.depth_clip_disable = 1; a.bset.polygon_offset_clamp = 1; a.bset.fragment_coord_conventions = 1;
  a.glsl_level = 120; a.max_texture_array_layers = 0; a.max_streamout_buffers = 0; a.max_dual_source_render_targets = 0; a.max_render_targets = 1; a.max_samples = 1;
  a.prim_mask = 0x7bU;   // puntos, líneas, tira de líneas, triángulos, tira y abanico; el lazo de líneas lo convierte Linux
  c.max_texture_3d_size = 256; a.max_tbo_size = 0; a.max_uniform_blocks = 0; a.max_viewports = 1; a.max_texture_gather_components = 0;
  c.min_aliased_point_size = 1; c.max_aliased_point_size = 255; c.min_smooth_point_size = 1; c.max_smooth_point_size = 255;
  c.min_aliased_line_width = 1; c.max_aliased_line_width = 8; c.min_smooth_line_width = 1; c.max_smooth_line_width = 8;
  c.max_texture_lod_bias = 15; c.max_geom_output_vertices = 256; c.max_geom_total_output_components = 1024;
  c.max_vertex_outputs = 20; c.max_vertex_attribs = 16; c.min_texel_offset = -8; c.max_texel_offset = 7; c.min_texture_gather_offset = -8; c.max_texture_gather_offset = 7;
  c.texture_buffer_offset_alignment = 16; c.uniform_buffer_offset_alignment = 16; c.shader_buffer_offset_alignment = 16;
  c.max_vertex_attrib_stride = 2048; c.max_texture_2d_size = 8192; c.max_texture_cube_size = 8192;
  c.host_feature_check_version = 21; c.max_anisotropy = 1; c.max_texture_image_units = 8;
  for (auto& v : c.max_const_buffer_size) v = 65536; c.max_uniform_block_size = 65536;
  std::snprintf(c.renderer, sizeof c.renderer, "Mundo X");
  std::vector<unsigned char> b(sizeof c); std::memcpy(b.data(), &c, sizeof c);
  std::printf("namespace mundox_gl {\n// Hoja de capacidades que la tarjeta anuncia (version 1 = los primeros %zu bytes; version 2 = los %zu).\n// Se guarda comprimida por tramos: {cuantos, valor}.\ninline constexpr std::uint32_t kCapsV1 = %zu, kCapsV2 = %zu;\ninline constexpr std::uint16_t kCapsRuns[][2] = {", sizeof(virgl_caps_v1), sizeof c, sizeof(virgl_caps_v1), sizeof c);
  size_t n = 0; for (size_t i = 0; i < b.size();) { size_t j = i; while (j < b.size() && b[j] == b[i] && j - i < 60000) ++j; std::printf("%s{%zu,%u},", (n++ % 12) ? "" : "\n  ", j - i, unsigned(b[i])); i = j; }
  std::printf("\n};\n}  // namespace mundox_gl\n");
}
