// Motor OpenGL Mundo X (camino A): las órdenes de dibujo que manda Linux (virgl) -> estado -> receta
// (pipeline) aprendida una vez -> dibujo en la gráfica por Vulkan. Lo usan la herramienta que reproduce
// grabaciones (motor.cpp) y la tarjeta. Un motor por proceso.
#pragma once
#include "idioma.hpp"
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include "tgsi_spirv.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <chrono>
#include <fstream>
#include <atomic>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <sstream>
#include <string>
#include <vector>

namespace mundox_gl::motor {
using u32 = std::uint32_t;
// Vulkan se abre en marcha (igual que el motor Venus de la tarjeta): sin enlazar nada al compilar.
#define MXGL_VK(X) X(vkGetPhysicalDeviceProperties) X(vkDeviceWaitIdle) X(vkWaitForFences) X(vkGetFenceStatus) X(vkResetFences) X(vkCreateFence) X(vkCmdPushConstants) X(vkGetQueryPoolResults) X(vkCmdEndQuery) X(vkCmdBeginQuery) X(vkCmdResetQueryPool) X(vkCreateQueryPool) X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory) X(vkBeginCommandBuffer) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkCmdBeginRenderPass) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) X(vkCmdBlitImage) X(vkCmdClearAttachments) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdEndRenderPass) X(vkCmdPipelineBarrier) X(vkCmdSetBlendConstants) X(vkCmdSetScissor) X(vkCmdSetStencilReference) X(vkCmdSetViewport) X(vkCreateBuffer) X(vkCreateCommandPool) X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreateDevice) X(vkCreateFramebuffer) X(vkCreateGraphicsPipelines) X(vkCreateImage) X(vkCreateImageView) X(vkCreateInstance) X(vkCreatePipelineLayout) X(vkCreateRenderPass) X(vkCreateSampler) X(vkCreateShaderModule) X(vkDestroyBuffer) X(vkDestroyFramebuffer) X(vkDestroyImage) X(vkDestroyImageView) X(vkDestroyPipeline) X(vkDestroyShaderModule) X(vkEndCommandBuffer) X(vkEnumerateDeviceExtensionProperties) X(vkEnumeratePhysicalDevices) X(vkFreeCommandBuffers) X(vkFreeMemory) X(vkGetBufferMemoryRequirements) X(vkGetDeviceQueue) X(vkGetImageMemoryRequirements) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkMapMemory) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetDescriptorPool) X(vkUpdateDescriptorSets)
#define X(n) inline PFN_##n n = nullptr;
MXGL_VK(X)
#undef X
inline void* vk_lib() { static void* lib = [] { void* l = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL); if (!l) l = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL); return l; }(); return lib; }
inline bool load_vulkan() {
  void* lib = vk_lib();
  if (!lib) return false;
#define X(n) n = reinterpret_cast<PFN_##n>(dlsym(lib, #n)); if (!n) return false;
  MXGL_VK(X)
#undef X
  return true;
}
// Un fallo de la gráfica nunca tumba la máquina: se anota y el motor se detiene solo (quien lo llama lo ve en `broken`).
inline bool broken = false; inline std::string broken_why;
#define VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) throw std::runtime_error(std::string("Vulkan ") + std::to_string(int(r_)) + " en " #x); } while (0)

inline VkInstance inst; inline VkPhysicalDevice phys; inline VkDevice dev; inline VkQueue queue; inline u32 qfam = 0;
inline VkCommandPool pool; inline VkRenderPass pass; inline VkDescriptorSetLayout layout0, layout1; inline VkPipelineLayout playout;
inline VkDescriptorPool dpool;

inline u32 mem_type(u32 bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(phys, &mp);
  for (u32 i = 0; i < mp.memoryTypeCount; ++i) if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
  throw std::runtime_error("sin tipo de memoria");
}
struct Buf { VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; std::uint8_t* p = nullptr; VkDeviceSize size = 0; };
inline Buf make_buf(VkDeviceSize size, VkBufferUsageFlags usage) {
  Buf o; o.size = size;
  VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; ci.size = size; ci.usage = usage;
  VK(vkCreateBuffer(dev, &ci, nullptr, &o.b));
  VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, o.b, &mr);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = mr.size;
  ai.memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VK(vkAllocateMemory(dev, &ai, nullptr, &o.m)); VK(vkBindBufferMemory(dev, o.b, o.m, 0));
  void* p; VK(vkMapMemory(dev, o.m, 0, VK_WHOLE_SIZE, 0, &p)); o.p = static_cast<std::uint8_t*>(p);
  return o;
}
}  // namespace mundox_gl::motor
#include "recetas.hpp"
#include "grupo.hpp"
namespace mundox_gl::motor {
struct Res {
  bool pending = false;  // un dibujo todavía sin pintar usa este búfer...
  std::uint64_t used_num = 0;  // la última entrega que lo usa (sigue en uso hasta que la gráfica la termina)
  VkDeviceSize used_lo = 0, used_hi = 0;  // ...en este tramo de bytes (lo demás se puede escribir sin esperar)
  u32 target = 0, format = 0, bind = 0, w = 0, h = 0;
  Buf buf;                                  // destino 0: búfer
  VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
  u32 kind = 0, dz = 1, layers = 1;  // clase: 0 plana, 1 cubo (6 caras), 2 con volumen (3D)
  bool depth = false; bool paintable = false; u32 levels = 1;  // niveles de detalle (la misma imagen a la mitad, al cuarto...)
  VkImageView view_all = VK_NULL_HANDLE;
  std::map<VkImage, VkFramebuffer> fbs;  // este color con esa profundidad (nula = sin profundidad)
  // Lo pintado desde la última lectura: la caja que lo encierra. Quien lee la pantalla sólo trae eso.
  u32 dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;
  void touch(u32 x0, u32 y0, u32 x1, u32 y1) { x1 = std::min(x1, w); y1 = std::min(y1, h); if (x1 <= x0 || y1 <= y0) return; if (dx1 <= dx0 || dy1 <= dy0) { dx0 = x0; dy0 = y0; dx1 = x1; dy1 = y1; } else { dx0 = std::min(dx0, x0); dy0 = std::min(dy0, y0); dx1 = std::max(dx1, x1); dy1 = std::max(dy1, y1); } }
  void touch_all() { dx0 = dy0 = 0; dx1 = w; dy1 = h; }
  std::map<std::uint64_t, VkImageView> swizzled;
};
inline std::map<u32, Res> res;
// Formatos del idioma -> formatos de la gráfica. Lo que no está aquí no existe para el motor (y no se anuncia).
inline VkFormat depth24 = VK_FORMAT_D24_UNORM_S8_UINT;  // se fija al arrancar según lo que tenga la gráfica
inline bool is_depth(u32 f) { return f == VIRGL_FORMAT_Z16_UNORM || f == VIRGL_FORMAT_Z32_UNORM || f == VIRGL_FORMAT_Z32_FLOAT || f == VIRGL_FORMAT_Z24_UNORM_S8_UINT || f == VIRGL_FORMAT_S8_UINT_Z24_UNORM || f == VIRGL_FORMAT_Z24X8_UNORM || f == VIRGL_FORMAT_X8Z24_UNORM; }
inline VkFormat vkfmt(u32 f) {
  switch (f) {
    case VIRGL_FORMAT_B8G8R8A8_UNORM: case VIRGL_FORMAT_B8G8R8X8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case VIRGL_FORMAT_R8G8B8A8_UNORM: case VIRGL_FORMAT_R8G8B8X8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case VIRGL_FORMAT_B8G8R8A8_SRGB: case VIRGL_FORMAT_B8G8R8X8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case VIRGL_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case VIRGL_FORMAT_R8_UNORM: case VIRGL_FORMAT_L8_UNORM: case VIRGL_FORMAT_A8_UNORM: case VIRGL_FORMAT_I8_UNORM: return VK_FORMAT_R8_UNORM;
    case VIRGL_FORMAT_R8G8_UNORM: case VIRGL_FORMAT_L8A8_UNORM: return VK_FORMAT_R8G8_UNORM;
    case VIRGL_FORMAT_R8_UINT: return VK_FORMAT_R8_UINT;
    case VIRGL_FORMAT_R16_FLOAT: return VK_FORMAT_R16_SFLOAT;
    case VIRGL_FORMAT_R16G16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
    case VIRGL_FORMAT_R16G16B16A16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case VIRGL_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case VIRGL_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case VIRGL_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
    case VIRGL_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case VIRGL_FORMAT_R16_SSCALED: return VK_FORMAT_R16_SSCALED;
    case VIRGL_FORMAT_R16G16_SSCALED: return VK_FORMAT_R16G16_SSCALED;
    case VIRGL_FORMAT_R16G16_USCALED: return VK_FORMAT_R16G16_USCALED;
    case VIRGL_FORMAT_R16G16B16_SSCALED: return VK_FORMAT_R16G16B16_SSCALED;
    case VIRGL_FORMAT_R16G16B16A16_SSCALED: return VK_FORMAT_R16G16B16A16_SSCALED;
    case VIRGL_FORMAT_R16G16_SNORM: return VK_FORMAT_R16G16_SNORM;
    case VIRGL_FORMAT_R16G16B16A16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
    case VIRGL_FORMAT_R16G16_UNORM: return VK_FORMAT_R16G16_UNORM;
    case VIRGL_FORMAT_R16G16B16A16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    case VIRGL_FORMAT_R8G8B8A8_USCALED: return VK_FORMAT_R8G8B8A8_USCALED;
    case VIRGL_FORMAT_R8G8B8A8_SSCALED: return VK_FORMAT_R8G8B8A8_SSCALED;
    case VIRGL_FORMAT_R8G8B8A8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case VIRGL_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
    case VIRGL_FORMAT_R32_SINT: return VK_FORMAT_R32_SINT;
    case VIRGL_FORMAT_R32G32_SINT: return VK_FORMAT_R32G32_SINT;
    case VIRGL_FORMAT_R32G32B32A32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
    case VIRGL_FORMAT_R32G32B32A32_SINT: return VK_FORMAT_R32G32B32A32_SINT;
    case VIRGL_FORMAT_Z16_UNORM: return VK_FORMAT_D16_UNORM;
    case VIRGL_FORMAT_Z32_FLOAT: case VIRGL_FORMAT_Z32_UNORM: return VK_FORMAT_D32_SFLOAT;
    case VIRGL_FORMAT_Z24_UNORM_S8_UINT: case VIRGL_FORMAT_S8_UINT_Z24_UNORM: case VIRGL_FORMAT_Z24X8_UNORM: case VIRGL_FORMAT_X8Z24_UNORM: return depth24;
    default: throw std::runtime_error("formato sin regla: " + std::to_string(f));
  }
}
// bytes que ocupa un dato de punto de ese formato
// Formatos de vértices: tabla completa del idioma (número -> formato de la gráfica y bytes por punto).
// BGRA de 8 bits (color en el orden de Windows) va aparte. 0 = sin regla.
inline VkFormat vertex_fmt(u32 f, u32& b) {
  b = 0;
  switch (f) {
    case VIRGL_FORMAT_B8G8R8A8_UNORM: b = 4; return VK_FORMAT_B8G8R8A8_UNORM;
    case 64: b = 1; return VK_FORMAT_R8_UNORM;  // R8_UNORM
    case 65: b = 2; return VK_FORMAT_R8G8_UNORM;  // R8G8_UNORM
    case 66: b = 3; return VK_FORMAT_R8G8B8_UNORM;  // R8G8B8_UNORM
    case 67: b = 4; return VK_FORMAT_R8G8B8A8_UNORM;  // R8G8B8A8_UNORM
    case 74: b = 1; return VK_FORMAT_R8_SNORM;  // R8_SNORM
    case 75: b = 2; return VK_FORMAT_R8G8_SNORM;  // R8G8_SNORM
    case 76: b = 3; return VK_FORMAT_R8G8B8_SNORM;  // R8G8B8_SNORM
    case 77: b = 4; return VK_FORMAT_R8G8B8A8_SNORM;  // R8G8B8A8_SNORM
    case 69: b = 1; return VK_FORMAT_R8_USCALED;  // R8_USCALED
    case 70: b = 2; return VK_FORMAT_R8G8_USCALED;  // R8G8_USCALED
    case 71: b = 3; return VK_FORMAT_R8G8B8_USCALED;  // R8G8B8_USCALED
    case 72: b = 4; return VK_FORMAT_R8G8B8A8_USCALED;  // R8G8B8A8_USCALED
    case 82: b = 1; return VK_FORMAT_R8_SSCALED;  // R8_SSCALED
    case 83: b = 2; return VK_FORMAT_R8G8_SSCALED;  // R8G8_SSCALED
    case 84: b = 3; return VK_FORMAT_R8G8B8_SSCALED;  // R8G8B8_SSCALED
    case 85: b = 4; return VK_FORMAT_R8G8B8A8_SSCALED;  // R8G8B8A8_SSCALED
    case 177: b = 1; return VK_FORMAT_R8_UINT;  // R8_UINT
    case 178: b = 2; return VK_FORMAT_R8G8_UINT;  // R8G8_UINT
    case 179: b = 3; return VK_FORMAT_R8G8B8_UINT;  // R8G8B8_UINT
    case 180: b = 4; return VK_FORMAT_R8G8B8A8_UINT;  // R8G8B8A8_UINT
    case 181: b = 1; return VK_FORMAT_R8_SINT;  // R8_SINT
    case 182: b = 2; return VK_FORMAT_R8G8_SINT;  // R8G8_SINT
    case 183: b = 3; return VK_FORMAT_R8G8B8_SINT;  // R8G8B8_SINT
    case 184: b = 4; return VK_FORMAT_R8G8B8A8_SINT;  // R8G8B8A8_SINT
    case 48: b = 2; return VK_FORMAT_R16_UNORM;  // R16_UNORM
    case 49: b = 4; return VK_FORMAT_R16G16_UNORM;  // R16G16_UNORM
    case 50: b = 6; return VK_FORMAT_R16G16B16_UNORM;  // R16G16B16_UNORM
    case 51: b = 8; return VK_FORMAT_R16G16B16A16_UNORM;  // R16G16B16A16_UNORM
    case 56: b = 2; return VK_FORMAT_R16_SNORM;  // R16_SNORM
    case 57: b = 4; return VK_FORMAT_R16G16_SNORM;  // R16G16_SNORM
    case 58: b = 6; return VK_FORMAT_R16G16B16_SNORM;  // R16G16B16_SNORM
    case 59: b = 8; return VK_FORMAT_R16G16B16A16_SNORM;  // R16G16B16A16_SNORM
    case 52: b = 2; return VK_FORMAT_R16_USCALED;  // R16_USCALED
    case 53: b = 4; return VK_FORMAT_R16G16_USCALED;  // R16G16_USCALED
    case 54: b = 6; return VK_FORMAT_R16G16B16_USCALED;  // R16G16B16_USCALED
    case 55: b = 8; return VK_FORMAT_R16G16B16A16_USCALED;  // R16G16B16A16_USCALED
    case 60: b = 2; return VK_FORMAT_R16_SSCALED;  // R16_SSCALED
    case 61: b = 4; return VK_FORMAT_R16G16_SSCALED;  // R16G16_SSCALED
    case 62: b = 6; return VK_FORMAT_R16G16B16_SSCALED;  // R16G16B16_SSCALED
    case 63: b = 8; return VK_FORMAT_R16G16B16A16_SSCALED;  // R16G16B16A16_SSCALED
    case 185: b = 2; return VK_FORMAT_R16_UINT;  // R16_UINT
    case 186: b = 4; return VK_FORMAT_R16G16_UINT;  // R16G16_UINT
    case 187: b = 6; return VK_FORMAT_R16G16B16_UINT;  // R16G16B16_UINT
    case 188: b = 8; return VK_FORMAT_R16G16B16A16_UINT;  // R16G16B16A16_UINT
    case 189: b = 2; return VK_FORMAT_R16_SINT;  // R16_SINT
    case 190: b = 4; return VK_FORMAT_R16G16_SINT;  // R16G16_SINT
    case 191: b = 6; return VK_FORMAT_R16G16B16_SINT;  // R16G16B16_SINT
    case 192: b = 8; return VK_FORMAT_R16G16B16A16_SINT;  // R16G16B16A16_SINT
    case 91: b = 2; return VK_FORMAT_R16_SFLOAT;  // R16_FLOAT
    case 92: b = 4; return VK_FORMAT_R16G16_SFLOAT;  // R16G16_FLOAT
    case 93: b = 6; return VK_FORMAT_R16G16B16_SFLOAT;  // R16G16B16_FLOAT
    case 94: b = 8; return VK_FORMAT_R16G16B16A16_SFLOAT;  // R16G16B16A16_FLOAT
    case 193: b = 4; return VK_FORMAT_R32_UINT;  // R32_UINT
    case 194: b = 8; return VK_FORMAT_R32G32_UINT;  // R32G32_UINT
    case 195: b = 12; return VK_FORMAT_R32G32B32_UINT;  // R32G32B32_UINT
    case 196: b = 16; return VK_FORMAT_R32G32B32A32_UINT;  // R32G32B32A32_UINT
    case 197: b = 4; return VK_FORMAT_R32_SINT;  // R32_SINT
    case 198: b = 8; return VK_FORMAT_R32G32_SINT;  // R32G32_SINT
    case 199: b = 12; return VK_FORMAT_R32G32B32_SINT;  // R32G32B32_SINT
    case 200: b = 16; return VK_FORMAT_R32G32B32A32_SINT;  // R32G32B32A32_SINT
    case 28: b = 4; return VK_FORMAT_R32_SFLOAT;  // R32_FLOAT
    case 29: b = 8; return VK_FORMAT_R32G32_SFLOAT;  // R32G32_FLOAT
    case 30: b = 12; return VK_FORMAT_R32G32B32_SFLOAT;  // R32G32B32_FLOAT
    case 31: b = 16; return VK_FORMAT_R32G32B32A32_SFLOAT;  // R32G32B32A32_FLOAT
    case 8: b = 4; return VK_FORMAT_A2B10G10R10_UNORM_PACK32;  // R10G10B10A2_UNORM
    case 173: b = 4; return VK_FORMAT_A2B10G10R10_SNORM_PACK32;  // R10G10B10A2_SNORM
    case 123: b = 4; return VK_FORMAT_A2B10G10R10_USCALED_PACK32;  // R10G10B10A2_USCALED
    case 172: b = 4; return VK_FORMAT_A2B10G10R10_SSCALED_PACK32;  // R10G10B10A2_SSCALED
    case 131: b = 4; return VK_FORMAT_A2R10G10B10_UNORM_PACK32;  // B10G10R10A2_UNORM
    case 176: b = 4; return VK_FORMAT_A2R10G10B10_SNORM_PACK32;  // B10G10R10A2_SNORM
    case 124: b = 4; return VK_FORMAT_B10G11R11_UFLOAT_PACK32;  // R11G11B10_FLOAT
    default: return VK_FORMAT_UNDEFINED;
  }
}
inline std::map<u32, bool> vertex_fmt_ok;  // ¿esta gráfica acepta ese formato en un búfer de vértices?
// Una gráfica puede no tener los formatos "escalados" (entero que el sombreador ve como decimal; Mali, por ejemplo).
// Su gemelo entero existe en todas: se entrega el entero y el sombreador traducido lo pasa a decimal (ver
// TgsiSpirv::translate_vertex). Devuelve el gemelo, o VK_FORMAT_UNDEFINED si el formato no es escalado.
inline VkFormat scaled_twin(VkFormat f, bool& is_signed) {
  switch (f) {
    case VK_FORMAT_R8_USCALED: is_signed = false; return VK_FORMAT_R8_UINT;
    case VK_FORMAT_R8G8_USCALED: is_signed = false; return VK_FORMAT_R8G8_UINT;
    case VK_FORMAT_R8G8B8_USCALED: is_signed = false; return VK_FORMAT_R8G8B8_UINT;
    case VK_FORMAT_R8G8B8A8_USCALED: is_signed = false; return VK_FORMAT_R8G8B8A8_UINT;
    case VK_FORMAT_R8_SSCALED: is_signed = true; return VK_FORMAT_R8_SINT;
    case VK_FORMAT_R8G8_SSCALED: is_signed = true; return VK_FORMAT_R8G8_SINT;
    case VK_FORMAT_R8G8B8_SSCALED: is_signed = true; return VK_FORMAT_R8G8B8_SINT;
    case VK_FORMAT_R8G8B8A8_SSCALED: is_signed = true; return VK_FORMAT_R8G8B8A8_SINT;
    case VK_FORMAT_R16_USCALED: is_signed = false; return VK_FORMAT_R16_UINT;
    case VK_FORMAT_R16G16_USCALED: is_signed = false; return VK_FORMAT_R16G16_UINT;
    case VK_FORMAT_R16G16B16_USCALED: is_signed = false; return VK_FORMAT_R16G16B16_UINT;
    case VK_FORMAT_R16G16B16A16_USCALED: is_signed = false; return VK_FORMAT_R16G16B16A16_UINT;
    case VK_FORMAT_R16_SSCALED: is_signed = true; return VK_FORMAT_R16_SINT;
    case VK_FORMAT_R16G16_SSCALED: is_signed = true; return VK_FORMAT_R16G16_SINT;
    case VK_FORMAT_R16G16B16_SSCALED: is_signed = true; return VK_FORMAT_R16G16B16_SINT;
    case VK_FORMAT_R16G16B16A16_SSCALED: is_signed = true; return VK_FORMAT_R16G16B16A16_SINT;
    default: return VK_FORMAT_UNDEFINED;
  }
}
inline std::map<int, bool> vk_vertex_ok_;
inline bool vk_vertex_ok(VkFormat f) {
  auto it = vk_vertex_ok_.find(int(f)); if (it != vk_vertex_ok_.end()) return it->second;
  VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, f, &fp);
  return vk_vertex_ok_[int(f)] = (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) != 0;
}
// El formato con que de verdad se entrega un atributo: el suyo, o su gemelo entero (as_int: 1 con signo, 2 sin signo).
inline VkFormat vertex_deliver(VkFormat f, int& as_int) {
  as_int = 0; if (f == VK_FORMAT_UNDEFINED || vk_vertex_ok(f)) return f;
  bool sg = false; const VkFormat tw = scaled_twin(f, sg); if (tw == VK_FORMAT_UNDEFINED || !vk_vertex_ok(tw)) return VK_FORMAT_UNDEFINED;
  as_int = sg ? 1 : 2; return tw;
}
inline u32 vertex_bytes(u32 f) { u32 b; vertex_fmt(f, b); return b ? b : 16; }
// bytes por punto tal como Linux los sube
inline u32 bpp(u32 f) {
  switch (f) {
    case VIRGL_FORMAT_R8_UNORM: case VIRGL_FORMAT_R8_UINT: case VIRGL_FORMAT_L8_UNORM: case VIRGL_FORMAT_A8_UNORM: case VIRGL_FORMAT_I8_UNORM: return 1;
    case VIRGL_FORMAT_R8G8_UNORM: case VIRGL_FORMAT_L8A8_UNORM: case VIRGL_FORMAT_R16_FLOAT: case VIRGL_FORMAT_Z16_UNORM: return 2;
    case VIRGL_FORMAT_R16G16B16A16_FLOAT: return 8;
    case VIRGL_FORMAT_R32G32B32A32_FLOAT: return 16;
    default: return 4;
  }
}
inline VkCommandBuffer begin_cmd() {
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer c; VK(vkAllocateCommandBuffers(dev, &ai, &c));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK(vkBeginCommandBuffer(c, &bi)); return c;
}
// ---- Corriente sin esperas (la regla del bus Mundo X): nadie pide permiso antes. Dibujos, subidas y
// superficies nuevas se van apuntando en una sola corriente y la gráfica los procesa juntos. Sólo se
// espera cuando alguien toca la misma cosa: leer una superficie, o escribir en un búfer que un dibujo
// pendiente todavía usa. Lo que se suelta mientras hay trabajo pendiente se destruye al cerrar la corriente.
struct Garbage { std::uint64_t num = 0, sal = 0; VkFramebuffer fb = VK_NULL_HANDLE; std::vector<VkFramebuffer> fbs; std::vector<VkImageView> views; VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory bmem = VK_NULL_HANDLE; };
inline std::deque<Garbage> garbage;
// ---- Los lienzos abiertos. La corriente es una lista de tramos en orden: cada uno es un lienzo (una pasada de dibujo) o un
// grupo de copias. Antes sólo había uno abierto: pintar la ventana, luego un trozo suelto y volver a la ventana la cerraba y
// la abría otra vez, y en una gráfica por mosaicos cada apertura trae el lienzo entero y cada cierre lo guarda. Ahora lo
// nuevo se suma al lienzo que ya está abierto, siempre que nada de lo que va después toque lo mismo:
//   · lo que esto ESCRIBE no lo lee ni lo escribe ningún tramo posterior, y lo que LEE no lo escribe ninguno posterior.
// Si hace falta un tramo nuevo, va lo más atrás que esa misma regla permita: así quien lo lea después puede seguir en el suyo.
struct Tramo { VkCommandBuffer c = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE; bool abierto = false; std::vector<VkImage> lee, escribe; std::uint64_t hl = 0, he = 0; Grupo g; };
inline std::vector<Tramo> tramos; inline std::size_t suelo = 0;   // por debajo del suelo ya no se añade nada
inline const std::size_t kMirar = 96;                              // cuántos tramos hacia atrás se miran
inline std::uint64_t pasadas = 0, juntados = 0, adelantados = 0;
inline VkDeviceSize flow_staging = 0; inline u32 flow_sets = 0; inline bool lineal = false;
inline std::uint64_t waits_read = 0, waits_buffer = 0, waits_full = 0, waits_lineal = 0, flow_work = 0;
// ---- El giro: mientras la gráfica pinta una entrega, la CPU prepara la siguiente.
//   prepara (corriente abierta) -> lista (entregada, en cola) -> pinta (la gráfica) -> se libera
// No hay mesas fijas: la memoria de trabajo es circular, cada entrega ocupa sólo lo que necesita y lo devuelve en cuanto
// la gráfica termina con ella. Las entregas terminan en orden, así que basta su número para saber qué sigue en uso.
struct Entrega { std::uint64_t num = 0, u_fin = 0, s_fin = 0; std::vector<VkCommandBuffer> c; VkFence f = VK_NULL_HANDLE; VkDescriptorPool dp = VK_NULL_HANDLE; };
inline std::deque<Entrega> vuelan; inline std::vector<VkFence> vallas_libres; inline std::vector<VkDescriptorPool> fondos_libres;
inline std::uint64_t entregadas = 0, terminadas = 0;                     // números de entrega: la última mandada, la última pintada
inline std::uint64_t u_cab = 0, u_col = 0, s_cab = 0, s_col = 0;          // memoria circular: constantes y subidas (cabeza y cola)
inline std::uint64_t salida_mandadas = 0, salida_vistas = 0;              // lo mismo para los cuadros de la pantalla
#ifndef MXGL_CONSTANTES
#define MXGL_CONSTANTES (8u << 20)   // memoria circular de constantes
#define MXGL_SUBIDAS (32u << 20)     // memoria circular de imagenes que suben
#endif
inline const std::size_t kVuelan = 4;                                     // entregas por delante, como mucho
inline u32 flow_dibujos = 0; inline std::uint64_t ns_espera = 0, giro_solapes = 0, giro_prontas = 0, giro_topes = 0;
inline std::uint64_t en_curso() { return !tramos.empty() ? entregadas + 1 : entregadas; }   // quien se suelta ahora puede estar en uso hasta esta entrega
// Consultas de visibilidad ("¿cuántos puntos de este dibujo se llegaron a ver?"). Una consulta de OpenGL puede cruzar
// varios pases de dibujo; en la gráfica cada tramo es una casilla del fondo de consultas y al final se suman.
inline VkQueryPool q_pool = VK_NULL_HANDLE; inline const u32 q_size = 4096; inline u32 q_next = 0; inline bool q_precise = false, q_open = false; inline u32 q_slot = 0;
inline std::uint64_t q_active = 0;  // consulta abierta (contexto << 32 | número), 0 = ninguna
inline std::map<std::uint64_t, std::vector<u32>> q_slots; inline std::uint64_t queries_done = 0;
inline void q_before_pass(VkCommandBuffer cmd) { if (!q_active || !q_pool) return; if (q_next >= q_size) q_next = 0; q_slot = q_next++; vkCmdResetQueryPool(cmd, q_pool, q_slot, 1); }
inline void q_after_begin(VkCommandBuffer cmd) { if (!q_active || !q_pool) return; vkCmdBeginQuery(cmd, q_pool, q_slot, q_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0); q_open = true; q_slots[q_active].push_back(q_slot); }
inline void q_before_end(VkCommandBuffer cmd) { if (q_open) { vkCmdEndQuery(cmd, q_pool, q_slot); q_open = false; } }
// Orden dentro de la corriente: lo que se escribe (subir, copiar, limpiar, pintar) termina antes de que lo siguiente lo use.
// Sin esto una gráfica por mosaicos como el Adreno puede leer una textura a medio subir.
inline void ordena(VkCommandBuffer c) {
  VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  const VkPipelineStageFlags pinta = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
  vkCmdPipelineBarrier(c, pinta, pinta | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
inline bool salida_en_vuelo = false, salida_leyo = false;  // la salida está leyendo una superficie / la leyó desde la última corriente
inline void salida_espera_turnos(); inline void salida_revisa();
using Imagenes = std::initializer_list<VkImage>;
inline std::uint64_t huella_img(VkImage i) { std::uint64_t h = 0; std::memcpy(&h, &i, std::min(sizeof h, sizeof i)); return 1ull << ((h * 0x9E3779B97F4A7C15ull) >> 58); }
inline bool esta(const std::vector<VkImage>& v, VkImage i) { return std::find(v.begin(), v.end(), i) != v.end(); }
inline void apunta(std::vector<VkImage>& v, std::uint64_t& h, VkImage i) { if (!i) return; const auto b = huella_img(i); if (!(h & b) || !esta(v, i)) { v.push_back(i); h |= b; } }
inline bool escribe(const Tramo& t, VkImage i) { return i && (t.he & huella_img(i)) && esta(t.escribe, i); }
inline bool toca(const Tramo& t, VkImage i) { return i && (escribe(t, i) || ((t.hl & huella_img(i)) && esta(t.lee, i))); }
template <class L, class E> inline bool choca(const Tramo& t, const L& lee, const E& esc) { for (VkImage i : esc) if (toca(t, i)) return true; for (VkImage i : lee) if (escribe(t, i)) return true; return false; }
inline bool en_tramos(VkImage i) { for (std::size_t k = suelo; k < tramos.size(); ++k) if (toca(tramos[k], i)) return true; return false; }
inline std::vector<Grupo> grupos_libres; inline std::uint64_t grupos_escritos = 0, ordenes_juntadas = 0, ordenes_escritas = 0;
inline void escribe_grupo(VkCommandBuffer c, const Grupo& g);
inline void cierra_tramo(Tramo& t) {
  if (!t.abierto) return;
  if (!t.g.ordenes.empty()) { ++grupos_escritos; ordenes_juntadas += t.g.ordenes.size(); transforma(t.g); ordenes_escritas += t.g.ordenes.size(); escribe_grupo(t.c, t.g); }
  t.g.vacia(); if (grupos_libres.size() < 64) grupos_libres.push_back(std::move(t.g)); t.g = {};
  if (&t == &tramos.back()) q_before_end(t.c);
  vkCmdEndRenderPass(t.c); t.abierto = false;
}
// Lo que venga después no se mezcla con lo de antes (las consultas cuentan justo lo suyo).
inline void sella() { if (q_open && !tramos.empty()) cierra_tramo(tramos.back()); suelo = tramos.size(); }
// Dónde va esto: devuelve el tramo que lo admite (true), o el sitio del tramo nuevo (false).
template <class L, class E> inline bool busca(VkFramebuffer fb, const L& lee, const E& esc, std::size_t& en) {
  en = tramos.size(); if (q_active) { if (en > suelo && tramos[en - 1].fb == fb && (!fb || tramos[en - 1].abierto)) { --en; return true; } return false; }
  const std::size_t hasta = std::max(suelo, en > kMirar ? en - kMirar : 0);
  while (en > hasta) { Tramo& t = tramos[en - 1]; if (t.fb == fb && (!fb || t.abierto)) { --en; return true; } if (choca(t, lee, esc)) return false; --en; }
  return false;
}
inline Tramo& tramo_nuevo(std::size_t en, VkFramebuffer fb) {
  if (q_open) cierra_tramo(tramos.back());
  Tramo t; t.c = begin_cmd(); t.fb = fb; if (en < tramos.size()) ++adelantados;
  if (salida_leyo && !en) {  // lo nuevo se pinta después de que la salida terminó de leer el cuadro anterior
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; vkCmdPipelineBarrier(t.c, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
  }
  return *tramos.insert(tramos.begin() + std::ptrdiff_t(en), std::move(t));
}
template <class L, class E> inline void anota(Tramo& t, const L& lee, const E& esc) { for (VkImage i : lee) apunta(t.lee, t.hl, i); for (VkImage i : esc) apunta(t.escribe, t.he, i); ++flow_work; }
// Copias, subidas y limpiezas enteras: fuera de todo lienzo.
inline VkCommandBuffer fuera(Imagenes lee, Imagenes esc) { std::size_t en; Tramo& t = busca(VK_NULL_HANDLE, lee, esc, en) ? tramos[en] : tramo_nuevo(en, VK_NULL_HANDLE); anota(t, lee, esc); return t.c; }
// Un dibujo en su lienzo: sigue en el que ya está abierto, o abre uno.
inline Tramo& lienzo(VkFramebuffer fb, VkRenderPass rp, u32 w, u32 h, const std::vector<VkImage>& lee, Imagenes esc) {
  std::size_t en; if (busca(fb, lee, esc, en)) { Tramo& t = tramos[en]; if (en + 1 < tramos.size()) ++juntados; anota(t, lee, esc); return t; }
  Tramo& t = tramo_nuevo(en, fb); anota(t, lee, esc); ++pasadas;
  VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; bi.renderPass = rp; bi.framebuffer = fb; bi.renderArea = {{0, 0}, {w, h}};
  q_before_pass(t.c); ordena(t.c); vkCmdBeginRenderPass(t.c, &bi, VK_SUBPASS_CONTENTS_INLINE); t.abierto = true; q_after_begin(t.c);
  if (!grupos_libres.empty()) { t.g = std::move(grupos_libres.back()); grupos_libres.pop_back(); } t.g.w = w; t.g.h = h; return t;
}
inline void flow_close(std::uint64_t& why); inline void flow_close_espera(std::uint64_t& why); inline void recoge(); inline void espera_entrega(std::uint64_t num);
// Versiones de un búfer: si Linux escribe donde un dibujo pendiente todavía lee, no se espera: la
// escritura va a una versión nueva y el dibujo pendiente se queda con la suya. Las versiones viejas
// se reutilizan cuando la gráfica termina.
struct Retirado { Buf b; std::uint64_t num; }; inline std::deque<Retirado> retired; inline std::multimap<VkDeviceSize, Buf> spare; // Caché Mundo X del motor, en varias dimensiones a la vez. Cada cosa se reconoce por lo que ES, no por
// el nombre que Linux le puso esta vez:
//   forma     (formato, ancho, alto) -> superficie ya hecha en la gráfica (Linux las crea y suelta sin parar)
//   contenido (constantes + texturas + muestreadores de un dibujo) -> sus datos ya preparados
//   receta    (sombreadores + modo + mezcla + formato de puntos) -> pipeline          [recipe()]
//   texto     (el sombreador tal como llega) -> SPIR-V ya traducido                 [own_index]
//   tamaño    -> versión de búfer libre                                              [spare]
// y un solo tramo de memoria para todas las subidas (sin pedir memoria por cada una).
struct Shape { u32 format, w, h, levels; bool operator<(const Shape& o) const { return std::tie(format, w, h, levels) < std::tie(o.format, o.w, o.h, o.levels); } };
inline std::multimap<Shape, Res> shapes; inline VkDeviceSize shapes_bytes = 0, shapes_limit = 192u << 20;
struct Contenido { VkDescriptorSet ds[2]; const std::uint8_t* c[2]; u32 n[2]; std::uint64_t tex; }; inline std::map<std::string, Contenido> contents;
inline Buf stage;
inline std::uint64_t shape_hits = 0, shape_new = 0, content_hits = 0, content_new = 0, stage_uses = 0, stage_big = 0;
inline std::uint64_t versions = 0, versions_reused = 0, unmade = 0, clears = 0, blits = 0, copies = 0, inline_writes = 0;
inline std::map<int, std::uint64_t> skip_at;  // línea del motor -> cuántos dibujos dejó sin mandar (para saber qué falta)
inline VkDeviceSize retired_bytes = 0;
inline u32 res_base = 0;  // se suma a cada número de superficie (banco de pruebas: cada programa numera las suyas desde 1)
inline u32 rid(u32 x) { return x ? x + res_base : 0; }
inline u32 next_layer_stride = 0;  // bytes entre rebanadas de la próxima subida (0 = filas de la caja seguidas)
inline u32 next_depth = 1, next_layers = 1;  // profundidad y capas de la siguiente creación (texturas 3D, cúbicas, arreglos)
inline u32 next_levels = 1, next_level = 0;  // datos extra de la siguiente creación / subida (niveles de detalle)

inline bool ocupado(Res& r) { if (r.pending && r.used_num <= terminadas) r.pending = false; return r.pending; }
inline VkDescriptorPool fondo_nuevo() {
  VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 24576}};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 4096; dpi.poolSizeCount = 2; dpi.pPoolSizes = ps; VkDescriptorPool p; VK(vkCreateDescriptorPool(dev, &dpi, nullptr, &p)); return p;
}
inline void use_range(Res& r, VkDeviceSize lo, VkDeviceSize hi) {
  if (!ocupado(r)) { r.pending = true; r.used_lo = lo; r.used_hi = hi; }
  else { r.used_lo = std::min(r.used_lo, lo); r.used_hi = std::max(r.used_hi, hi); }
  r.used_num = entregadas + 1;
}
inline void tira(Garbage& g) {
  if (g.fb) vkDestroyFramebuffer(dev, g.fb, nullptr);
  for (auto f : g.fbs) vkDestroyFramebuffer(dev, f, nullptr);
  for (auto v : g.views) vkDestroyImageView(dev, v, nullptr);
  if (g.img) vkDestroyImage(dev, g.img, nullptr);
  if (g.mem) vkFreeMemory(dev, g.mem, nullptr);
  if (g.buf) { vkDestroyBuffer(dev, g.buf, nullptr); vkFreeMemory(dev, g.bmem, nullptr); }
}
// Suelta lo que ya nadie usa: ni una entrega por pintar ni un cuadro que la pantalla todavía lee.
inline void suelta() {
  while (!garbage.empty() && garbage.front().num <= terminadas) {
    if (garbage.front().sal > salida_vistas) { salida_revisa(); if (garbage.front().sal > salida_vistas) break; }
    tira(garbage.front()); garbage.pop_front();
  }
  while (!retired.empty() && retired.front().num <= terminadas) {
    Buf b = retired.front().b; retired.pop_front(); retired_bytes -= b.size;
    if (spare.size() < 64) spare.emplace(b.size, b); else { vkDestroyBuffer(dev, b.b, nullptr); vkFreeMemory(dev, b.m, nullptr); }
  }
}
inline void basura(Garbage g) { g.num = en_curso(); g.sal = salida_mandadas; garbage.push_back(std::move(g)); }
inline void retira(const Buf& b) { retired.push_back({b, en_curso()}); retired_bytes += b.size; }
inline void termina(Entrega& e) {
  terminadas = e.num; u_col = e.u_fin; s_col = e.s_fin; vkFreeCommandBuffers(dev, pool, u32(e.c.size()), e.c.data()); VK(vkResetFences(dev, 1, &e.f)); vallas_libres.push_back(e.f);
  VK(vkResetDescriptorPool(dev, e.dp, 0)); fondos_libres.push_back(e.dp);
}
// Recoge las entregas que la gráfica ya pintó. No espera.
inline void recoge() { bool algo = false; while (!vuelan.empty() && vkGetFenceStatus(dev, vuelan.front().f) == VK_SUCCESS) { termina(vuelan.front()); vuelan.pop_front(); algo = true; } if (algo || vuelan.empty()) suelta(); }
// Espera a que la gráfica termine esa entrega (y las anteriores).
inline void espera_entrega(std::uint64_t num) {
  recoge(); if (vuelan.empty() || vuelan.front().num > num) return;
  const auto t0 = std::chrono::steady_clock::now();
  while (!vuelan.empty() && vuelan.front().num <= num) { VK(vkWaitForFences(dev, 1, &vuelan.front().f, VK_TRUE, ~0ull)); termina(vuelan.front()); vuelan.pop_front(); }
  ns_espera += std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); suelta();
}
// Memoria circular: un trozo seguido de n bytes. false = todavía no hay sitio.
inline bool cabe(const Buf& b, std::uint64_t& cab, std::uint64_t& col, VkDeviceSize n, std::uint64_t& ini) { if (cab == col && vuelan.empty()) cab = col = 0;  /* nadie la usa: se empieza desde el principio */ const VkDeviceSize p = cab % b.size; ini = p + n > b.size ? cab + (b.size - p) : cab; return ini + n - col <= b.size; }
// Recetas de destino: una por pareja (formato de color, formato de profundidad).
inline std::map<std::pair<VkFormat, VkFormat>, VkRenderPass> passes;
inline VkRenderPass pass_for(VkFormat color, VkFormat depth) {
  auto it = passes.find({color, depth}); if (it != passes.end()) return it->second;
  VkAttachmentDescription ad[2]{}; u32 n = 0; VkAttachmentReference cr{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL}, dr{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
  auto fill = [&](VkFormat f) { ad[n].format = f; ad[n].samples = VK_SAMPLE_COUNT_1_BIT; ad[n].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ad[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ad[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ad[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE; ad[n].initialLayout = ad[n].finalLayout = VK_IMAGE_LAYOUT_GENERAL; return n++; };
  if (color != VK_FORMAT_UNDEFINED) cr.attachment = fill(color);
  if (depth != VK_FORMAT_UNDEFINED) dr.attachment = fill(depth);
  VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = color != VK_FORMAT_UNDEFINED ? 1 : 0; sp.pColorAttachments = &cr;
  if (depth != VK_FORMAT_UNDEFINED) sp.pDepthStencilAttachment = &dr;
  VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rpi.attachmentCount = n; rpi.pAttachments = ad; rpi.subpassCount = 1; rpi.pSubpasses = &sp;
  VkRenderPass p; VK(vkCreateRenderPass(dev, &rpi, nullptr, &p)); return passes[{color, depth}] = p;
}
inline VkImageAspectFlags aspect_of(const Res& r) { if (!r.depth) return VK_IMAGE_ASPECT_COLOR_BIT; const VkFormat f = vkfmt(r.format); return (f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT) ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) : VK_IMAGE_ASPECT_DEPTH_BIT; }
inline void make_texture(Res& r) {
  r.depth = is_depth(r.format);
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = r.kind == 2 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D; ci.format = vkfmt(r.format); if (r.kind == 1) ci.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  if (r.kind && r.depth) throw std::runtime_error("profundidad en cubo o volumen: sin construir"); if (r.kind == 1) r.h = r.w;
  r.levels = std::max<u32>(1, std::min<u32>(r.levels, 15)); while (r.levels > 1 && (std::max(r.w, r.h) >> (r.levels - 1)) == 0) --r.levels;
  ci.extent = {r.w, r.h, r.dz}; ci.mipLevels = r.levels; ci.arrayLayers = r.layers; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, ci.format, &fp);
  if (r.depth) { if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) throw std::runtime_error("profundidad sin soporte"); ci.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; r.paintable = true; }
  else if (!r.kind && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) { ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; r.paintable = true; }
  if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) throw std::runtime_error("formato sin soporte en esta grafica");
  VK(vkCreateImage(dev, &ci, nullptr, &r.img));
  VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, r.img, &mr);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = mr.size; ai.memoryTypeIndex = mem_type(mr.memoryTypeBits, 0);
  VK(vkAllocateMemory(dev, &ai, nullptr, &r.mem)); VK(vkBindImageMemory(dev, r.img, r.mem, 0));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = r.img; vi.viewType = r.kind == 2 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
  vi.subresourceRange = {aspect_of(r), 0, 1, 0, 1};
  VK(vkCreateImageView(dev, &vi, nullptr, &r.view));
  vi.subresourceRange.levelCount = r.levels; vi.subresourceRange.layerCount = r.layers;  // de aquí en adelante: todos los niveles
  auto c = fuera({}, {r.img});  // todo vive en GENERAL: vale para pintar, muestrear y copiar
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = r.img; b.subresourceRange = vi.subresourceRange; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  if (r.depth) { VkClearDepthStencilValue zero{1.0f, 0}; ordena(c), vkCmdClearDepthStencilImage(c, r.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &vi.subresourceRange); }
  else { VkClearColorValue zero{}; ordena(c), vkCmdClearColorImage(c, r.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &vi.subresourceRange); }
  if (lineal) flow_close_espera(waits_lineal);
}
// El marco de un dibujo: este color con (o sin) esa profundidad. Se hace una vez y se recuerda.
inline VkFramebuffer frame_for(Res* color, Res* depth) {
  Res& owner = color ? *color : *depth; const VkImage key = color ? (depth ? depth->img : VK_NULL_HANDLE) : depth->img;
  auto it = owner.fbs.find(key); if (it != owner.fbs.end()) return it->second;
  VkImageView at[2]; u32 n = 0; if (color) at[n++] = color->view; if (depth) at[n++] = depth->view;
  VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = pass_for(color ? vkfmt(color->format) : VK_FORMAT_UNDEFINED, depth ? vkfmt(depth->format) : VK_FORMAT_UNDEFINED);
  fi.attachmentCount = n; fi.pAttachments = at; fi.layers = 1;
  fi.width = color && depth ? std::min(color->w, depth->w) : color ? color->w : depth->w; fi.height = color && depth ? std::min(color->h, depth->h) : color ? color->h : depth->h;
  VkFramebuffer f; VK(vkCreateFramebuffer(dev, &fi, nullptr, &f)); return owner.fbs[key] = f;
}
// El marco que Linux tiene puesto: color (puede faltar: sombras) y profundidad (puede faltar: escritorio).
struct Frame { Res* color = nullptr; Res* depth = nullptr; VkFramebuffer fb = VK_NULL_HANDLE; u32 w = 0, h = 0; VkFormat cf = VK_FORMAT_UNDEFINED, df = VK_FORMAT_UNDEFINED; bool ok = false; };
inline VkComponentSwizzle sw(u32 s) {
  switch (s) { case 0: return VK_COMPONENT_SWIZZLE_R; case 1: return VK_COMPONENT_SWIZZLE_G; case 2: return VK_COMPONENT_SWIZZLE_B; case 3: return VK_COMPONENT_SWIZZLE_A;
               case 4: return VK_COMPONENT_SWIZZLE_ZERO; default: return VK_COMPONENT_SWIZZLE_ONE; }
}
inline VkImageView swizzled_view(Res& r, u32 swz, u32 first_level = 0, u32 last_level = 255) {
  first_level = std::min(first_level, r.levels - 1); last_level = std::max(first_level, std::min(last_level, r.levels - 1));
  const std::uint64_t key = swz | (std::uint64_t(first_level) << 16) | (std::uint64_t(last_level) << 24);
  auto it = r.swizzled.find(key); if (it != r.swizzled.end()) return it->second;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = r.img; vi.viewType = r.kind == 1 ? VK_IMAGE_VIEW_TYPE_CUBE : r.kind == 2 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D; vi.format = vkfmt(r.format);
  vi.components = {sw(swz & 7), sw((swz >> 3) & 7), sw((swz >> 6) & 7), sw((swz >> 9) & 7)};
  vi.subresourceRange = {r.depth ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), first_level, last_level - first_level + 1, 0, r.layers};
  if (r.depth) vi.components = {};
  VkImageView v; VK(vkCreateImageView(dev, &vi, nullptr, &v)); return r.swizzled[key] = v;
}

// ---- estado de un contexto de Linux
struct Ctx {
  std::map<u32, std::vector<u32>> obj[16];
  u32 bound[16] = {}; u32 shader[6] = {};
  std::vector<u32> fb, vb, ib, viewport, scissor; float blend_color[4] = {};
  std::vector<u32> consts[2], views[2], samplers[2]; float clip[32] = {}; u32 stipple[32] = {};  // planos de recorte del usuario (8 x 4)
  std::map<u32, int> shader_of;   // nombre que este programa le dio al sombreador -> sombreador traducido
  struct Trozos { std::string texto; u32 total = 0; }; std::map<u32, Trozos> a_medias;   // sombreadores que aun no llegan enteros
  u32 stencil_ref = 0;            // referencia de plantilla: delante en el byte bajo, atrás en el siguiente
};
inline std::map<u32, Ctx> ctxs;
inline std::map<std::string, int> shader_index;          // texto TGSI -> número de archivo SPIR-V
inline std::map<int, VkShaderModule> modules; inline std::string spv_dir;
inline std::vector<mundox_gl::Shader> own; inline std::map<std::string, int> own_index; inline std::uint64_t own_translated = 0, own_recalled = 0;
inline std::map<std::vector<u32>, VkPipeline> pipelines;  // lo aprendido: una receta por forma de pintar
inline std::map<std::vector<u32>, VkSampler> vk_samplers;   // por contenido: el mismo estado da el mismo muestreador, lo pida quien lo pida
inline Buf uniforms;
inline Res white, white_cube, white_3d;  // relleno blanco para muestreadores sin textura (plano, cubo, volumen)
inline std::uint64_t draws = 0, skipped = 0;
inline std::map<VkFramebuffer, std::uint64_t> draws_on;

inline std::map<std::string, VkShaderModule> modules_fs; inline VkBool32 can_clamp = VK_FALSE;
inline bool can_wire = false, can_wide = false, can_bias_clamp = false, can_logic = false, can_last_vertex = false;  // lo que esta gráfica ofrece (se mira al arrancar)
inline VkShaderModule module(int index, bool vert);
// Modo de relleno efectivo (0 lleno, 1 líneas, 2 puntos). OpenGL deja pedir uno para la cara delantera y otro para la
// trasera; la gráfica tiene uno solo: se toma el de la cara que NO se descarta.
inline u32 eff_fill(u32 r0) { u32 fill = (r0 >> 10) & 3; const u32 back = (r0 >> 12) & 3, cull = (r0 >> 8) & 3; if (cull == 1) fill = back; else if (cull != 2 && fill == 0 && back != 0) fill = back; return fill; }
// variante del sombreador de vértices para este dibujo: tamaño de punto (si se dibujan puntos) y rellenos para lo que
// el sombreador de color lee y este no escribe. Se traduce una vez por combinación y se recuerda.
inline std::map<std::string, VkShaderModule> modules_vs;
inline bool wsi_android = false, wsi_headless = false, can_swap = false;  // pantalla directa: qué ofrece esta instalación
inline bool can_line_stipple = false;  // la gráfica sabe pintar líneas punteadas
inline bool can_clip = false;  // la gráfica deja recortar por planos del usuario
// Constantes de empuje: Vulkan sólo garantiza 128 bytes (Mali da 128; Adreno 256). Con 256 caben los planos de
// recorte (128) y la rejilla de punteado (128). Con 128 la rejilla va al principio y no se ofrecen planos de recorte.
inline u32 stipple_at = 128;
inline VkShaderModule module_vertex(int vs, int fs, bool points, float point_size, bool twoside, u32 clip_mask, u32 in_s = 0, u32 in_u = 0) {
  if (spv_dir != "-" || vs < 0 || vs >= int(own.size()) || fs < 0 || fs >= int(own.size())) return module(vs, true);
  std::set<unsigned> fill; for (unsigned loc : own[fs].locations) if (!own[vs].locations.count(loc)) fill.insert(loc);
  if (twoside && own[fs].color_in) for (unsigned loc : own[fs].locations) if ((loc == 20 || loc == 21) && !own[vs].locations.count(loc + 2)) fill.insert(loc + 2);
  if (!points && fill.empty() && !clip_mask && !in_s && !in_u) return module(vs, true);
  std::string key = std::to_string(vs) + (points ? "p" : "n"); if (points) { u32 b; std::memcpy(&b, &point_size, 4); key += std::to_string(b); } for (unsigned l : fill) key += "," + std::to_string(l); key += "c" + std::to_string(clip_mask); if (in_s || in_u) key += "i" + std::to_string(in_s) + "u" + std::to_string(in_u);
  auto it = modules_vs.find(key); if (it != modules_vs.end()) return it->second;
  auto sh = mundox_gl::TgsiSpirv::translate_vertex(own[vs].text, points, point_size, fill, clip_mask, in_s, in_u);
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = sh.spirv.size() * 4; ci.pCode = sh.spirv.data();
  VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return modules_vs[key] = m;
}
// variante de sombreado plano de un sombreador de puntos de color: se traduce una vez y se recuerda
// variante del sombreador de color para este dibujo (plano, prueba de transparencia, dos caras): se traduce una vez
inline VkShaderModule module_fragment(int index, bool flat, u32 alpha_func, u32 alpha_ref_bits, bool twoside, bool stipple) {
  if (spv_dir != "-" || index < 0 || index >= int(own.size())) return module(index, false);
  if (!own[index].color_in) flat = false, twoside = false;
  if (!flat && alpha_func == 7 && !twoside && !stipple) return module(index, false);
  const std::string key = std::to_string(index) + (flat ? "f" : "-") + (twoside ? "t" : "-") + (stipple ? "s" : "-") + std::to_string(alpha_func) + ":" + (alpha_func == 7 ? std::string() : std::to_string(alpha_ref_bits));
  auto it = modules_fs.find(key); if (it != modules_fs.end()) return it->second;
  float ref; std::memcpy(&ref, &alpha_ref_bits, 4);
  auto sh = mundox_gl::TgsiSpirv::translate_fragment(own[index].text, flat, alpha_func, ref, twoside, stipple, stipple_at);
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = sh.spirv.size() * 4; ci.pCode = sh.spirv.data();
  VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return modules_fs[key] = m;
}
inline VkShaderModule module(int index, bool vert) {
  auto it = modules.find(index); if (it != modules.end()) return it->second;
  if (spv_dir == "-") {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = own[index].spirv.size() * 4; ci.pCode = own[index].spirv.data();
    VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return modules[index] = m;
  }
  char name[512]; std::snprintf(name, sizeof name, "%s/s%02d.%s.spv", spv_dir.c_str(), index, vert ? "vert" : "frag");
  if (const char* rj = std::getenv("MOTOR_ROJO")) if (!vert && index == std::atoi(rj)) std::snprintf(name, sizeof name, "%s/rojo.frag.spv", spv_dir.c_str());
  std::ifstream f(name, std::ios::binary); std::vector<char> d((std::istreambuf_iterator<char>(f)), {});
  if (d.empty()) throw std::runtime_error(std::string("falta ") + name);
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = d.size(); ci.pCode = reinterpret_cast<const u32*>(d.data());
  VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return modules[index] = m;
}
inline VkBlendFactor factor(u32 f) {
  switch (f) {
    case 1: return VK_BLEND_FACTOR_ONE; case 2: return VK_BLEND_FACTOR_SRC_COLOR; case 3: return VK_BLEND_FACTOR_SRC_ALPHA; case 4: return VK_BLEND_FACTOR_DST_ALPHA;
    case 5: return VK_BLEND_FACTOR_DST_COLOR; case 6: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE; case 7: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 8: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 9: return VK_BLEND_FACTOR_SRC1_COLOR; case 10: return VK_BLEND_FACTOR_SRC1_ALPHA; case 0x11: return VK_BLEND_FACTOR_ZERO; case 0x12: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; case 0x14: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA; case 0x15: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x17: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR; case 0x18: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; case 0x19: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 0x1a: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; default: return VK_BLEND_FACTOR_ZERO;
  }
}
inline VkPipeline recipe(Ctx& c, u32 mode, VkFormat color_fmt, VkFormat depth_fmt) {
  const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]];
  const auto& bl = c.obj[VIRGL_OBJECT_BLEND][c.bound[VIRGL_OBJECT_BLEND]];
  const auto& rs = c.obj[VIRGL_OBJECT_RASTERIZER][c.bound[VIRGL_OBJECT_RASTERIZER]];
  const int vs = c.shader_of[c.shader[0]], fs = c.shader_of[c.shader[1]];
  const auto& dsa = c.obj[VIRGL_OBJECT_DSA][c.bound[VIRGL_OBJECT_DSA]];
  const u32 d0 = (depth_fmt != VK_FORMAT_UNDEFINED && dsa.size() > 1) ? dsa[1] : 0, r0 = rs.size() > 1 ? rs[1] : 0;
  const bool has_stencil = depth_fmt == VK_FORMAT_D24_UNORM_S8_UINT || depth_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT;
  const u32 st_front = (has_stencil && dsa.size() > 2) ? dsa[2] : 0, st_back = (has_stencil && dsa.size() > 3) ? dsa[3] : 0;
  const u32 b0 = bl.size() > 1 ? bl[1] : 0, b1 = bl.size() > 2 ? bl[2] : 0;
  const bool poly_stipple = (r0 & (1u << 22)) && mode >= 4 && eff_fill(r0) == 0;  // solo triángulos llenos
  const bool line_stipple = can_line_stipple && rs.size() > 4 && (r0 & (1u << 27)) && ((mode >= 1 && mode <= 3) || (mode >= 4 && eff_fill(r0) == 1));
  const u32 clip_mask = (can_clip && rs.size() > 4) ? (rs[4] >> 24) & 0xff : 0;
  u32 in_s = 0, in_u = 0;  // atributos que esta gráfica recibe como enteros (ver vertex_deliver)
  for (size_t i = 1; i + 3 < ve.size(); i += 4) { u32 fb_; int as_; vertex_deliver(vertex_fmt(ve[i + 3], fb_), as_); const u32 slot = u32((i - 1) / 4); if (slot < 32 && as_) (as_ == 1 ? in_s : in_u) |= 1u << slot; }
  const u32 alpha_func = (dsa.size() > 4 && (dsa[1] & (1u << 8))) ? (dsa[1] >> 9) & 7 : 7, alpha_bits = alpha_func == 7 ? 0 : dsa[4];
  std::vector<u32> key = {u32(vs), u32(fs), mode, alpha_func, alpha_bits, clip_mask, in_s, in_u, line_stipple ? (rs[4] & 0xffffff) | (1u << 31) : 0, bl.size() > 3 ? bl[3] : 0, r0, u32(color_fmt), u32(depth_fmt), d0 & 0x1f, st_front, st_back, b0 & 2, (b0 & 2) ? (b1 & 15) : 0,
                          (mode == 0 || eff_fill(r0) == 2) && rs.size() > 2 ? rs[2] : 0, rs.size() > 5 ? rs[5] : 0, (r0 & (7u << 18)) && rs.size() > 8 ? rs[6] : 0, (r0 & (7u << 18)) && rs.size() > 8 ? rs[7] : 0, (r0 & (7u << 18)) && rs.size() > 8 ? rs[8] : 0};
  key.insert(key.end(), ve.begin() + (ve.empty() ? 0 : 1), ve.end());
  for (size_t i = 0; i + 2 < c.vb.size(); i += 3) key.push_back(c.vb[i]);
  auto it = pipelines.find(key); if (it != pipelines.end()) return it->second;
  // el sombreador de puntos pide entradas que este dibujo no trae: no hay receta (no se manda a la gráfica)
  if (spv_dir == "-" && vs >= 0 && vs < int(own.size())) {
    std::set<u32> given; for (size_t i = 1, loc = 0; i + 3 < ve.size(); i += 4, ++loc) given.insert(u32(loc));
    for (unsigned in : own[vs].inputs) if (!given.count(in)) return pipelines[key] = VK_NULL_HANDLE;
    for (unsigned sm : own[vs].samplers) if (sm >= 4) return pipelines[key] = VK_NULL_HANDLE;   // más texturas de las que el motor ofrece
    if (fs >= 0 && fs < int(own.size())) for (unsigned sm : own[fs].samplers) if (sm >= 8) return pipelines[key] = VK_NULL_HANDLE;
  }

  VkPipelineShaderStageCreateInfo st[2]{};
  st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; st[0].pName = st[1].pName = "main";
  float psize = 1.0f; if (rs.size() > 2) std::memcpy(&psize, &rs[2], 4); if (!(psize >= 1.0f && psize <= 256.0f)) psize = 1.0f;
  st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = module_vertex(vs, fs, mode == 0 || eff_fill(r0) == 2, psize, (r0 >> 5) & 1, clip_mask, in_s, in_u); st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = module_fragment(fs, r0 & 1, alpha_func, alpha_bits, (r0 >> 5) & 1, poly_stipple);
  std::vector<VkVertexInputAttributeDescription> at; std::map<u32, VkVertexInputBindingDescription> bd;
  for (size_t i = 1; i + 3 < ve.size() + 0 && i + 3 <= ve.size() - 0; i += 4) {
    if (i + 3 >= ve.size()) break;
    const u32 off = ve[i], div = ve[i + 1], vbi = ve[i + 2], fmt = ve[i + 3];
    u32 fb_; const VkFormat vf_ = vertex_fmt(fmt, fb_); if (vf_ == VK_FORMAT_UNDEFINED) return pipelines[key] = VK_NULL_HANDLE;  // formato de vértice sin regla: no hay receta
    int as_ = 0; const VkFormat give_ = vertex_deliver(vf_, as_); if (give_ == VK_FORMAT_UNDEFINED || (as_ && (i - 1) / 4 >= 32)) return pipelines[key] = VK_NULL_HANDLE;
    at.push_back({u32((i - 1) / 4), vbi, give_, off});
    bd[vbi] = {vbi, vbi * 3 < c.vb.size() ? c.vb[vbi * 3] : 0, div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
  }
  std::vector<VkVertexInputBindingDescription> bds; for (auto& [k, v] : bd) bds.push_back(v);
  VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vin.vertexBindingDescriptionCount = u32(bds.size()); vin.pVertexBindingDescriptions = bds.data(); vin.vertexAttributeDescriptionCount = u32(at.size()); vin.pVertexAttributeDescriptions = at.data();
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  static const VkPrimitiveTopology topo[] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                             VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN};
  ia.topology = topo[mode < 7 ? mode : 4];
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vp.viewportCount = 1; vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo ra{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; ra.polygonMode = VK_POLYGON_MODE_FILL; ra.lineWidth = 1;
  // caras: 0 ninguna, 1 la de delante, 2 la de atrás; el sentido de giro lo dice Linux (bit 15 = antihorario es delante)
  const u32 cull = (r0 >> 8) & 3; ra.cullMode = cull == 1 ? VK_CULL_MODE_FRONT_BIT : cull == 2 ? VK_CULL_MODE_BACK_BIT : cull == 3 ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE;
  ra.frontFace = (r0 & (1u << 15)) ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
  if (const char* e = std::getenv("MOTOR_CARAS")) { if (e[0] == '0') ra.cullMode = VK_CULL_MODE_NONE; if (e[0] == 'i') ra.frontFace = ra.frontFace == VK_FRONT_FACE_CLOCKWISE ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE; }
  ra.depthClampEnable = (r0 & 2) ? VK_FALSE : can_clamp;  // bit 1 = recortar por profundidad
  // relleno: 0 lleno, 1 líneas, 2 puntos (se toma el de la cara de delante); grosor de línea; desplazamiento de profundidad
  const u32 fill = eff_fill(r0); if (can_wire && fill == 1) ra.polygonMode = VK_POLYGON_MODE_LINE; else if (can_wire && fill == 2) ra.polygonMode = VK_POLYGON_MODE_POINT;
  if (rs.size() > 5) { float lw; std::memcpy(&lw, &rs[5], 4); if (can_wide && lw >= 1.0f && lw <= 64.0f) ra.lineWidth = lw; }
  const bool is_tri = mode >= 4, is_line = mode >= 1 && mode <= 3;
  const bool offset_on = rs.size() > 8 && ((fill == 0 && is_tri && (r0 & (1u << 20))) || ((fill == 1 || is_line) && (r0 & (1u << 18))) || ((fill == 2 || mode == 0) && (r0 & (1u << 19))));
  if (offset_on) { float units, scale, clamp; std::memcpy(&units, &rs[6], 4); std::memcpy(&scale, &rs[7], 4); std::memcpy(&clamp, &rs[8], 4); ra.depthBiasEnable = VK_TRUE; ra.depthBiasConstantFactor = units; ra.depthBiasSlopeFactor = scale; ra.depthBiasClamp = can_bias_clamp ? clamp : 0.0f; }
  VkPipelineRasterizationProvokingVertexStateCreateInfoEXT pv{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
  if (can_last_vertex && !(r0 & (1u << 4))) { pv.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT; ra.pNext = &pv; }  // OpenGL: el color plano lo da el último punto
  // líneas punteadas: patrón de 16 bits y factor de repetición, tal como los pide OpenGL
  VkPipelineRasterizationLineStateCreateInfoEXT lst{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO_EXT};
  if (line_stipple) { lst.lineRasterizationMode = VK_LINE_RASTERIZATION_MODE_BRESENHAM_EXT; lst.stippledLineEnable = VK_TRUE; lst.lineStippleFactor = ((rs[4] >> 16) & 0xff) + 1; lst.lineStipplePattern = std::uint16_t(rs[4] & 0xffff); lst.pNext = ra.pNext; ra.pNext = &lst; }
  VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  dss.depthTestEnable = d0 & 1; dss.depthWriteEnable = (d0 >> 1) & 1; dss.depthCompareOp = VkCompareOp((d0 >> 2) & 7); dss.maxDepthBounds = 1;
  // plantilla: bit 0 activa; 1-3 comparación; 4-6 si falla; 7-9 si pasa; 10-12 si falla la profundidad; 13-20 máscara de lectura; 21-28 de escritura
  auto stencil = [](u32 w) { static const VkStencilOp op[8] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP, VK_STENCIL_OP_INVERT};
    VkStencilOpState o{}; o.compareOp = VkCompareOp((w >> 1) & 7); o.failOp = op[(w >> 4) & 7]; o.passOp = op[(w >> 7) & 7]; o.depthFailOp = op[(w >> 10) & 7]; o.compareMask = (w >> 13) & 0xff; o.writeMask = (w >> 21) & 0xff; return o; };
  if (st_front & 1) { dss.stencilTestEnable = VK_TRUE; dss.front = stencil(st_front); dss.back = (st_back & 1) ? stencil(st_back) : dss.front; }
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState ba{};
  const u32 s2 = bl.size() > 3 ? bl[3] : (0xfu << 27);
  ba.blendEnable = s2 & 1; ba.colorBlendOp = VkBlendOp((s2 >> 1) & 7); ba.srcColorBlendFactor = factor((s2 >> 4) & 31); ba.dstColorBlendFactor = factor((s2 >> 9) & 31);
  ba.alphaBlendOp = VkBlendOp((s2 >> 14) & 7); ba.srcAlphaBlendFactor = factor((s2 >> 17) & 31); ba.dstAlphaBlendFactor = factor((s2 >> 22) & 31);
  const u32 cm = (s2 >> 27) & 15;  // PIPE_MASK_R=1 G=2 B=4 A=8, igual que Vulkan
  ba.colorWriteMask = cm;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = color_fmt != VK_FORMAT_UNDEFINED ? 1 : 0; cb.pAttachments = &ba;
  if (can_logic && (b0 & 2)) { static const VkLogicOp lo[16] = {VK_LOGIC_OP_CLEAR, VK_LOGIC_OP_NOR, VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_COPY_INVERTED, VK_LOGIC_OP_AND_REVERSE, VK_LOGIC_OP_INVERT, VK_LOGIC_OP_XOR, VK_LOGIC_OP_NAND,
      VK_LOGIC_OP_AND, VK_LOGIC_OP_EQUIVALENT, VK_LOGIC_OP_NO_OP, VK_LOGIC_OP_OR_INVERTED, VK_LOGIC_OP_COPY, VK_LOGIC_OP_OR_REVERSE, VK_LOGIC_OP_OR, VK_LOGIC_OP_SET};
    cb.logicOpEnable = VK_TRUE; cb.logicOp = lo[b1 & 15]; ba.blendEnable = VK_FALSE; }
  VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; ds.dynamicStateCount = 4; ds.pDynamicStates = dyn;
  VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; pi.stageCount = 2; pi.pStages = st; pi.pVertexInputState = &vin; pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vp; pi.pRasterizationState = &ra; pi.pMultisampleState = &ms; pi.pColorBlendState = &cb; pi.pDynamicState = &ds; pi.layout = playout; pi.renderPass = pass_for(color_fmt, depth_fmt); if (depth_fmt != VK_FORMAT_UNDEFINED) pi.pDepthStencilState = &dss;
  return pipelines[key] = prepara_receta(pi);
}
inline bool can_border = false, can_mirror_clamp = false;
inline VkSampler sampler_for(Ctx& c, u32 handle) {
  const auto& s = c.obj[VIRGL_OBJECT_SAMPLER_STATE][handle]; const u32 s0 = s.size() > 1 ? s[1] : 0;
  const std::vector<u32> estado(s.begin() + (s.empty() ? 0 : 1), s.end());
  auto it = vk_samplers.find(estado); if (it != vk_samplers.end()) return it->second;
  // bordes: 0 repetir, 1 y 2 sujetar al borde, 3 color de borde, 4 espejo, 5-7 espejo una vez
  auto wrap = [](u32 w) { switch (w) { case 0: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; case 4: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 5: case 6: case 7: return can_mirror_clamp ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; } };
  VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  ci.addressModeU = wrap(s0 & 7); ci.addressModeV = wrap((s0 >> 3) & 7); ci.addressModeW = wrap((s0 >> 6) & 7);
  ci.minFilter = ((s0 >> 9) & 3) == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; ci.magFilter = ((s0 >> 13) & 3) == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  const u32 mip = (s0 >> 11) & 3;  // 0 el más cercano, 1 mezcla, 2 sin niveles
  ci.mipmapMode = mip == 1 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  float bias = 0, lo = 0, hi = 1000; if (s.size() > 4) { std::memcpy(&bias, &s[2], 4); std::memcpy(&lo, &s[3], 4); std::memcpy(&hi, &s[4], 4); }
  if (!(bias == bias)) bias = 0; if (!(lo == lo)) lo = 0; if (!(hi == hi)) hi = 1000;
  ci.mipLodBias = std::clamp(bias, -15.0f, 15.0f); ci.minLod = std::clamp(lo, 0.0f, 1000.0f); ci.maxLod = mip == 2 ? std::min(ci.minLod + 0.25f, 0.25f) : std::clamp(hi, ci.minLod, 1000.0f);
  if (mip == 2) ci.minLod = 0;
  if (s0 & (1u << 15)) { ci.compareEnable = VK_TRUE; ci.compareOp = VkCompareOp((s0 >> 16) & 7); }  // comparar profundidad (sombras)
  // color de borde: el exacto si la gráfica lo permite; si no, el fijo más parecido
  float bc[4] = {0, 0, 0, 0}; if (s.size() > 8) std::memcpy(bc, &s[5], 16);
  VkSamplerCustomBorderColorCreateInfoEXT cbc{VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
  const bool uses_border = (s0 & 7) == 3 || ((s0 >> 3) & 7) == 3 || ((s0 >> 6) & 7) == 3;
  if (uses_border && can_border) { std::memcpy(cbc.customBorderColor.float32, bc, 16); cbc.format = VK_FORMAT_UNDEFINED; ci.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT; ci.pNext = &cbc; }
  else ci.borderColor = bc[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK : (bc[0] + bc[1] + bc[2] > 1.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK);
  VkSampler v; VK(vkCreateSampler(dev, &ci, nullptr, &v)); return vk_samplers[estado] = v;
}

inline void upload_raw(u32 id, const u32 box[6], u32 paso, const std::uint8_t* dat, std::size_t bytes);
inline void free_resource(Res& x);
// Superficie de paso (misma forma): para copiar una superficie sobre sí misma (desplazar contenido, que es lo que hace un escritorio al mover).
// Una superficie guardada de esa forma. Si la que hay todavía aparece en los lienzos abiertos, usarla obligaría a cerrar uno:
// se prefiere otra igual que esté libre, y si no hay, se hace nueva (con tope).
inline std::multimap<Shape, Res>::iterator forma_libre(const Shape& f) {
  auto [a, b] = shapes.equal_range(f); std::size_t n = 0; for (auto i = a; i != b; ++i, ++n) if (!en_tramos(i->second.img)) return i;
  return n && (n >= 8 || shapes_bytes > shapes_limit / 2) ? a : shapes.end();
}
inline Res scratch_like(const Res& x, u32 w, u32 h) {
  Res t; t.target = x.target; t.format = x.format; t.bind = x.bind; t.w = w; t.h = h; t.levels = 1;
  auto known = forma_libre(Shape{t.format, t.w, t.h, 1});
  if (known != shapes.end()) { t = known->second; shapes.erase(known); shapes_bytes -= VkDeviceSize(t.w) * t.h * bpp(t.format); ++shape_hits; }
  else { make_texture(t); ++shape_new; }
  return t;
}
inline Frame frame_now(Ctx& c) {
  Frame f; const u32 ncolor = c.fb.empty() ? 0 : c.fb[0];
  if (c.fb.size() >= 3 && ncolor >= 1 && c.fb[2]) { auto sf = c.obj[VIRGL_OBJECT_SURFACE].find(c.fb[2]); if (sf != c.obj[VIRGL_OBJECT_SURFACE].end() && sf->second.size() > 1) { auto r = res.find(rid(sf->second[1])); if (r != res.end()) f.color = &r->second; } }
  if (c.fb.size() >= 2 && c.fb[1]) { auto z = c.obj[VIRGL_OBJECT_SURFACE].find(c.fb[1]); if (z != c.obj[VIRGL_OBJECT_SURFACE].end() && z->second.size() > 1) { auto r = res.find(rid(z->second[1])); if (r != res.end() && r->second.depth && r->second.img) f.depth = &r->second; } }
  if (f.color && (!f.color->img || f.color->depth || !f.color->paintable)) return f;   // color pedido pero no pintable: no hay marco
  if (!f.color && (ncolor >= 1 && c.fb.size() >= 3 && c.fb[2])) return f;
  if (!f.color && !f.depth) return f;
  f.fb = frame_for(f.color, f.depth);
  f.w = f.color && f.depth ? std::min(f.color->w, f.depth->w) : f.color ? f.color->w : f.depth->w; f.h = f.color && f.depth ? std::min(f.color->h, f.depth->h) : f.color ? f.color->h : f.depth->h;
  f.cf = f.color ? vkfmt(f.color->format) : VK_FORMAT_UNDEFINED; f.df = f.depth ? vkfmt(f.depth->format) : VK_FORMAT_UNDEFINED; f.ok = true; return f;
}
// La lista: el grupo, ya transformado, se escribe para la gráfica. Cada orden pone todo su estado.
inline void escribe_grupo(VkCommandBuffer c, const Grupo& g) {
  for (const Orden& o : g.ordenes) {
    if (o.clase == Orden::Limpia) { VkClearRect rc{{{0, 0}, {g.w, g.h}}, 0, 1}; vkCmdClearAttachments(c, o.nlimpia, g.limpiezas.data() + o.limpia0, 1, &rc); continue; }
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, o.receta);
    if (o.planos >= 0) vkCmdPushConstants(c, playout, VK_SHADER_STAGE_VERTEX_BIT, 0, 128, g.bloques[size_t(o.planos)].data());
    if (o.rejilla >= 0) vkCmdPushConstants(c, playout, VK_SHADER_STAGE_FRAGMENT_BIT, stipple_at, 128, g.bloques[size_t(o.rejilla)].data());
    vkCmdSetViewport(c, 0, 1, &o.visor); vkCmdSetScissor(c, 0, 1, &o.recorte); vkCmdSetBlendConstants(c, o.mezcla);
    vkCmdSetStencilReference(c, VK_STENCIL_FACE_FRONT_BIT, o.plantilla & 0xff); vkCmdSetStencilReference(c, VK_STENCIL_FACE_BACK_BIT, (o.plantilla >> 8) & 0xff);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, playout, 0, 2, o.ds, 0, nullptr);
    for (u32 i = 0; i < o.nenlaces; ++i) { const Enlace& e = g.enlaces[o.enlace0 + i]; vkCmdBindVertexBuffers(c, e.ranura, 1, &e.b, &e.en); }
    if (o.indexado) { vkCmdBindIndexBuffer(c, o.ib, o.ib_en, o.ancho_indice == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16); vkCmdDrawIndexed(c, o.cuenta, o.copias, o.inicio, o.sesgo, o.copia0); }
    else vkCmdDraw(c, o.cuenta, o.copias, o.inicio, o.copia0);
  }
}
inline u32 ctx_id = 0;  // contexto de la orden en curso
inline void run_submit(Ctx& c, const std::vector<u32>& w) {
  VkCommandBuffer cmd = VK_NULL_HANDLE; std::vector<VkImage> lee;
  std::vector<VkDescriptorSet> sets_used;
  for (size_t at = 0; at < w.size();) {
    const u32 head = w[at], op = head & 0xff, kind = (head >> 8) & 0xff, len = head >> 16; const u32* p = &w[at];
    if (at + 1 + len > w.size()) break;
    switch (op) {
      case VIRGL_CCMD_CREATE_OBJECT:
        if (kind == VIRGL_OBJECT_SHADER && len > 5) {
          const size_t skip = 5 + (p[5] ? 4 + size_t(p[5]) * 2 : 0);
          if (skip >= len) break;
          const char* text = reinterpret_cast<const char*>(p + 1 + skip); std::string s(text, strnlen(text, (len - skip) * 4));
          // Un sombreador largo no cabe en un envio: llega en trozos. p[3] = bytes totales en el primero (con su cero final);
          // en los siguientes, bit alto encendido y el punto exacto donde va. Se traduce cuando ya esta entero.
          const bool sigue = p[3] & 0x80000000u; const u32 cuanto = p[3] & 0x7fffffffu;
          if (sigue || s.size() + 1 < cuanto) {
            auto& t = c.a_medias[p[1]];
            if (!sigue) { t.texto.clear(); t.total = cuanto; c.shader_of[p[1]] = -1; c.obj[kind & 15][p[1]] = std::vector<u32>(p + 1, p + 1 + len); }
            else if (!t.total || cuanto != t.texto.size()) { std::fprintf(stderr, "sombreador en trozos: llego el %u y tocaba el %zu\n", cuanto, t.texto.size()); c.a_medias.erase(p[1]); break; }
            t.texto += s; if (t.texto.size() + 1 < t.total) break;
            s = std::move(t.texto); c.a_medias.erase(p[1]);
          }
          if (spv_dir == "-") {
            // Traductor propio: el texto que manda Linux -> SPIR-V, aquí mismo. Lo ya traducido se recuerda por su texto.
            auto it = own_index.find(s);
            if (it == own_index.end()) {
              try { own.push_back(mundox_gl::TgsiSpirv::translate(s)); it = own_index.emplace(s, int(own.size()) - 1).first; ++own_translated; }
              catch (const std::exception& e) { std::fprintf(stderr, "sombreador sin traducir: %s\n", e.what()); }
            } else ++own_recalled;
            c.shader_of[p[1]] = it == own_index.end() ? -1 : it->second;
          } else {
            auto it = shader_index.find(s); c.shader_of[p[1]] = it == shader_index.end() ? -1 : it->second;
            if (it == shader_index.end()) std::fprintf(stderr, "sombreador desconocido (%zu bytes)\n", s.size());
          }
        }
        if (kind != VIRGL_OBJECT_SHADER || !(p[3] & 0x80000000u)) c.obj[kind & 15][p[1]] = std::vector<u32>(p + 1, p + 1 + len);
        break;
      case VIRGL_CCMD_DESTROY_OBJECT: if (kind == VIRGL_OBJECT_SHADER) c.a_medias.erase(p[1]); c.obj[kind & 15].erase(p[1]); break;
      case VIRGL_CCMD_BIND_OBJECT: c.bound[kind & 15] = p[1]; break;
      case VIRGL_CCMD_BIND_SHADER: if (len >= 2 && p[2] < 6) c.shader[p[2]] = p[1]; break;
      case VIRGL_CCMD_SET_FRAMEBUFFER_STATE: c.fb.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_VIEWPORT_STATE: c.viewport.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_SCISSOR_STATE: c.scissor.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_VERTEX_BUFFERS: c.vb.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_INDEX_BUFFER: c.ib.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_BEGIN_QUERY: if (len >= 1) { sella(); q_active = (std::uint64_t(ctx_id) << 32) | p[1]; q_slots[q_active].clear(); } break;
      case VIRGL_CCMD_END_QUERY: if (len >= 1) { sella(); q_active = 0; } break;
      case VIRGL_CCMD_GET_QUERY_RESULT: if (len >= 1) {
        // la respuesta se deja en el búfer que Linux dio al crear la consulta: {estado 1 = lista, tamaño, resultado de 64 bits}
        auto qo = c.obj[VIRGL_OBJECT_QUERY].find(p[1]); if (qo == c.obj[VIRGL_OBJECT_QUERY].end() || qo->second.size() < 4) break;
        const std::uint64_t qk = (std::uint64_t(ctx_id) << 32) | p[1]; if (q_active == qk) { sella(); q_active = 0; }
        flow_close_espera(waits_read);
        std::uint64_t total = 0; if (q_pool) for (u32 sl : q_slots[qk]) { std::uint64_t v = 0; if (vkGetQueryPoolResults(dev, q_pool, sl, 1, 8, &v, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) total += v; }
        const u32 qtype = qo->second[1] & 0xffff; if (qtype == 1 || qtype == 2) total = total ? 1 : 0;  // "¿se vio algo?"
        auto br = res.find(rid(qo->second[3])); const u32 qoff = qo->second[2];
        if (br != res.end() && br->second.buf.p && VkDeviceSize(qoff) + 16 <= br->second.buf.size) { const u32 head[2] = {1, 8}; std::memcpy(br->second.buf.p + qoff, head, 8); std::memcpy(br->second.buf.p + qoff + 8, &total, 8); }
        ++queries_done;
      } break;
      case VIRGL_CCMD_SET_POLYGON_STIPPLE: if (len >= 32) std::memcpy(c.stipple, &p[1], 128); break;
      case VIRGL_CCMD_SET_CLIP_STATE: if (len >= 32) std::memcpy(c.clip, &p[1], 128); break;
      case VIRGL_CCMD_SET_STENCIL_REF: if (len >= 1) c.stencil_ref = p[1]; break;
      case VIRGL_CCMD_SET_BLEND_COLOR: if (len >= 4) std::memcpy(c.blend_color, p + 1, 16); break;
      case VIRGL_CCMD_SET_CONSTANT_BUFFER: if (len >= 2 && p[1] < 2) c.consts[p[1]].assign(p + 3, p + 1 + len); break;
      case VIRGL_CCMD_SET_SAMPLER_VIEWS: if (len >= 2 && p[1] < 2) { auto& v = c.views[p[1]]; if (v.size() < p[2] + len - 2) v.resize(p[2] + len - 2); for (u32 i = 0; i + 2 < len; ++i) v[p[2] + i] = p[3 + i]; } break;
      case VIRGL_CCMD_BIND_SAMPLER_STATES: if (len >= 2 && p[1] < 2) { auto& v = c.samplers[p[1]]; if (v.size() < p[2] + len - 2) v.resize(p[2] + len - 2); for (u32 i = 0; i + 2 < len; ++i) v[p[2] + i] = p[3 + i]; } break;
      case VIRGL_CCMD_CLEAR: {
        // borrar el marco actual: color y/o profundidad, entero
        if (len < 8) break;
        const Frame f = frame_now(c); if (!f.ok) { ++skipped, ++skip_at[__LINE__]; break; }
        Res* zs = f.depth; const VkFramebuffer frame = f.fb; const u32 fw = f.w, fh = f.h;
        lee.clear(); Tramo& tr = lienzo(frame, pass_for(f.cf, f.df), fw, fh, lee, {f.color ? f.color->img : VK_NULL_HANDLE, zs ? zs->img : VK_NULL_HANDLE});
        VkClearAttachment at[2]; u32 n = 0; const u32 what = p[1];
        if (f.color && (what & 0x3fc)) { at[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; at[n].colorAttachment = 0; std::memcpy(at[n].clearValue.color.float32, p + 2, 16); ++n; }
        if (zs && (what & 3)) {
          double depth = 1; std::memcpy(&depth, p + 6, 8); VkImageAspectFlags am = 0; if (what & 1) am |= VK_IMAGE_ASPECT_DEPTH_BIT; if ((what & 2) && (aspect_of(*zs) & VK_IMAGE_ASPECT_STENCIL_BIT)) am |= VK_IMAGE_ASPECT_STENCIL_BIT;
          if (am) { at[n].aspectMask = am; at[n].clearValue.depthStencil = {float(std::clamp(depth, 0.0, 1.0)), len >= 8 ? p[8] : 0}; ++n; }
        }
        if (n) { Orden o; o.clase = Orden::Limpia; o.limpia0 = u32(tr.g.limpiezas.size()); o.nlimpia = n; tr.g.limpiezas.insert(tr.g.limpiezas.end(), at, at + n); tr.g.ordenes.push_back(o); ++clears; if (f.color) f.color->touch_all(); }
        break;
      }
      case VIRGL_CCMD_RESOURCE_INLINE_WRITE: {
        // datos pequeños que Linux manda dentro de la propia orden (puntos, constantes, texturas chicas)
        if (len < 12) break;
        const u32 box[6] = {p[6], p[7], p[8], p[9], p[10], p[11]};
        next_level = p[2];
        upload_raw(rid(p[1]), box, p[4], reinterpret_cast<const std::uint8_t*>(p + 12), size_t(len - 11) * 4);
        ++inline_writes;
        break;
      }
      case VIRGL_CCMD_BLIT: {
        // copiar una caja de una superficie a otra, con cambio de tamaño o volteo si las cajas lo piden
        if (len < 21) break;
        auto d = res.find(rid(p[4])), sr = res.find(rid(p[13]));
        if (d == res.end() || sr == res.end() || !d->second.img || !sr->second.img || d->second.depth != sr->second.depth) { ++skipped, ++skip_at[__LINE__]; break; }
        Res& D = d->second; Res& S = sr->second;
        auto corner = [](int x, int w, u32 lim, int& a, int& b) { a = x; b = x + w; a = std::clamp(a, 0, int(lim)); b = std::clamp(b, 0, int(lim)); };
        VkImageBlit bl{}; int a, b;
        const u32 sl = p[14] < S.levels ? p[14] : 0, dl = p[5] < D.levels ? p[5] : 0;
        const u32 sw_ = std::max<u32>(1, S.w >> sl), sh_ = std::max<u32>(1, S.h >> sl), dw_ = std::max<u32>(1, D.w >> dl), dh_ = std::max<u32>(1, D.h >> dl);
        bl.srcSubresource = {aspect_of(S) & (S.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), sl, 0, 1}; bl.dstSubresource = {aspect_of(D) & (D.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), dl, 0, 1};
        corner(int(p[16]), int(p[19]), sw_, a, b); bl.srcOffsets[0].x = a; bl.srcOffsets[1].x = b;
        corner(int(p[17]), int(p[20]), sh_, a, b); bl.srcOffsets[0].y = a; bl.srcOffsets[1].y = b; bl.srcOffsets[1].z = 1;
        corner(int(p[7]), int(p[10]), dw_, a, b); bl.dstOffsets[0].x = a; bl.dstOffsets[1].x = b;
        corner(int(p[8]), int(p[11]), dh_, a, b); bl.dstOffsets[0].y = a; bl.dstOffsets[1].y = b; bl.dstOffsets[1].z = 1;
        if (bl.srcOffsets[0].x == bl.srcOffsets[1].x || bl.srcOffsets[0].y == bl.srcOffsets[1].y || bl.dstOffsets[0].x == bl.dstOffsets[1].x || bl.dstOffsets[0].y == bl.dstOffsets[1].y) break;
        // cubo: la cara va como capa; volumen: la rebanada va como profundidad
        if (S.kind == 1) { if (p[18] >= 6) break; bl.srcSubresource.baseArrayLayer = p[18]; } else if (S.kind == 2) { if (p[18] >= std::max<u32>(1, S.dz >> sl)) break; bl.srcOffsets[0].z = int(p[18]); bl.srcOffsets[1].z = int(p[18]) + 1; }
        if (D.kind == 1) { if (p[9] >= 6) break; bl.dstSubresource.baseArrayLayer = p[9]; } else if (D.kind == 2) { if (p[9] >= std::max<u32>(1, D.dz >> dl)) break; bl.dstOffsets[0].z = int(p[9]); bl.dstOffsets[1].z = int(p[9]) + 1; }
        if ((S.kind || D.kind) && &D == &S && sl == dl) { ++skipped, ++skip_at[__LINE__]; break; }
        if (&D == &S && sl == dl) {   // el mismo nivel sobre sí mismo: por una superficie de paso
          const u32 x0 = u32(std::min(bl.srcOffsets[0].x, bl.srcOffsets[1].x)), y0 = u32(std::min(bl.srcOffsets[0].y, bl.srcOffsets[1].y));
          const u32 tw = u32(std::abs(bl.srcOffsets[1].x - bl.srcOffsets[0].x)), th = u32(std::abs(bl.srcOffsets[1].y - bl.srcOffsets[0].y));
          Res t = scratch_like(S, tw, th); cmd = fuera({S.img}, {t.img, D.img});
          VkImageCopy c1{}; c1.srcSubresource = bl.srcSubresource; c1.dstSubresource = {bl.srcSubresource.aspectMask, 0, 0, 1}; c1.srcOffset = {int(x0), int(y0), 0}; c1.extent = {tw, th, 1};
          if (S.depth) c1.srcSubresource.aspectMask = c1.dstSubresource.aspectMask = aspect_of(S);
          ordena(cmd), vkCmdCopyImage(cmd, S.img, VK_IMAGE_LAYOUT_GENERAL, t.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c1);
          VkImageBlit b2 = bl; b2.srcSubresource.mipLevel = 0; b2.srcOffsets[0].x -= int(x0); b2.srcOffsets[1].x -= int(x0); b2.srcOffsets[0].y -= int(y0); b2.srcOffsets[1].y -= int(y0);
          ordena(cmd), vkCmdBlitImage(cmd, t.img, VK_IMAGE_LAYOUT_GENERAL, D.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b2, (!S.depth && ((p[1] >> 8) & 3) == 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST); ++blits;
          free_resource(t);
          if (dl == 0) D.touch(u32(std::min(bl.dstOffsets[0].x, bl.dstOffsets[1].x)), u32(std::min(bl.dstOffsets[0].y, bl.dstOffsets[1].y)), u32(std::max(bl.dstOffsets[0].x, bl.dstOffsets[1].x)), u32(std::max(bl.dstOffsets[0].y, bl.dstOffsets[1].y)));
          break;
        }
        cmd = fuera({S.img}, {D.img}); ordena(cmd), vkCmdBlitImage(cmd, S.img, VK_IMAGE_LAYOUT_GENERAL, D.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, (!S.depth && ((p[1] >> 8) & 3) == 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST); ++blits;
        if (dl == 0) D.touch(u32(std::min(bl.dstOffsets[0].x, bl.dstOffsets[1].x)), u32(std::min(bl.dstOffsets[0].y, bl.dstOffsets[1].y)), u32(std::max(bl.dstOffsets[0].x, bl.dstOffsets[1].x)), u32(std::max(bl.dstOffsets[0].y, bl.dstOffsets[1].y)));
        break;
      }
      case VIRGL_CCMD_RESOURCE_COPY_REGION: {
        // copia exacta, punto por punto (o byte por byte entre búferes)
        if (len < 13) break;
        auto d = res.find(rid(p[1])), sr = res.find(rid(p[6]));
        if (d == res.end() || sr == res.end()) { ++skipped, ++skip_at[__LINE__]; break; }
        Res& D = d->second; Res& S = sr->second;
        if (D.target == 0 && S.target == 0) {
          const VkDeviceSize so = p[8], n = p[11], dof = p[3];
          if (so + n <= S.buf.size && dof + n <= D.buf.size && S.buf.p && D.buf.p) { if (ocupado(D)) flow_close_espera(waits_buffer); std::memmove(D.buf.p + dof, S.buf.p + so, n); }
          break;
        }
        if (!D.img || !S.img || D.depth != S.depth || D.kind || S.kind) { ++skipped, ++skip_at[__LINE__]; break; }
        const u32 w = std::min({p[11], S.w > p[8] ? S.w - p[8] : 0, D.w > p[3] ? D.w - p[3] : 0}), h = std::min({p[12], S.h > p[9] ? S.h - p[9] : 0, D.h > p[4] ? D.h - p[4] : 0});
        if (!w || !h) break;
        if (&D == &S) {   // sobre sí misma: origen -> superficie de paso -> destino (en orden, dentro de la corriente)
          if (p[8] == p[3] && p[9] == p[4]) break;
          Res t = scratch_like(S, w, h); cmd = fuera({S.img}, {t.img, D.img});
          VkImageCopy c1{}; c1.srcSubresource = {aspect_of(S), 0, 0, 1}; c1.dstSubresource = {aspect_of(t), 0, 0, 1}; c1.srcOffset = {int(p[8]), int(p[9]), 0}; c1.extent = {w, h, 1};
          ordena(cmd), vkCmdCopyImage(cmd, S.img, VK_IMAGE_LAYOUT_GENERAL, t.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c1);
          VkImageCopy c2{}; c2.srcSubresource = c1.dstSubresource; c2.dstSubresource = c1.srcSubresource; c2.dstOffset = {int(p[3]), int(p[4]), 0}; c2.extent = {w, h, 1};
          ordena(cmd), vkCmdCopyImage(cmd, t.img, VK_IMAGE_LAYOUT_GENERAL, D.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c2);
          free_resource(t); D.touch(p[3], p[4], p[3] + w, p[4] + h); ++copies; break;
        }
        cmd = fuera({S.img}, {D.img});
        if (vkfmt(D.format) == vkfmt(S.format)) {
          VkImageCopy cp{}; cp.srcSubresource = {aspect_of(S), 0, 0, 1}; cp.dstSubresource = {aspect_of(D), 0, 0, 1}; cp.srcOffset = {int(p[8]), int(p[9]), 0}; cp.dstOffset = {int(p[3]), int(p[4]), 0}; cp.extent = {w, h, 1};
          ordena(cmd), vkCmdCopyImage(cmd, S.img, VK_IMAGE_LAYOUT_GENERAL, D.img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
        } else if (!S.depth) {
          VkImageBlit bl{}; bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
          bl.srcOffsets[0] = {int(p[8]), int(p[9]), 0}; bl.srcOffsets[1] = {int(p[8] + w), int(p[9] + h), 1}; bl.dstOffsets[0] = {int(p[3]), int(p[4]), 0}; bl.dstOffsets[1] = {int(p[3] + w), int(p[4] + h), 1};
          ordena(cmd), vkCmdBlitImage(cmd, S.img, VK_IMAGE_LAYOUT_GENERAL, D.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
        }
        D.touch(p[3], p[4], p[3] + w, p[4] + h);
        ++copies;
        break;
      }
      case VIRGL_CCMD_DRAW_VBO: {
        ++draws;
        const int vs = c.shader_of.count(c.shader[0]) ? c.shader_of[c.shader[0]] : -1, fs = c.shader_of.count(c.shader[1]) ? c.shader_of[c.shader[1]] : -1;
        const Frame f = frame_now(c);
        if (!f.ok || vs < 0 || fs < 0 || len < 7) { ++skipped, ++skip_at[__LINE__]; break; }
        Res* target = f.color; Res* zs = f.depth; const VkFramebuffer frame = f.fb; const u32 fw = f.w, fh = f.h;
        const u32 start = p[1], count = p[2], mode = p[3], indexed = p[4], instances = p[5] ? p[5] : 1, bias = p[6], first_instance = p[7];
        VkPipeline pipe = recipe(c, mode, f.cf, f.df);
        if (!pipe) { ++skipped, ++skip_at[__LINE__]; break; }
        VkDeviceSize ub_size[2] = {1024, 1024};
        if (spv_dir == "-") { const int sh[2] = {vs, fs}; for (int k = 0; k < 2; ++k) if (sh[k] >= 0 && sh[k] < int(own.size())) ub_size[k] = std::max<VkDeviceSize>(1024, (VkDeviceSize(own[sh[k]].consts) * 16 + 255) & ~VkDeviceSize(255)); }
        if (ub_size[0] + ub_size[1] > uniforms.size) { ++skipped, ++skip_at[__LINE__]; break; }
        // la gráfica está parada y se cambia de lienzo: lo que ya hay se le entrega, y pinta mientras aquí se sigue
        struct Puesta { Res* r = nullptr; const std::vector<u32>* v = nullptr; } puesta[12];
        lee.clear();   // las texturas que este dibujo lee de verdad (Linux deja puestas otras que el sombreador no usa)
        for (u32 st_ = 0; st_ < 2; ++st_) { const int sh_i = st_ == 0 ? vs : fs; const bool sabe = spv_dir == "-" && sh_i >= 0 && sh_i < int(own.size());
          for (u32 k_ = 0; k_ < (st_ ? 8u : 4u) && k_ < c.views[st_].size(); ++k_) { const u32 vh = c.views[st_][k_]; if (!vh) continue; const bool usa = !(sabe && !own[sh_i].dims.count(k_) && !own[sh_i].samplers.count(k_));
            auto vo = c.obj[VIRGL_OBJECT_SAMPLER_VIEW].find(vh); if (vo == c.obj[VIRGL_OBJECT_SAMPLER_VIEW].end()) continue; auto q = res.find(rid(vo->second[1])); if (q != res.end() && q->second.img && &q->second != target && &q->second != zs) { puesta[st_ * 4 + k_] = {&q->second, &vo->second}; if (usa) lee.push_back(q->second.img); } } }
        const VkImage pinta[2] = {target ? target->img : VK_NULL_HANDLE, zs ? zs->img : VK_NULL_HANDLE};
        if (flow_dibujos >= 64) { std::size_t en; if (!busca(frame, lee, pinta, en)) { recoge(); if (vuelan.empty()) flow_close(giro_prontas); } }
        std::uint64_t u_ini = 0; const VkDeviceSize ub_total = ub_size[0] + ub_size[1];
        if (flow_sets + 2 > 4000) flow_close(waits_full);
        while (!cabe(uniforms, u_cab, u_col, ub_total, u_ini)) { if (vuelan.empty()) flow_close(waits_full); espera_entrega(vuelan.front().num); }
        ++flow_dibujos;
        Grupo& g = lienzo(frame, pass_for(f.cf, f.df), fw, fh, lee, {pinta[0], pinta[1]}).g;
        Orden o; o.receta = pipe; o.vs = vs; o.fs = fs; o.modo = mode; o.enlace0 = u32(g.enlaces.size());
        { const auto& rs_ = c.obj[VIRGL_OBJECT_RASTERIZER][c.bound[VIRGL_OBJECT_RASTERIZER]]; if (can_clip && rs_.size() > 4 && (rs_[4] >> 24) & 0xff) o.planos = g.bloque(c.clip);
          if (rs_.size() > 1 && (rs_[1] & (1u << 22))) o.rejilla = g.bloque(c.stipple);
          if (std::getenv("MOTOR_DEPURA")) std::fprintf(stderr, "[dibujo] modo %u r0 %08x punteado %08x %08x\n", mode, rs_.size() > 1 ? rs_[1] : 0, c.stipple[0], c.stipple[1]); }
        ++draws_on[frame];
        float vp[6] = {float(fw) / 2, float(fh) / 2, 0.5f, float(fw) / 2, float(fh) / 2, 0.5f};
        if (c.viewport.size() >= 7) std::memcpy(vp, &c.viewport[1], 24);
        VkViewport v{vp[3] - vp[0], vp[4] - vp[1], 2 * vp[0], 2 * vp[1], std::clamp(vp[5] - vp[2], 0.0f, 1.0f), std::clamp(vp[5] + vp[2], 0.0f, 1.0f)};
        VkRect2D sc{{0, 0}, {fw, fh}};
        const auto& rs = c.obj[VIRGL_OBJECT_RASTERIZER][c.bound[VIRGL_OBJECT_RASTERIZER]];
        if (rs.size() > 1 && (rs[1] & (1u << 14)) && c.scissor.size() >= 3) {
          const u32 minx = c.scissor[1] & 0xffff, miny = c.scissor[1] >> 16, maxx = c.scissor[2] & 0xffff, maxy = c.scissor[2] >> 16;
          sc.offset = {int(std::min(minx, fw)), int(std::min(miny, fh))};
          sc.extent = {std::min(maxx, fw) > minx ? std::min(maxx, fw) - minx : 0, std::min(maxy, fh) > miny ? std::min(maxy, fh) - miny : 0};
        }
        o.visor = v; o.recorte = sc; std::memcpy(o.mezcla, c.blend_color, 16); o.plantilla = c.stencil_ref;
        if (target) {  // lo que este dibujo puede tocar: la tijera recortada por el visor (nada se pinta fuera de los dos)
          const float vx0 = std::min(v.x, v.x + v.width), vx1 = std::max(v.x, v.x + v.width), vy0 = std::min(v.y, v.y + v.height), vy1 = std::max(v.y, v.y + v.height);
          const float tx0 = std::max(float(sc.offset.x), std::floor(vx0)), ty0 = std::max(float(sc.offset.y), std::floor(vy0));
          const float tx1 = std::min(float(sc.offset.x) + float(sc.extent.width), std::ceil(vx1)), ty1 = std::min(float(sc.offset.y) + float(sc.extent.height), std::ceil(vy1));
          const bool wide = mode < 4;  // puntos y líneas pueden salirse un poco del visor: se toma la tijera entera
          if (wide) target->touch(u32(sc.offset.x), u32(sc.offset.y), u32(sc.offset.x) + sc.extent.width, u32(sc.offset.y) + sc.extent.height);
          else if (tx1 > tx0 && ty1 > ty0) target->touch(u32(tx0), u32(ty0), u32(tx1), u32(ty1));
        }
        if (const char* tr = std::getenv("MOTOR_TRAZA")) {
          static long left = 3; u32 id = 0; for (auto& [k, x] : res) if (&x == target) id = k;
          if (id == u32(std::atol(tr)) && left-- > 0) {
            const auto& bl = c.obj[VIRGL_OBJECT_BLEND][c.bound[VIRGL_OBJECT_BLEND]];
            std::fprintf(stderr, "traza: vs %d fs %d modo %u idx %u cuenta %u inst %u | visor %.1f %.1f %.1f %.1f | tijera %d %d %u %u | mezcla %x | vistas %zu:%u muestr %zu | const v %zu f %zu | vb",
                         vs, fs, mode, indexed, count, instances, v.x, v.y, v.width, v.height, sc.offset.x, sc.offset.y, sc.extent.width, sc.extent.height, bl.size() > 3 ? bl[3] : 0,
                         c.views[1].size(), c.views[1].empty() ? 0 : c.views[1][0], c.samplers[1].size(), c.consts[0].size(), c.consts[1].size());
            for (size_t i = 0; i + 2 < c.vb.size(); i += 3) std::fprintf(stderr, " (%u,%u,%u)", c.vb[i], c.vb[i + 1], c.vb[i + 2]);
            const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]];
            std::fprintf(stderr, " ve"); for (size_t i = 1; i < ve.size(); ++i) std::fprintf(stderr, " %u", ve[i]);
            std::fprintf(stderr, "\n");
            if (c.vb.size() >= 3) { auto r = res.find(rid(c.vb[2])); if (r != res.end() && r->second.buf.p) { std::fprintf(stderr, "   bufer %u tam %llu, datos en %u:", c.vb[2], (unsigned long long)r->second.buf.size, c.vb[1]);
              for (int k = 0; k < 16 && c.vb[1] + (k + 1) * 4 <= r->second.buf.size; ++k) { float fv; std::memcpy(&fv, r->second.buf.p + c.vb[1] + k * 4, 4); std::fprintf(stderr, " %.3f", fv); } std::fprintf(stderr, "\n"); } }
            if (indexed && c.ib.size() >= 3) { auto r = res.find(rid(c.ib[0])); if (r != res.end() && r->second.buf.p) { std::fprintf(stderr, "   indices (bufer %u tam %llu, en %u, inicio %u):", c.ib[0], (unsigned long long)r->second.buf.size, c.ib[2], start);
              for (u32 k = 0; k < 6; ++k) { std::uint16_t iv = 0; if (c.ib[2] + (start + k + 1) * 2 <= r->second.buf.size) std::memcpy(&iv, r->second.buf.p + c.ib[2] + (start + k) * 2, 2); std::fprintf(stderr, " %u", iv); } std::fprintf(stderr, " sesgo %d\n", int(bias)); } }
          }
        }
        // datos de este dibujo: constantes y texturas
        // contenido del dibujo: si otro dibujo de la corriente ya trajo exactamente lo mismo, se usan sus datos
        VkDescriptorSet ds[2]; VkDescriptorImageInfo im[12];
        for (u32 s_ = 0; s_ < 12; ++s_) {
          const u32 st_ = s_ < 4 ? 0 : 1, k_ = s_ < 4 ? s_ : s_ - 4;
          const int sh_i = st_ == 0 ? vs : fs; u32 want = 0; if (spv_dir == "-" && sh_i >= 0 && sh_i < int(own.size())) { auto dm = own[sh_i].dims.find(k_); if (dm != own[sh_i].dims.end()) want = dm->second; }
          im[s_] = {VK_NULL_HANDLE, want == 1 ? swizzled_view(white_cube, 0x688) : want == 2 ? swizzled_view(white_3d, 0x688) : white.view, VK_IMAGE_LAYOUT_GENERAL};
          const u32 sh = k_ < c.samplers[st_].size() ? c.samplers[st_][k_] : 0; const auto& pu = puesta[s_];   // la misma superficie en la que se pinta no se lee (no está definido): se da blanco
          if (pu.r && pu.r->kind == want) { const auto& v_ = *pu.v; im[s_].imageView = swizzled_view(*pu.r, v_.size() > 5 ? v_[5] : 0x688, v_.size() > 4 ? (v_[4] & 0xff) : 0, v_.size() > 4 ? ((v_[4] >> 8) & 0xff) : 255); }
          im[s_].sampler = sampler_for(c, sh);
        }
        const int alto_en = spv_dir == "-" && fs < int(own.size()) ? own[fs].alto_en : -1; const float alto = float(fh);
        std::string key; key.reserve(2100); if (alto_en >= 0) key.append(reinterpret_cast<const char*>(&alto), 4);
        for (u32 stage_i = 0; stage_i < 2; ++stage_i) { const u32 n = u32(std::min<size_t>(ub_size[stage_i], c.consts[stage_i].size() * 4)); key.append(reinterpret_cast<const char*>(&n), 4); if (n) key.append(reinterpret_cast<const char*>(c.consts[stage_i].data()), n); }
        for (u32 s_ = 0; s_ < 12; ++s_) { key.append(reinterpret_cast<const char*>(&im[s_].imageView), sizeof(VkImageView)); key.append(reinterpret_cast<const char*>(&im[s_].sampler), sizeof(VkSampler)); }
        auto known = contents.find(key);
        if (known != contents.end()) ++content_hits;
        else {
          ++content_new; flow_sets += 2;
          VkDescriptorSetLayout ls[2] = {layout0, layout1};
          VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; ai.descriptorPool = dpool; ai.descriptorSetCount = 2; ai.pSetLayouts = ls;
          VK(vkAllocateDescriptorSets(dev, &ai, ds));
          Contenido co{}; co.tex = 0xcbf29ce484222325ull; for (auto& i_ : im) for (std::uint64_t x_ : {std::uint64_t(i_.imageView), std::uint64_t(i_.sampler)}) co.tex = (co.tex ^ x_) * 0x9E3779B97F4A7C15ull, co.tex ^= co.tex >> 29;
          VkDescriptorBufferInfo ub[2]; VkWriteDescriptorSet wr[14]{}; u32 nw = 0;
          for (u32 stage_i = 0; stage_i < 2; ++stage_i) {
            const VkDeviceSize at_u = u_ini % uniforms.size + (stage_i ? ub_size[0] : 0); if (stage_i) u_cab = u_ini + ub_total;
            std::memset(uniforms.p + at_u, 0, ub_size[stage_i]);
            if (!c.consts[stage_i].empty()) std::memcpy(uniforms.p + at_u, c.consts[stage_i].data(), std::min<size_t>(ub_size[stage_i], c.consts[stage_i].size() * 4));
            if (stage_i == 1 && alto_en >= 0) std::memcpy(uniforms.p + at_u + VkDeviceSize(alto_en) * 16, &alto, 4);
            co.c[stage_i] = uniforms.p + at_u; co.n[stage_i] = u32(ub_size[stage_i]); ub[stage_i] = {uniforms.b, at_u, ub_size[stage_i]};
            wr[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[nw].dstSet = ds[0]; wr[nw].dstBinding = stage_i; wr[nw].descriptorCount = 1; wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[nw].pBufferInfo = &ub[stage_i]; ++nw;
          }
          for (u32 s_ = 0; s_ < 12; ++s_) { wr[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[nw].dstSet = ds[1]; wr[nw].dstBinding = s_ < 4 ? s_ : 12 + s_; wr[nw].descriptorCount = 1; wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr[nw].pImageInfo = &im[s_]; ++nw; }
          vkUpdateDescriptorSets(dev, nw, wr, 0, nullptr);
          co.ds[0] = ds[0]; co.ds[1] = ds[1]; known = contents.emplace(std::move(key), co).first;
        }
        { const Contenido& co = known->second; for (int k = 0; k < 2; ++k) { o.ds[k] = co.ds[k]; o.constantes[k] = co.c[k]; o.nconstantes[k] = co.n[k]; } o.texturas = co.tex; }
        bool ok = true;
        // con índices: el primero y el último punto que de verdad se usan (se leen del búfer de índices)
        u32 min_index = 0xffffffffu, max_index = 0; bool first_index_ok = false;
        if (indexed && c.ib.size() >= 3) {
          auto r = res.find(rid(c.ib[0])); const u32 isz = c.ib[1] == 4 ? 4 : 2;
          if (r != res.end() && r->second.buf.p && VkDeviceSize(c.ib[2]) + VkDeviceSize(count) * isz <= r->second.buf.size) {
            const std::uint8_t* q = r->second.buf.p + c.ib[2];
            for (u32 k = 0; k < count; ++k) { u32 v = 0; std::memcpy(&v, q + size_t(k) * isz, isz); min_index = std::min(min_index, v); max_index = std::max(max_index, v); }
            first_index_ok = count != 0;
          }
        }
        { // cada dato de punto que la receta espera tiene que existir entero dentro de su búfer
          const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]];
          for (size_t e = 1; e + 3 < ve.size(); e += 4) {
            const size_t b = size_t(ve[e + 2]) * 3; if (b + 2 >= c.vb.size()) { ok = false; break; }
            auto r = res.find(rid(c.vb[b + 2])); if (r == res.end() || !r->second.buf.b) { ok = false; break; }
            if (VkDeviceSize(c.vb[b + 1]) + ve[e] + vertex_bytes(ve[e + 3]) > r->second.buf.size) { ok = false; break; }
          }
        }
        for (size_t i = 0; ok && i + 2 < c.vb.size(); i += 3) {
          auto r = res.find(rid(c.vb[i + 2])); if (r == res.end() || !r->second.buf.b) continue;  // ranura vacía: las que SÍ usa el dibujo ya se comprobaron arriba
          VkDeviceSize off = c.vb[i + 1]; g.enlaces.push_back({u32(i / 3), c.vb[i], r->second.buf.b, off, r->second.buf.size, r->second.buf.p});
          // tramo exacto que usa este dibujo: por punto (del primero al último) o por copia (instancias)
          bool per_instance = false; { const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]]; for (size_t e = 1; e + 3 < ve.size(); e += 4) if (ve[e + 2] == i / 3 && ve[e + 1]) per_instance = true; }
          const VkDeviceSize stride = c.vb[i];
          VkDeviceSize lo = off, hi = r->second.buf.size;
          if (stride) {
            if (per_instance) { lo = off + VkDeviceSize(first_instance) * stride; hi = off + (VkDeviceSize(first_instance) + instances) * stride + 64; }
            else if (!indexed) { lo = off + VkDeviceSize(start) * stride; hi = off + (VkDeviceSize(start) + count) * stride + 64; }
            else if (first_index_ok) { lo = off + VkDeviceSize(std::int64_t(min_index) + int(bias)) * stride; hi = off + VkDeviceSize(std::int64_t(max_index) + int(bias) + 1) * stride + 64; }
          }
          if (stride && lo > r->second.buf.size) { ok = false; break; }  // el dibujo pide puntos que no existen: no se manda a la gráfica
          if (stride && !per_instance && (!indexed || first_index_ok)) {
            // límite exacto: el ÚLTIMO punto solo necesita sus propios bytes, no un salto entero (el búfer puede acabar justo ahí)
            const std::int64_t last = indexed ? std::int64_t(max_index) + int(bias) : std::int64_t(start) + std::int64_t(count) - 1;
            const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]];
            for (size_t e = 1; ok && e + 3 < ve.size(); e += 4) if (ve[e + 2] == i / 3 && !ve[e + 1] && last >= 0 && off + VkDeviceSize(last) * stride + ve[e] + vertex_bytes(ve[e + 3]) > r->second.buf.size) ok = false;
            if (!ok) break;
          }
          use_range(r->second, lo, std::min(hi, r->second.buf.size));
        }
        if (ok && indexed) {
          auto r = c.ib.size() >= 3 ? res.find(rid(c.ib[0])) : res.end();
          if (r == res.end() || !r->second.buf.b || !first_index_ok) ok = false;  // índices fuera del búfer: no se dibuja
          else { use_range(r->second, c.ib[2], std::min<VkDeviceSize>(r->second.buf.size, VkDeviceSize(c.ib[2]) + VkDeviceSize(count) * (c.ib[1] == 4 ? 4 : 2))); o.indexado = true; o.ib = r->second.buf.b; o.ib_en = c.ib[2]; o.ib_p = r->second.buf.p; o.ancho_indice = c.ib[1] == 4 ? 4 : 2; o.sesgo = int(bias); }  // con índices, el inicio ya va en el desplazamiento del búfer (así lo hace la referencia)
        } else o.inicio = start;
        if (ok) { o.nenlaces = u32(g.enlaces.size()) - o.enlace0; o.cuenta = count; o.copias = instances; o.copia0 = first_instance; g.ordenes.push_back(o); } else g.enlaces.resize(o.enlace0);
        if (!ok && std::getenv("MOTOR_DEPURA")) { std::fprintf(stderr, "[salto] indexado=%d inicio=%u cuenta=%u min=%u max=%u bias=%d ib=%zu:", int(indexed), start, count, min_index, max_index, int(bias), c.ib.size()); for (u32 v : c.ib) std::fprintf(stderr, " %u", v); std::fprintf(stderr, " | vb:"); for (size_t i = 0; i + 2 < c.vb.size(); i += 3) { auto r = res.find(rid(c.vb[i + 2])); std::fprintf(stderr, " [salto %u desp %u tam %llu]", c.vb[i], c.vb[i + 1], r == res.end() ? 0ull : (unsigned long long)r->second.buf.size); } const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]]; for (size_t e = 1; e + 3 < ve.size(); e += 4) std::fprintf(stderr, " el(desp %u div %u buf %u fmt %u)", ve[e], ve[e + 1], ve[e + 2], ve[e + 3]); std::fprintf(stderr, "\n"); }
        if (!ok) ++skipped, ++skip_at[__LINE__];
        break;
      }
      default: break;
    }
    at += 1 + len;
  }
  if (lineal) flow_close_espera(waits_lineal);
}
// Entrega la corriente a la gráfica y sigue: no espera a que la pinte.
inline void flow_close(std::uint64_t& why) {
  if (tramos.empty()) return;
  Entrega e; for (auto& t : tramos) { cierra_tramo(t); VK(vkEndCommandBuffer(t.c)); e.c.push_back(t.c); }
  recoge(); if (!vuelan.empty()) ++giro_solapes;
  e.num = entregadas + 1; e.u_fin = u_cab; e.s_fin = s_cab; e.dp = dpool;
  if (vallas_libres.empty()) { VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VK(vkCreateFence(dev, &fi, nullptr, &e.f)); } else { e.f = vallas_libres.back(); vallas_libres.pop_back(); }
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = u32(e.c.size()); si.pCommandBuffers = e.c.data(); VK(vkQueueSubmit(queue, 1, &si, e.f));
  tramos.clear(); suelo = 0; salida_leyo = false; entregadas = e.num; vuelan.push_back(std::move(e)); ++why; flow_sets = 0; flow_staging = 0; flow_dibujos = 0; contents.clear();
  if (vuelan.size() > kVuelan) { ++giro_topes; espera_entrega(vuelan.front().num); }
  if (fondos_libres.empty()) dpool = fondo_nuevo(); else { dpool = fondos_libres.back(); fondos_libres.pop_back(); }
}
// Entrega y espera a que quede pintado: sólo para quien necesita ver el resultado.
inline void flow_close_espera(std::uint64_t& why) { flow_close(why); espera_entrega(entregadas); }

// ---- lo que llama quien tiene el motor
inline bool started = false;
inline bool start_raw() {
  if (started) return true;
  if (!load_vulkan()) { broken_why = "sin Vulkan"; return false; }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &app;
  // Pantalla directa: si la instalación de Vulkan trae superficies, se piden (la de Android en el teléfono; la "sin
  // monitor" sirve para probar el mismo camino en un servidor).
  std::vector<const char*> iexts; {
    auto enum_i = reinterpret_cast<VkResult (*)(const char*, u32*, VkExtensionProperties*)>(dlsym(vk_lib(), "vkEnumerateInstanceExtensionProperties"));
    u32 ne = 0; if (enum_i) enum_i(nullptr, &ne, nullptr); std::vector<VkExtensionProperties> ie(ne); if (enum_i && ne) enum_i(nullptr, &ne, ie.data());
    bool s0 = false, sa = false, sh = false; for (auto& e : ie) { if (!std::strcmp(e.extensionName, "VK_KHR_surface")) s0 = true; if (!std::strcmp(e.extensionName, "VK_KHR_android_surface")) sa = true; if (!std::strcmp(e.extensionName, "VK_EXT_headless_surface")) sh = true; }
    if (s0 && (sa || sh)) { iexts.push_back("VK_KHR_surface"); if (sa) iexts.push_back("VK_KHR_android_surface"); if (sh) iexts.push_back("VK_EXT_headless_surface"); wsi_android = sa; wsi_headless = sh; }
  }
  ici.enabledExtensionCount = u32(iexts.size()); ici.ppEnabledExtensionNames = iexts.data();
  if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) { broken_why = "sin Vulkan"; return false; }
  u32 n = 1; vkEnumeratePhysicalDevices(inst, &n, &phys); if (!n) { broken_why = "sin grafica Vulkan"; return false; }
  { u32 nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr); std::vector<VkQueueFamilyProperties> q(nq); vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, q.data());
    bool found = false; for (u32 i = 0; i < nq; ++i) if (q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; found = true; break; }
    if (!found) { broken_why = "sin cola de dibujo"; return false; } }
  // Lo que el escritorio usa de verdad tiene que existir en esta gráfica; si no, el motor no se anuncia.
  { const VkFormat verts[] = {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16A16_SSCALED};
    for (VkFormat f : verts) { VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, f, &fp); bool sg_ = false; const VkFormat tw_ = scaled_twin(f, sg_); VkFormatProperties ft{}; if (tw_ != VK_FORMAT_UNDEFINED) vkGetPhysicalDeviceFormatProperties(phys, tw_, &ft);
      if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) && !(ft.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) { broken_why = "formato de puntos " + std::to_string(int(f)) + " no existe en esta grafica"; return false; } }
    VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_B8G8R8A8_UNORM, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) { broken_why = "sin superficie BGRA pintable"; return false; } }
  float prio = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = qfam; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkPhysicalDeviceFeatures have{}; vkGetPhysicalDeviceFeatures(phys, &have);
  can_clamp = have.depthClamp;
  { VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp); if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depth24 = VK_FORMAT_D32_SFLOAT_S8_UINT; }
  can_wire = have.fillModeNonSolid; can_wide = have.wideLines; can_bias_clamp = have.depthBiasClamp; can_logic = have.logicOp;
  std::vector<const char*> exts; { u32 ne = 0; vkEnumerateDeviceExtensionProperties(phys, nullptr, &ne, nullptr); std::vector<VkExtensionProperties> ep(ne); vkEnumerateDeviceExtensionProperties(phys, nullptr, &ne, ep.data());
    for (auto& e : ep) {
      if (!std::strcmp(e.extensionName, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME)) { can_last_vertex = true; exts.push_back(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME); }
      if (!std::strcmp(e.extensionName, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME)) { can_border = true; exts.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME); }
      if (!std::strcmp(e.extensionName, VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME)) can_line_stipple = true;
      if (!std::strcmp(e.extensionName, "VK_KHR_swapchain")) can_swap = wsi_android || wsi_headless;
      if (!std::strcmp(e.extensionName, VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME)) { can_mirror_clamp = true; exts.push_back(VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME); }
    } }
  VkPhysicalDeviceCustomBorderColorFeaturesEXT cbf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
  VkPhysicalDeviceLineRasterizationFeaturesEXT lrf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT};
  { VkPhysicalDeviceProvokingVertexFeaturesEXT q1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT}; VkPhysicalDeviceCustomBorderColorFeaturesEXT q2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; void** tail = &f2.pNext; if (can_last_vertex) { *tail = &q1; tail = &q1.pNext; } if (can_border) { *tail = &q2; tail = &q2.pNext; }
    VkPhysicalDeviceLineRasterizationFeaturesEXT q3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES_EXT}; if (can_line_stipple) { *tail = &q3; tail = &q3.pNext; }
    vkGetPhysicalDeviceFeatures2(phys, &f2);
    if (can_line_stipple && !(q3.bresenhamLines && q3.stippledBresenhamLines)) can_line_stipple = false;
    lrf.bresenhamLines = VK_TRUE; lrf.stippledBresenhamLines = VK_TRUE;
    if (can_last_vertex && !q1.provokingVertexLast) can_last_vertex = false;
    if (can_border && !(q2.customBorderColors && q2.customBorderColorWithoutFormat)) can_border = false;
    cbf.customBorderColors = VK_TRUE; cbf.customBorderColorWithoutFormat = VK_TRUE;
    exts.clear(); if (can_last_vertex) exts.push_back(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME); if (can_border) exts.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME); if (can_mirror_clamp) exts.push_back(VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME); if (can_line_stipple) exts.push_back(VK_EXT_LINE_RASTERIZATION_EXTENSION_NAME); if (can_swap) exts.push_back("VK_KHR_swapchain"); }
  VkPhysicalDeviceProvokingVertexFeaturesEXT pvf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT}; pvf.provokingVertexLast = VK_TRUE;
  VkPhysicalDeviceFeatures feat{}; feat.fillModeNonSolid = have.fillModeNonSolid; feat.wideLines = have.wideLines; feat.depthBiasClamp = have.depthBiasClamp; feat.logicOp = have.logicOp; feat.depthClamp = have.depthClamp; feat.dualSrcBlend = have.dualSrcBlend; feat.robustBufferAccess = have.robustBufferAccess; feat.occlusionQueryPrecise = have.occlusionQueryPrecise; feat.shaderClipDistance = have.shaderClipDistance; can_clip = have.shaderClipDistance;
  { VkPhysicalDeviceProperties pp{}; vkGetPhysicalDeviceProperties(phys, &pp); if (pp.limits.maxPushConstantsSize < 256) { stipple_at = 0; can_clip = false; } }
  q_precise = have.occlusionQueryPrecise;  // leer fuera de un búfer nunca es un fallo de la gráfica
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qi; dci.pEnabledFeatures = &feat; dci.enabledExtensionCount = u32(exts.size()); dci.ppEnabledExtensionNames = exts.data(); { void** tail = const_cast<void**>(&dci.pNext); if (can_last_vertex) { *tail = &pvf; tail = &pvf.pNext; } if (can_border) { *tail = &cbf; tail = &cbf.pNext; } if (can_line_stipple) { *tail = &lrf; tail = &lrf.pNext; } }
  if (vkCreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) { broken_why = "la grafica no abre"; return false; }
  { VkQueryPoolCreateInfo qi2{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; qi2.queryType = VK_QUERY_TYPE_OCCLUSION; qi2.queryCount = q_size; if (vkCreateQueryPool(dev, &qi2, nullptr, &q_pool) != VK_SUCCESS) q_pool = VK_NULL_HANDLE; }
  vkGetDeviceQueue(dev, qfam, 0, &queue); recetas_abre();
  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = qfam; pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VK(vkCreateCommandPool(dev, &pci, nullptr, &pool));
  VkAttachmentDescription ad{}; ad.format = VK_FORMAT_B8G8R8A8_UNORM; ad.samples = VK_SAMPLE_COUNT_1_BIT; ad.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ad.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; ad.initialLayout = ad.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
  VkAttachmentReference ar{0, VK_IMAGE_LAYOUT_GENERAL}; VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ar;
  VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rpi.attachmentCount = 1; rpi.pAttachments = &ad; rpi.subpassCount = 1; rpi.pSubpasses = &sp; VK(vkCreateRenderPass(dev, &rpi, nullptr, &pass));
  VkDescriptorSetLayoutBinding b0[2] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}, {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
  VkDescriptorSetLayoutCreateInfo l0{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; l0.bindingCount = 2; l0.pBindings = b0; VK(vkCreateDescriptorSetLayout(dev, &l0, nullptr, &layout0));
  VkDescriptorSetLayoutBinding b1[12]; for (u32 i = 0; i < 12; ++i) b1[i] = {i < 4 ? i : 12 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VkShaderStageFlags(i < 4 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT), nullptr};
  VkDescriptorSetLayoutCreateInfo l1{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; l1.bindingCount = 12; l1.pBindings = b1; VK(vkCreateDescriptorSetLayout(dev, &l1, nullptr, &layout1));
  VkDescriptorSetLayout ls[2] = {layout0, layout1}; VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 2; pli.pSetLayouts = ls; VkPushConstantRange pcr[2] = {{VK_SHADER_STAGE_VERTEX_BIT, 0, 128}, {VK_SHADER_STAGE_FRAGMENT_BIT, 128, 128}}; pli.pushConstantRangeCount = 2; pli.pPushConstantRanges = pcr;
  if (stipple_at == 0) { pcr[0] = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128}; pli.pushConstantRangeCount = 1; }  // 8 planos de recorte
  VK(vkCreatePipelineLayout(dev, &pli, nullptr, &playout));
  dpool = fondo_nuevo();
  uniforms = make_buf(MXGL_CONSTANTES, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  white.format = VIRGL_FORMAT_R8G8B8A8_UNORM; white.w = white.h = 1; make_texture(white);
  white_cube.format = white_3d.format = VIRGL_FORMAT_R8G8B8A8_UNORM; white_cube.w = white_cube.h = white_3d.w = white_3d.h = 1; white_cube.kind = 1; white_cube.layers = 6; white_3d.kind = 2; make_texture(white_cube); make_texture(white_3d);
  return started = true;
}
inline void free_resource(Res& x) {
  if (x.img && !x.kind && shapes_bytes < shapes_limit) {  // la superficie se guarda por su forma: la próxima igual ya está hecha
    shapes_bytes += VkDeviceSize(x.w) * x.h * bpp(x.format); shapes.emplace(Shape{x.format, x.w, x.h, x.levels}, x); x = Res{}; return;
  }
  if (x.buf.b && !x.img) { retira(x.buf); x = Res{}; recoge(); return; }
  Garbage g; g.fb = x.fb; for (auto& [k, v] : x.fbs) g.fbs.push_back(v); for (auto& [k, v] : x.swizzled) g.views.push_back(v); if (x.view) g.views.push_back(x.view);
  g.img = x.img; g.mem = x.mem; g.buf = x.buf.b; g.bmem = x.buf.m;
  basura(std::move(g)); x = Res{}; recoge();   // si nada la usa, se suelta ya
}
// RESOURCE_CREATE_3D: id, destino, formato, bind, ancho, alto
inline void resource_create_raw(u32 id, u32 target, u32 format, u32 bind, u32 w, u32 h) {
  auto old = res.find(rid(id)); if (old != res.end()) free_resource(old->second);  // el id se reutiliza: lo viejo se suelta entero
  Res& x = res[id]; x.target = target; x.format = format; x.bind = bind; x.w = std::max<u32>(1, w); x.h = std::max<u32>(1, h); x.levels = std::max<u32>(1, next_levels); next_levels = 1;
  x.kind = target == 4 ? 1 : target == 3 ? 2 : 0; x.dz = x.kind == 2 ? std::clamp<u32>(next_depth, 1, 2048) : 1; x.layers = x.kind == 1 ? 6 : 1; next_depth = 1; next_layers = 1;
  if (target == 6 || target == 7 || target == 8) throw std::runtime_error("arreglos de texturas: sin construir");
  if (x.target == 0) {
    const VkDeviceSize size = std::max<u32>(x.w, 16); auto sp = spare.find(size);
    if (sp != spare.end()) { x.buf = sp->second; spare.erase(sp); std::memset(x.buf.p, 0, size); ++versions_reused; }
    else x.buf = make_buf(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  } else {
    { u32 lv = std::max<u32>(1, std::min<u32>(x.levels, 15)); while (lv > 1 && (std::max(x.w, x.h) >> (lv - 1)) == 0) --lv; x.levels = lv; }
    auto known = x.kind ? shapes.end() : forma_libre(Shape{x.format, x.w, x.h, x.levels});
    if (known != shapes.end()) {
      // misma forma: la superficie ya existe; sólo se limpia (en orden, dentro de la corriente)
      const u32 target_ = x.target, bind_ = x.bind; x = known->second; x.target = target_; x.bind = bind_; shapes.erase(known);
      shapes_bytes -= VkDeviceSize(x.w) * x.h * bpp(x.format); ++shape_hits;
      auto cb = fuera({}, {x.img}); VkImageSubresourceRange all{aspect_of(x), 0, x.levels, 0, 1};
      if (x.depth) { VkClearDepthStencilValue one{1.0f, 0}; ordena(cb), vkCmdClearDepthStencilImage(cb, x.img, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &all); }
      else { VkClearColorValue zero{}; ordena(cb), vkCmdClearColorImage(cb, x.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all); }
      if (lineal) flow_close_espera(waits_lineal);
    } else { make_texture(x); ++shape_new; }
    x.touch_all();
  }
}
inline void resource_destroy_raw(u32 id) { auto it = res.find(rid(id)); if (it != res.end()) { free_resource(it->second); res.erase(it); } }
// TRANSFER_TO_HOST_3D: caja x,y,z,w,h,d; paso de fila (0 = el del recurso entero); datos = filas con ese paso.
// Profundidad y plantilla tal como las sube y las lee Linux: 4 bytes por punto (profundidad en los 24 bits bajos,
// plantilla en el byte alto), o 2 bytes (Z16), o un decimal de 4 bytes (Z32F). En la gráfica son dos planos aparte.
inline void upload_depth(Res& x, u32 level, const u32 box[6], size_t salto, const std::uint8_t* dat, std::size_t bytes) {
  const VkFormat vf = vkfmt(x.format); const u32 w = box[3], h = box[4]; const size_t punto = bpp(x.format);
  if (bytes < (size_t(h) - 1) * salto + size_t(w) * punto) return;
  const bool z24 = x.format == VIRGL_FORMAT_Z24_UNORM_S8_UINT || x.format == VIRGL_FORMAT_Z24X8_UNORM; const bool has_s = (aspect_of(x) & VK_IMAGE_ASPECT_STENCIL_BIT) && x.format == VIRGL_FORMAT_Z24_UNORM_S8_UINT;
  const size_t zpunto = vf == VK_FORMAT_D16_UNORM ? 2 : 4;
  Buf zb = make_buf(size_t(w) * h * zpunto + 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT); Buf sb{}; if (has_s) sb = make_buf(size_t(w) * h + 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  for (u32 row = 0; row < h; ++row) for (u32 col = 0; col < w; ++col) {
    const std::uint8_t* q = dat + row * salto + size_t(col) * punto;
    if (z24) { u32 v; std::memcpy(&v, q, 4); if (vf == VK_FORMAT_D24_UNORM_S8_UINT) { const u32 d = v & 0xffffffu; std::memcpy(zb.p + (size_t(row) * w + col) * 4, &d, 4); } else { const float d = float(v & 0xffffffu) / 16777215.0f; std::memcpy(zb.p + (size_t(row) * w + col) * 4, &d, 4); }
               if (has_s) sb.p[size_t(row) * w + col] = std::uint8_t(v >> 24); }
    else std::memcpy(zb.p + (size_t(row) * w + col) * zpunto, q, zpunto);
  }
  auto c = fuera({}, {x.img}); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, level, 0, 1}; rg.imageOffset = {int(box[0]), int(box[1]), 0}; rg.imageExtent = {w, h, 1};
  ordena(c), vkCmdCopyBufferToImage(c, zb.b, x.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
  if (has_s) { rg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; ordena(c), vkCmdCopyBufferToImage(c, sb.b, x.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg); }
  Garbage g; g.buf = zb.b; g.bmem = zb.m; basura(std::move(g)); if (has_s) { Garbage g2; g2.buf = sb.b; g2.bmem = sb.m; basura(std::move(g2)); }
  flow_staging += size_t(w) * h * 5; if (lineal) flow_close_espera(waits_lineal); else if (flow_staging > (96u << 20)) flow_close_espera(waits_full);
}
// Lo copiado queda a la vista de la CPU.
inline void para_cpu(VkCommandBuffer c) { VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_HOST_READ_BIT; vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, nullptr, 0, nullptr); }
inline bool read_depth(Res& x, u32 bx, u32 by, u32 bw, u32 bh, std::vector<std::uint8_t>& out) {
  const VkFormat vf = vkfmt(x.format); const size_t punto = bpp(x.format), zpunto = vf == VK_FORMAT_D16_UNORM ? 2 : 4;
  const bool z24 = x.format == VIRGL_FORMAT_Z24_UNORM_S8_UINT || x.format == VIRGL_FORMAT_Z24X8_UNORM; const bool has_s = (aspect_of(x) & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
  Buf zb = make_buf(size_t(bw) * bh * zpunto + 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT); Buf sb{}; if (has_s) sb = make_buf(size_t(bw) * bh + 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  auto c = fuera({x.img}, {}); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}; rg.imageOffset = {int(bx), int(by), 0}; rg.imageExtent = {bw, bh, 1};
  ordena(c), vkCmdCopyImageToBuffer(c, x.img, VK_IMAGE_LAYOUT_GENERAL, zb.b, 1, &rg);
  if (has_s) { rg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; ordena(c), vkCmdCopyImageToBuffer(c, x.img, VK_IMAGE_LAYOUT_GENERAL, sb.b, 1, &rg); }
  para_cpu(c); flow_close_espera(waits_read);
  out.assign(size_t(bw) * bh * punto, 0);
  for (size_t i = 0; i < size_t(bw) * bh; ++i) {
    if (z24) { u32 d; if (vf == VK_FORMAT_D24_UNORM_S8_UINT) { std::memcpy(&d, zb.p + i * 4, 4); d &= 0xffffffu; } else { float f; std::memcpy(&f, zb.p + i * 4, 4); d = u32(std::clamp(double(f), 0.0, 1.0) * 16777215.0 + 0.5); }
               const u32 v = d | (has_s ? u32(sb.p[i]) << 24 : 0); std::memcpy(out.data() + i * 4, &v, 4); }
    else std::memcpy(out.data() + i * punto, zb.p + i * zpunto, std::min(punto, zpunto));
  }
  vkDestroyBuffer(dev, zb.b, nullptr); vkFreeMemory(dev, zb.m, nullptr); if (has_s) { vkDestroyBuffer(dev, sb.b, nullptr); vkFreeMemory(dev, sb.m, nullptr); }
  return true;
}
inline void upload_raw(u32 id, const u32 box[6], u32 paso, const std::uint8_t* dat, std::size_t bytes) {
  const u32 level_in = next_level; next_level = 0; const u32 layer_stride_in = next_layer_stride; next_layer_stride = 0;
  auto it = res.find(id); if (it == res.end()) return; Res& x = it->second;
  if (x.target == 0) {
    if (ocupado(x) && box[0] < x.used_hi && VkDeviceSize(box[0]) + box[3] > x.used_lo) {
      Buf nb; auto sp = spare.find(x.buf.size);
      if (sp != spare.end()) { nb = sp->second; spare.erase(sp); ++versions_reused; }
      else nb = make_buf(x.buf.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
      std::memcpy(nb.p, x.buf.p, x.buf.size); retira(x.buf); x.buf = nb; x.pending = false; ++versions;
      if (retired_bytes > (64u << 20)) { recoge(); if (retired_bytes > (64u << 20)) flow_close_espera(waits_full); }  // tope de memoria en versiones
    }
    if (box[0] < x.buf.size) std::memcpy(x.buf.p + box[0], dat, std::min(std::min(size_t(box[3]), bytes), size_t(x.buf.size - box[0]))); return; }
  const u32 level = level_in < x.levels ? level_in : 0; const u32 lw = std::max<u32>(1, x.w >> level), lh = std::max<u32>(1, x.h >> level);
  if (!box[3] || !box[4] || box[0] + box[3] > lw || box[1] + box[4] > lh) return;
  const u32 lz = x.kind == 1 ? 6 : x.kind == 2 ? std::max<u32>(1, x.dz >> level) : 1;
  if (x.kind) {  // cubo o volumen: una cara o rebanada por vez
    if (box[2] >= lz || !box[5] || box[2] + box[5] > lz) return;
    if (box[5] > 1) { const size_t salto_ = paso ? paso : size_t(lw) * bpp(x.format), capa = layer_stride_in ? size_t(layer_stride_in) : salto_ * box[4];
      for (u32 k = 0; k < box[5]; ++k) { if (bytes < size_t(k) * capa) break; const u32 b1[6] = {box[0], box[1], box[2] + k, box[3], box[4], 1}; next_level = level_in; upload_raw(id, b1, paso, dat + size_t(k) * capa, bytes - size_t(k) * capa); }
      return; }
  }
  if (x.depth) { upload_depth(x, level, box, paso ? paso : size_t(lw) * bpp(x.format), dat, bytes); return; }
  const size_t punto = bpp(x.format), fila = size_t(box[3]) * punto, salto = paso ? paso : size_t(lw) * punto;
  const size_t need = fila * box[4]; if (bytes < (size_t(box[4]) - 1) * salto + fila) return;
  Buf st; VkDeviceSize st_at = 0; const bool big = need > MXGL_SUBIDAS / 4;
  if (big) { st = make_buf(need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT); ++stage_big; }
  else {
    if (!stage.b) stage = make_buf(MXGL_SUBIDAS, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const VkDeviceSize ocupa = (need + 15) & ~VkDeviceSize(15); std::uint64_t ini = 0;
    while (!cabe(stage, s_cab, s_col, ocupa, ini)) { if (vuelan.empty()) flow_close(waits_full); espera_entrega(vuelan.front().num); }
    st = stage; st_at = ini % stage.size; s_cab = ini + ocupa; ++stage_uses;
  }
  for (u32 row = 0; row < box[4]; ++row) std::memcpy(st.p + st_at + row * fila, dat + row * salto, fila);
  auto c = fuera({}, {x.img}); VkBufferImageCopy rg{}; rg.bufferOffset = st_at; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, x.kind == 1 ? box[2] : 0, 1}; rg.imageOffset = {int(box[0]), int(box[1]), x.kind == 2 ? int(box[2]) : 0}; rg.imageExtent = {box[3], box[4], 1};
  ordena(c), vkCmdCopyBufferToImage(c, st.b, x.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
  if (level == 0) x.touch(box[0], box[1], box[0] + box[3], box[1] + box[4]);
  if (big) { Garbage g; g.buf = st.b; g.bmem = st.m; basura(std::move(g)); flow_staging += need; }
  if (lineal) flow_close_espera(waits_lineal); else if (flow_staging > (96u << 20)) flow_close_espera(waits_full);
}
// Lee una caja de una textura (para la pantalla y para TRANSFER_FROM_HOST_3D): filas seguidas, bytes del formato.
inline Buf read_stage;  // un solo tramo para todas las lecturas (sin pedir memoria cada vez)
inline std::uint8_t* read_dst = nullptr; inline size_t read_dst_stride = 0;  // si están puestos, la lectura cae directa en esa memoria (la pantalla)
inline bool read_box_raw(u32 id, u32 bx, u32 by, u32 bw, u32 bh, std::vector<std::uint8_t>& out) {
  auto it = res.find(id); if (it == res.end()) return false; Res& x = it->second;
  if (x.target == 0) { if (bx >= x.buf.size) return false; out.assign(x.buf.p + bx, x.buf.p + std::min<VkDeviceSize>(x.buf.size, VkDeviceSize(bx) + bw)); return true; }
  if (!x.img || !bw || !bh || bx + bw > x.w || by + bh > x.h) return false;
  if (x.depth) { if (read_dst) return false; return read_depth(x, bx, by, bw, bh, out); }
  const size_t bytes = size_t(bw) * bh * bpp(x.format);
  if (read_stage.size < bytes) {
    flow_close_espera(waits_read);
    if (read_stage.b) { vkDestroyBuffer(dev, read_stage.b, nullptr); vkFreeMemory(dev, read_stage.m, nullptr); }
    read_stage = make_buf(std::max<size_t>(bytes, 4u << 20), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  }
  // la copia de vuelta va al final de la misma corriente: una sola espera para lo pintado y para la lectura
  auto c = fuera({x.img}, {}); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageOffset = {int(bx), int(by), 0}; rg.imageExtent = {bw, bh, 1};
  ordena(c), vkCmdCopyImageToBuffer(c, x.img, VK_IMAGE_LAYOUT_GENERAL, read_stage.b, 1, &rg);
  para_cpu(c); flow_close_espera(waits_read);  // quien lee necesita lo pintado: aquí, y sólo aquí, se espera
  if (read_dst) { const size_t fila = size_t(bw) * bpp(x.format); for (u32 row = 0; row < bh; ++row) std::memcpy(read_dst + size_t(row) * read_dst_stride, read_stage.p + size_t(row) * fila, fila); }
  else out.assign(read_stage.p, read_stage.p + bytes);
  return true;
}
inline void submit_raw(u32 ctx, const std::uint8_t* data, std::size_t bytes) {
  std::vector<u32> w(bytes / 4); std::memcpy(w.data(), data, w.size() * 4); ctx_id = ctx; run_submit(ctxs[ctx], w);
}
inline bool size_of(u32 id, u32& w, u32& h) { auto it = res.find(id); if (it == res.end() || !it->second.img) return false; w = it->second.w; h = it->second.h; return true; }
// Reloj del motor: tiempo real que se pasa dentro de cada puerta (para saber dónde se va el tiempo).
inline size_t recipe_limit = 384;
inline std::uint64_t ns_submit = 0, ns_upload = 0, ns_read = 0, ns_create = 0, n_read = 0, read_bytes = 0, reads_saved = 0;
struct Clock { std::uint64_t& into; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(); ~Clock() { into += std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); } };
// Puertas del motor: nada de lo que pase dentro sale como caída de la máquina.
inline void fail(const std::exception& e) { if (!broken) { broken = true; broken_why = e.what(); std::fprintf(stderr, "motor OpenGL Mundo X detenido: %s\n", e.what()); } }
inline bool start() { if (broken) return false; try { if (start_raw()) return true; } catch (const std::exception& e) { broken_why = e.what(); } broken = true; std::fprintf(stderr, "motor OpenGL Mundo X no arranca: %s\n", broken_why.c_str()); return false; }
inline void resource_create(u32 id, u32 target, u32 format, u32 bind, u32 w, u32 h) { if (broken) return; Clock k{ns_create}; try { resource_create_raw(id, target, format, bind, w, h); } catch (const std::exception& e) { res.erase(id); std::fprintf(stderr, "superficie %u sin hacer: %s\n", id, e.what()); ++unmade; } }
inline void resource_destroy(u32 id) { if (broken) return; try { resource_destroy_raw(id); } catch (const std::exception& e) { fail(e); } }
inline void upload(u32 id, const u32 box[6], u32 paso, const std::uint8_t* dat, std::size_t bytes) { if (broken) return; Clock k{ns_upload}; try { upload_raw(id, box, paso, dat, bytes); } catch (const std::exception& e) { fail(e); } }
inline bool read_box(u32 id, u32 bx, u32 by, u32 bw, u32 bh, std::vector<std::uint8_t>& out) { if (broken) return false; Clock k{ns_read}; ++n_read; read_bytes += std::uint64_t(bw) * bh * 4; try { return read_box_raw(id, bx, by, bw, bh, out); } catch (const std::exception& e) { fail(e); return false; } }
// Lectura directa a la memoria de quien pinta la pantalla: una copia menos por cuadro.
inline bool read_into(u32 id, u32 bx, u32 by, u32 bw, u32 bh, std::uint8_t* dst, std::size_t stride) {
  if (broken) return false; Clock k{ns_read}; ++n_read; read_bytes += std::uint64_t(bw) * bh * 4; std::vector<std::uint8_t> none;
  read_dst = dst; read_dst_stride = stride; bool ok = false;
  try { ok = read_box_raw(id, bx, by, bw, bh, none); } catch (const std::exception& e) { fail(e); }
  read_dst = nullptr; return ok;
}
// Lectura para la pantalla: de la caja pedida sólo se trae lo que cambió desde la última lectura.
// dst apunta al punto (0,0) de la superficie entera en la memoria de pantalla. Devuelve los puntos traídos.
inline std::uint64_t read_changed(u32 id, u32 bx, u32 by, u32 bw, u32 bh, std::uint8_t* dst, std::size_t stride, u32* box = nullptr) {
  if (broken) return 0; auto it = res.find(id); if (it == res.end() || !it->second.img) return 0; Res& x = it->second;
  const u32 x0 = std::max(bx, x.dx0), y0 = std::max(by, x.dy0), x1 = std::min(bx + bw, x.dx1), y1 = std::min(by + bh, x.dy1);
  if (x.dx1 <= x.dx0 || x.dy1 <= x.dy0 || x1 <= x0 || y1 <= y0) { ++reads_saved; return 0; }
  if (!read_into(id, x0, y0, x1 - x0, y1 - y0, dst + std::size_t(y0) * stride + std::size_t(x0) * bpp(x.format), stride)) return 0;
  // lo sucio que quedó fuera de la caja pedida sigue pendiente; si todo cabía, queda limpio
  if (x.dx0 >= bx && x.dy0 >= by && x.dx1 <= bx + bw && x.dy1 <= by + bh) x.dx0 = x.dy0 = x.dx1 = x.dy1 = 0;
  if (box) { box[0] = x0; box[1] = y0; box[2] = x1 - x0; box[3] = y1 - y0; }
  return std::uint64_t(x1 - x0) * (y1 - y0);
}
inline void touch_all(u32 id) { auto it = res.find(id); if (it != res.end()) it->second.touch_all(); }
inline void submit(u32 ctx, const std::uint8_t* data, std::size_t bytes) { if (broken) return; Clock k{ns_submit}; try { submit_raw(ctx, data, bytes); } catch (const std::exception& e) { fail(e); } }
// Al irse un programa: si las recetas guardadas ya son muchas, se sueltan todas (cada una ocupa memoria de la gráfica);
// las que sigan haciendo falta se vuelven a aprender al primer dibujo.
inline std::uint64_t recipes_dropped = 0;
inline void context_destroy(u32 ctx) {
  ctxs.erase(ctx);
  if (!started || broken || pipelines.size() < recipe_limit) return;
  try {
    std::uint64_t none = 0; flow_close_espera(none);
    for (auto& [k, p] : pipelines) if (p) vkDestroyPipeline(dev, p, nullptr);
    recipes_dropped += pipelines.size(); pipelines.clear();
    for (auto& [k, m] : modules) vkDestroyShaderModule(dev, m, nullptr); modules.clear();
    for (auto& [k, m] : modules_fs) vkDestroyShaderModule(dev, m, nullptr); modules_fs.clear();
    for (auto& [k, m] : modules_vs) vkDestroyShaderModule(dev, m, nullptr); modules_vs.clear();
  } catch (const std::exception& e) { fail(e); }
}
// Para el informe de la app: qué hizo el motor.
// La salida directa a la pantalla vive en salida.hpp.
template <class F> inline F wsi(const char* name) { return reinterpret_cast<F>(dlsym(vk_lib(), name)); }
inline std::uint64_t waits_present = 0;
inline std::string salida_json();
inline std::string stats_json() {
  std::string why; for (char ch : broken_why) why.push_back(ch == '"' || ch == '\\' || ch < 32 ? ' ' : ch);
  std::string sk; for (auto& [l, n] : skip_at) sk += std::to_string(l) + ":" + std::to_string(n) + " ";
  char b[2600]; std::snprintf(b, sizeof b, "{\"on\":%d,\"broken\":%d,\"why\":\"%s\",\"draws\":%llu,\"skipped\":%llu,\"recipes\":%zu,\"shaders_translated\":%llu,\"shaders_known\":%llu,\"unmade\":%llu,\"waits_read\":%llu,\"waits_full\":%llu,\"giro\":{\"entregas\":%llu,\"solapes\":%llu,\"prontas\":%llu,\"topes\":%llu,\"ms_espera\":%llu},\"lienzos\":{\"pasadas\":%llu,\"juntados\":%llu,\"adelantados\":%llu},\"grupos\":{\"hechos\":%llu,\"ordenes\":%llu,\"escritas\":%llu},\"recetas\":{\"hechas\":%llu,\"ms\":%.1f,\"leido\":%llu,\"escrito\":%llu,\"tiradas\":%llu},\"versions\":%llu,\"shape_hits\":%llu,\"shape_new\":%llu,\"content_hits\":%llu,\"content_new\":%llu,\"ms_submit\":%llu,\"ms_upload\":%llu,\"ms_read\":%llu,\"ms_create\":%llu,\"reads\":%llu,\"read_mb\":%llu,\"clears\":%llu,\"blits\":%llu,\"copies\":%llu,\"inline_writes\":%llu,\"reads_saved\":%llu,\"skips\":\"%s\",\"salida\":%s}",
    int(started), int(broken), why.c_str(), (unsigned long long)draws, (unsigned long long)skipped, pipelines.size(), (unsigned long long)own_translated, (unsigned long long)own_recalled, (unsigned long long)unmade,
    (unsigned long long)waits_read, (unsigned long long)waits_full, (unsigned long long)entregadas, (unsigned long long)giro_solapes, (unsigned long long)giro_prontas, (unsigned long long)giro_topes, (unsigned long long)(ns_espera / 1000000), (unsigned long long)pasadas, (unsigned long long)juntados, (unsigned long long)adelantados, (unsigned long long)grupos_escritos, (unsigned long long)ordenes_juntadas, (unsigned long long)ordenes_escritas, (unsigned long long)recetas_hechas.load(), double(recetas_ns.load()) / 1e6, (unsigned long long)recetas_leido.load(), (unsigned long long)recetas_escrito.load(), (unsigned long long)recetas_tiradas.load(), (unsigned long long)versions, (unsigned long long)shape_hits, (unsigned long long)shape_new, (unsigned long long)content_hits, (unsigned long long)content_new, (unsigned long long)(ns_submit / 1000000), (unsigned long long)(ns_upload / 1000000), (unsigned long long)(ns_read / 1000000), (unsigned long long)(ns_create / 1000000), (unsigned long long)n_read, (unsigned long long)(read_bytes >> 20), (unsigned long long)clears, (unsigned long long)blits, (unsigned long long)copies, (unsigned long long)inline_writes, (unsigned long long)reads_saved, sk.c_str(), salida_json().c_str());
  return b;
}
}  // namespace mundox_gl::motor
#include "salida.hpp"
