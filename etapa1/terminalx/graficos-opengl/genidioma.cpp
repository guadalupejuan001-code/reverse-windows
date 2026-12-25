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
  std::printf("};\n\n");
  virgl_caps_v2 c{}; auto& a = c.v1; a.max_version = 2;
  for (auto* m : {&a.sampler, &a.render, &a.depthstencil, &a.vertexbuffer}) for (auto& w : m->bitmask) w = 0xffffffffU;
  std::memset(&a.bset, 0xff, sizeof a.bset); a.bset.has_fp64 = 0; a.bset.has_tessellation_shaders = 0;
  a.glsl_level = 330; a.max_texture_array_layers = 256; a.max_streamout_buffers = 4; a.max_dual_source_render_targets = 1; a.max_render_targets = 8; a.max_samples = 1;
  a.prim_mask = 0x7fU; a.max_tbo_size = 65536; a.max_uniform_blocks = 14; a.max_viewports = 1; a.max_texture_gather_components = 4;
  c.min_aliased_point_size = 1; c.max_aliased_point_size = 255; c.min_smooth_point_size = 1; c.max_smooth_point_size = 255;
  c.min_aliased_line_width = 1; c.max_aliased_line_width = 8; c.min_smooth_line_width = 1; c.max_smooth_line_width = 8;
  c.max_texture_lod_bias = 15; c.max_geom_output_vertices = 256; c.max_geom_total_output_components = 1024;
  c.max_vertex_outputs = 32; c.max_vertex_attribs = 16; c.min_texel_offset = -8; c.max_texel_offset = 7; c.min_texture_gather_offset = -8; c.max_texture_gather_offset = 7;
  c.texture_buffer_offset_alignment = 16; c.uniform_buffer_offset_alignment = 16; c.shader_buffer_offset_alignment = 16;
  c.max_vertex_attrib_stride = 2048; c.max_texture_2d_size = 8192; c.max_texture_3d_size = 2048; c.max_texture_cube_size = 8192;
  c.host_feature_check_version = 21; c.max_anisotropy = 16; c.max_texture_image_units = 32;
  for (auto& v : c.max_const_buffer_size) v = 65536; c.max_uniform_block_size = 65536;
  std::snprintf(c.renderer, sizeof c.renderer, "Mundo X");
  std::vector<unsigned char> b(sizeof c); std::memcpy(b.data(), &c, sizeof c);
  std::printf("namespace mundox_gl {\n// Hoja de capacidades que la tarjeta anuncia (version 1 = los primeros %zu bytes; version 2 = los %zu).\n// Se guarda comprimida por tramos: {cuantos, valor}.\ninline constexpr std::uint32_t kCapsV1 = %zu, kCapsV2 = %zu;\ninline constexpr std::uint16_t kCapsRuns[][2] = {", sizeof(virgl_caps_v1), sizeof c, sizeof(virgl_caps_v1), sizeof c);
  size_t n = 0; for (size_t i = 0; i < b.size();) { size_t j = i; while (j < b.size() && b[j] == b[i] && j - i < 60000) ++j; std::printf("%s{%zu,%u},", (n++ % 12) ? "" : "\n  ", j - i, unsigned(b[i])); i = j; }
  std::printf("\n};\n}  // namespace mundox_gl\n");
}
