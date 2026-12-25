// Idioma con el que Linux le habla OpenGL a la tarjeta (virgl): tabla propia de Mundo X.
// Solo los numeros de las palabras que el motor usa y la hoja de capacidades que la tarjeta anuncia.
#pragma once
#include <cstdint>

enum : std::uint32_t {
  VIRGL_CCMD_CREATE_OBJECT = 1,
  VIRGL_CCMD_BIND_OBJECT = 2,
  VIRGL_CCMD_DESTROY_OBJECT = 3,
  VIRGL_CCMD_SET_VIEWPORT_STATE = 4,
  VIRGL_CCMD_SET_FRAMEBUFFER_STATE = 5,
  VIRGL_CCMD_SET_VERTEX_BUFFERS = 6,
  VIRGL_CCMD_DRAW_VBO = 8,
  VIRGL_CCMD_SET_INDEX_BUFFER = 11,
  VIRGL_CCMD_SET_CONSTANT_BUFFER = 12,
  VIRGL_CCMD_SET_BLEND_COLOR = 14,
  VIRGL_CCMD_SET_SCISSOR_STATE = 15,
  VIRGL_CCMD_SET_SAMPLER_VIEWS = 10,
  VIRGL_CCMD_BIND_SAMPLER_STATES = 18,
  VIRGL_CCMD_BIND_SHADER = 31,
  VIRGL_OBJECT_BLEND = 1,
  VIRGL_OBJECT_RASTERIZER = 2,
  VIRGL_OBJECT_SHADER = 4,
  VIRGL_OBJECT_VERTEX_ELEMENTS = 5,
  VIRGL_OBJECT_SAMPLER_VIEW = 6,
  VIRGL_OBJECT_SAMPLER_STATE = 7,
  VIRGL_OBJECT_SURFACE = 8,
  VIRGL_FORMAT_B8G8R8A8_UNORM = 1,
  VIRGL_FORMAT_B8G8R8X8_UNORM = 2,
  VIRGL_FORMAT_R8_UNORM = 64,
  VIRGL_FORMAT_R8G8B8A8_UNORM = 67,
  VIRGL_FORMAT_R8_UINT = 177,
  VIRGL_FORMAT_R32_FLOAT = 28,
  VIRGL_FORMAT_R32G32_FLOAT = 29,
  VIRGL_FORMAT_R32G32B32_FLOAT = 30,
  VIRGL_FORMAT_R32G32B32A32_FLOAT = 31,
  VIRGL_FORMAT_R16G16_SSCALED = 61,
  VIRGL_FORMAT_R16G16_USCALED = 53,
  VIRGL_FORMAT_R16G16B16A16_SSCALED = 63,
};

namespace mundox_gl {
// Hoja de capacidades que la tarjeta anuncia (version 1 = los primeros 308 bytes; version 2 = los 1384).
// Se guarda comprimida por tramos: {cuantos, valor}.
inline constexpr std::uint32_t kCapsV1 = 308, kCapsV2 = 1384;
inline constexpr std::uint16_t kCapsRuns[][2] = {
  {1,2},{3,0},{258,255},{1,127},{1,254},{1,74},{1,1},{3,0},{1,1},{2,0},{1,4},{3,0},
  {1,1},{3,0},{1,8},{3,0},{1,1},{3,0},{1,127},{5,0},{1,1},{1,0},{1,14},{3,0},
  {1,1},{3,0},{1,4},{5,0},{1,128},{1,63},{2,0},{1,127},{1,67},{2,0},{1,128},{1,63},
  {2,0},{1,127},{1,67},{2,0},{1,128},{1,63},{3,0},{1,65},{2,0},{1,128},{1,63},{3,0},
  {1,65},{2,0},{1,112},{1,65},{1,0},{1,1},{3,0},{1,4},{2,0},{1,32},{3,0},{1,16},
  {7,0},{1,248},{3,255},{1,7},{3,0},{1,248},{3,255},{1,7},{3,0},{1,16},{3,0},{1,16},
  {3,0},{1,16},{40,0},{1,8},{55,0},{1,32},{3,0},{1,8},{3,0},{1,32},{62,0},{1,21},
  {139,0},{1,77},{1,117},{1,110},{1,100},{1,111},{1,32},{1,88},{59,0},{1,128},{1,65},{1,32},
  {69,0},{1,1},{3,0},{1,1},{3,0},{1,1},{3,0},{1,1},{3,0},{1,1},{3,0},{1,1},
  {519,0},{1,1},{9,0},
};
}  // namespace mundox_gl
