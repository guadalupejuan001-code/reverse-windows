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
#include <chrono>
#include <fstream>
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
#define MXGL_VK(X) X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory) X(vkBeginCommandBuffer) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkCmdBeginRenderPass) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) X(vkCmdClearColorImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) X(vkCmdEndRenderPass) X(vkCmdPipelineBarrier) X(vkCmdSetBlendConstants) X(vkCmdSetScissor) X(vkCmdSetViewport) X(vkCreateBuffer) X(vkCreateCommandPool) X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreateDevice) X(vkCreateFramebuffer) X(vkCreateGraphicsPipelines) X(vkCreateImage) X(vkCreateImageView) X(vkCreateInstance) X(vkCreatePipelineLayout) X(vkCreateRenderPass) X(vkCreateSampler) X(vkCreateShaderModule) X(vkDestroyBuffer) X(vkDestroyFramebuffer) X(vkDestroyImage) X(vkDestroyImageView) X(vkEndCommandBuffer) X(vkEnumeratePhysicalDevices) X(vkFreeCommandBuffers) X(vkFreeMemory) X(vkGetBufferMemoryRequirements) X(vkGetDeviceQueue) X(vkGetImageMemoryRequirements) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkMapMemory) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetDescriptorPool) X(vkUpdateDescriptorSets)
#define X(n) inline PFN_##n n = nullptr;
MXGL_VK(X)
#undef X
inline bool load_vulkan() {
  void* lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL); if (!lib) lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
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
struct Res {
  bool pending = false;  // un dibujo de la corriente abierta usa este búfer...
  VkDeviceSize used_lo = 0, used_hi = 0;  // ...en este tramo de bytes (lo demás se puede escribir sin esperar)
  u32 target = 0, format = 0, bind = 0, w = 0, h = 0;
  Buf buf;                                  // destino 0: búfer
  VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
  std::map<u32, VkImageView> swizzled;
};
inline std::map<u32, Res> res;
inline VkFormat vkfmt(u32 f) {
  switch (f) {
    case VIRGL_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case VIRGL_FORMAT_B8G8R8X8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case VIRGL_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case VIRGL_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
    case VIRGL_FORMAT_R8_UINT: return VK_FORMAT_R8_UINT;
    case VIRGL_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case VIRGL_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
    case VIRGL_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
    case VIRGL_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case VIRGL_FORMAT_R16G16_SSCALED: return VK_FORMAT_R16G16_SSCALED;
    case VIRGL_FORMAT_R16G16_USCALED: return VK_FORMAT_R16G16_USCALED;
    case VIRGL_FORMAT_R16G16B16A16_SSCALED: return VK_FORMAT_R16G16B16A16_SSCALED;
    default: throw std::runtime_error("formato sin regla: " + std::to_string(f));
  }
}
inline u32 bpp(u32 f) { return (f == VIRGL_FORMAT_R8_UNORM || f == VIRGL_FORMAT_R8_UINT) ? 1 : 4; }
inline VkCommandBuffer begin_cmd() {
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer c; VK(vkAllocateCommandBuffers(dev, &ai, &c));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK(vkBeginCommandBuffer(c, &bi)); return c;
}
inline void end_cmd(VkCommandBuffer c) {
  VK(vkEndCommandBuffer(c));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &c;
  VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE)); VK(vkQueueWaitIdle(queue));
  vkFreeCommandBuffers(dev, pool, 1, &c);
}
// ---- Corriente sin esperas (la regla del bus Mundo X): nadie pide permiso antes. Dibujos, subidas y
// superficies nuevas se van apuntando en una sola corriente y la gráfica los procesa juntos. Sólo se
// espera cuando alguien toca la misma cosa: leer una superficie, o escribir en un búfer que un dibujo
// pendiente todavía usa. Lo que se suelta mientras hay trabajo pendiente se destruye al cerrar la corriente.
struct Garbage { VkFramebuffer fb = VK_NULL_HANDLE; std::vector<VkImageView> views; VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory bmem = VK_NULL_HANDLE; };
inline VkCommandBuffer flow = VK_NULL_HANDLE; inline VkFramebuffer flow_pass = VK_NULL_HANDLE; inline std::vector<Garbage> garbage; inline std::vector<u32> flow_buffers;
inline VkDeviceSize flow_staging = 0; inline u32 flow_sets = 0; inline bool lineal = false;
inline std::uint64_t waits_read = 0, waits_buffer = 0, waits_full = 0, waits_lineal = 0, flow_work = 0;
inline VkCommandBuffer stream(bool outside_pass) {
  if (!flow) flow = begin_cmd();
  if (outside_pass && flow_pass) { vkCmdEndRenderPass(flow); flow_pass = VK_NULL_HANDLE; }
  ++flow_work; return flow;
}
inline void flow_close(std::uint64_t& why);
// Versiones de un búfer: si Linux escribe donde un dibujo pendiente todavía lee, no se espera: la
// escritura va a una versión nueva y el dibujo pendiente se queda con la suya. Las versiones viejas
// se reutilizan cuando la gráfica termina.
inline std::vector<Buf> retired; inline std::multimap<VkDeviceSize, Buf> spare; // Caché Mundo X del motor, en varias dimensiones a la vez. Cada cosa se reconoce por lo que ES, no por
// el nombre que Linux le puso esta vez:
//   forma     (formato, ancho, alto) -> superficie ya hecha en la gráfica (Linux las crea y suelta sin parar)
//   contenido (constantes + texturas + muestreadores de un dibujo) -> sus datos ya preparados
//   receta    (sombreadores + modo + mezcla + formato de puntos) -> pipeline          [recipe()]
//   texto     (el sombreador tal como llega) -> SPIR-V ya traducido                 [own_index]
//   tamaño    -> versión de búfer libre                                              [spare]
// y un solo tramo de memoria para todas las subidas (sin pedir memoria por cada una).
struct Shape { u32 format, w, h; bool operator<(const Shape& o) const { return std::tie(format, w, h) < std::tie(o.format, o.w, o.h); } };
inline std::multimap<Shape, Res> shapes; inline VkDeviceSize shapes_bytes = 0;
inline std::map<std::string, std::array<VkDescriptorSet, 2>> contents;
inline Buf stage; inline VkDeviceSize stage_at = 0;
inline std::uint64_t shape_hits = 0, shape_new = 0, content_hits = 0, content_new = 0, stage_uses = 0, stage_big = 0;
inline std::uint64_t versions = 0, versions_reused = 0, unmade = 0; inline VkDeviceSize retired_bytes = 0;
inline void use_range(u32 id, Res& r, VkDeviceSize lo, VkDeviceSize hi) {
  if (!r.pending) { r.pending = true; r.used_lo = lo; r.used_hi = hi; flow_buffers.push_back(id); }
  else { r.used_lo = std::min(r.used_lo, lo); r.used_hi = std::max(r.used_hi, hi); }
}
inline void drop_garbage() {
  for (auto& g : garbage) {
    if (g.fb) vkDestroyFramebuffer(dev, g.fb, nullptr);
    for (auto v : g.views) vkDestroyImageView(dev, v, nullptr);
    if (g.img) vkDestroyImage(dev, g.img, nullptr);
    if (g.mem) vkFreeMemory(dev, g.mem, nullptr);
    if (g.buf) { vkDestroyBuffer(dev, g.buf, nullptr); vkFreeMemory(dev, g.bmem, nullptr); }
  }
  garbage.clear();
}
inline void make_texture(Res& r) {
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = vkfmt(r.format);
  ci.extent = {r.w, r.h, 1}; ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (ci.format == VK_FORMAT_B8G8R8A8_UNORM || ci.format == VK_FORMAT_R8G8B8A8_UNORM) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  VK(vkCreateImage(dev, &ci, nullptr, &r.img));
  VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, r.img, &mr);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = mr.size; ai.memoryTypeIndex = mem_type(mr.memoryTypeBits, 0);
  VK(vkAllocateMemory(dev, &ai, nullptr, &r.mem)); VK(vkBindImageMemory(dev, r.img, r.mem, 0));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = r.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VK(vkCreateImageView(dev, &vi, nullptr, &r.view));
  auto c = stream(true);  // todo vive en GENERAL: vale para pintar, muestrear y copiar (prototipo)
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = r.img; b.subresourceRange = vi.subresourceRange; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  VkClearColorValue zero{}; vkCmdClearColorImage(c, r.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &vi.subresourceRange);
  if (lineal) flow_close(waits_lineal);
  if (ci.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = pass; fi.attachmentCount = 1; fi.pAttachments = &r.view; fi.width = r.w; fi.height = r.h; fi.layers = 1;
    if (ci.format == VK_FORMAT_B8G8R8A8_UNORM) VK(vkCreateFramebuffer(dev, &fi, nullptr, &r.fb));
  }
}
inline VkComponentSwizzle sw(u32 s) {
  switch (s) { case 0: return VK_COMPONENT_SWIZZLE_R; case 1: return VK_COMPONENT_SWIZZLE_G; case 2: return VK_COMPONENT_SWIZZLE_B; case 3: return VK_COMPONENT_SWIZZLE_A;
               case 4: return VK_COMPONENT_SWIZZLE_ZERO; default: return VK_COMPONENT_SWIZZLE_ONE; }
}
inline VkImageView swizzled_view(Res& r, u32 swz) {
  auto it = r.swizzled.find(swz); if (it != r.swizzled.end()) return it->second;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = r.img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = vkfmt(r.format);
  vi.components = {sw(swz & 7), sw((swz >> 3) & 7), sw((swz >> 6) & 7), sw((swz >> 9) & 7)};
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageView v; VK(vkCreateImageView(dev, &vi, nullptr, &v)); return r.swizzled[swz] = v;
}

// ---- estado de un contexto de Linux
struct Ctx {
  std::map<u32, std::vector<u32>> obj[16];
  u32 bound[16] = {}; u32 shader[6] = {};
  std::vector<u32> fb, vb, ib, viewport, scissor; float blend_color[4] = {};
  std::vector<u32> consts[2], views[2], samplers[2];
};
inline std::map<u32, Ctx> ctxs;
inline std::map<std::string, int> shader_index;          // texto TGSI -> número de archivo SPIR-V
inline std::map<u32, int> shader_of;                      // asa -> número
inline std::map<int, VkShaderModule> modules; inline std::string spv_dir;
inline std::vector<mundox_gl::Shader> own; inline std::map<std::string, int> own_index; inline std::uint64_t own_translated = 0, own_recalled = 0;
inline std::map<std::vector<u32>, VkPipeline> pipelines;  // lo aprendido: una receta por forma de pintar
inline std::map<u32, VkSampler> vk_samplers;
inline Buf uniforms; inline VkDeviceSize uniform_at = 0;
inline Res white;
inline std::uint64_t draws = 0, skipped = 0;
inline std::map<VkFramebuffer, std::uint64_t> draws_on;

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
inline VkPipeline recipe(Ctx& c, u32 mode) {
  const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]];
  const auto& bl = c.obj[VIRGL_OBJECT_BLEND][c.bound[VIRGL_OBJECT_BLEND]];
  const auto& rs = c.obj[VIRGL_OBJECT_RASTERIZER][c.bound[VIRGL_OBJECT_RASTERIZER]];
  const int vs = shader_of[c.shader[0]], fs = shader_of[c.shader[1]];
  std::vector<u32> key = {u32(vs), u32(fs), mode, bl.size() > 3 ? bl[3] : 0, rs.size() > 1 ? rs[1] : 0};
  key.insert(key.end(), ve.begin() + (ve.empty() ? 0 : 1), ve.end());
  for (size_t i = 0; i + 2 < c.vb.size(); i += 3) key.push_back(c.vb[i]);
  auto it = pipelines.find(key); if (it != pipelines.end()) return it->second;
  // el sombreador de puntos pide entradas que este dibujo no trae: no hay receta (no se manda a la gráfica)
  if (spv_dir == "-" && vs >= 0 && vs < int(own.size())) {
    std::set<u32> given; for (size_t i = 1, loc = 0; i + 3 < ve.size(); i += 4, ++loc) given.insert(u32(loc));
    for (unsigned in : own[vs].inputs) if (!given.count(in)) return pipelines[key] = VK_NULL_HANDLE;
  }

  VkPipelineShaderStageCreateInfo st[2]{};
  st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; st[0].pName = st[1].pName = "main";
  st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = module(vs, true); st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = module(fs, false);
  std::vector<VkVertexInputAttributeDescription> at; std::map<u32, VkVertexInputBindingDescription> bd;
  for (size_t i = 1; i + 3 < ve.size() + 0 && i + 3 <= ve.size() - 0; i += 4) {
    if (i + 3 >= ve.size()) break;
    const u32 off = ve[i], div = ve[i + 1], vbi = ve[i + 2], fmt = ve[i + 3];
    at.push_back({u32((i - 1) / 4), vbi, vkfmt(fmt), off});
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
  VkPipelineRasterizationStateCreateInfo ra{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; ra.polygonMode = VK_POLYGON_MODE_FILL; ra.cullMode = VK_CULL_MODE_NONE; ra.lineWidth = 1; ra.depthClampEnable = VK_TRUE;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState ba{};
  const u32 s2 = bl.size() > 3 ? bl[3] : (0xfu << 27);
  ba.blendEnable = s2 & 1; ba.colorBlendOp = VkBlendOp((s2 >> 1) & 7); ba.srcColorBlendFactor = factor((s2 >> 4) & 31); ba.dstColorBlendFactor = factor((s2 >> 9) & 31);
  ba.alphaBlendOp = VkBlendOp((s2 >> 14) & 7); ba.srcAlphaBlendFactor = factor((s2 >> 17) & 31); ba.dstAlphaBlendFactor = factor((s2 >> 22) & 31);
  const u32 cm = (s2 >> 27) & 15;  // PIPE_MASK_R=1 G=2 B=4 A=8, igual que Vulkan
  ba.colorWriteMask = cm;
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = 1; cb.pAttachments = &ba;
  VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; ds.dynamicStateCount = 3; ds.pDynamicStates = dyn;
  VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; pi.stageCount = 2; pi.pStages = st; pi.pVertexInputState = &vin; pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vp; pi.pRasterizationState = &ra; pi.pMultisampleState = &ms; pi.pColorBlendState = &cb; pi.pDynamicState = &ds; pi.layout = playout; pi.renderPass = pass;
  VkPipeline p; VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pi, nullptr, &p));
  return pipelines[key] = p;
}
inline VkSampler sampler_for(Ctx& c, u32 handle) {
  auto it = vk_samplers.find(handle); if (it != vk_samplers.end()) return it->second;
  const auto& s = c.obj[VIRGL_OBJECT_SAMPLER_STATE][handle]; const u32 s0 = s.size() > 1 ? s[1] : 0;
  auto wrap = [](u32 w) { switch (w) { case 0: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; case 4: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; } };
  VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  ci.addressModeU = wrap(s0 & 7); ci.addressModeV = wrap((s0 >> 3) & 7); ci.addressModeW = wrap((s0 >> 6) & 7);
  ci.minFilter = ((s0 >> 9) & 3) == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; ci.magFilter = ((s0 >> 13) & 3) == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; ci.maxLod = 0; ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  VkSampler v; VK(vkCreateSampler(dev, &ci, nullptr, &v)); return vk_samplers[handle] = v;
}

inline void run_submit(Ctx& c, const std::vector<u32>& w) {
  VkCommandBuffer cmd = stream(false); VkFramebuffer& in_pass = flow_pass;
  auto leave = [&] { if (in_pass) { vkCmdEndRenderPass(cmd); in_pass = VK_NULL_HANDLE; } };
  std::vector<VkDescriptorSet> sets_used;
  for (size_t at = 0; at < w.size();) {
    const u32 head = w[at], op = head & 0xff, kind = (head >> 8) & 0xff, len = head >> 16; const u32* p = &w[at];
    if (at + 1 + len > w.size()) break;
    switch (op) {
      case VIRGL_CCMD_CREATE_OBJECT:
        if (kind == VIRGL_OBJECT_SHADER && len > 5) {
          const size_t skip = 5 + (p[5] ? 4 + size_t(p[5]) * 2 : 0);
          const char* text = reinterpret_cast<const char*>(p + 1 + skip); std::string s(text, strnlen(text, (len - skip) * 4));
          if (spv_dir == "-") {
            // Traductor propio: el texto que manda Linux -> SPIR-V, aquí mismo. Lo ya traducido se recuerda por su texto.
            auto it = own_index.find(s);
            if (it == own_index.end()) {
              try { own.push_back(mundox_gl::TgsiSpirv::translate(s)); it = own_index.emplace(s, int(own.size()) - 1).first; ++own_translated; }
              catch (const std::exception& e) { std::fprintf(stderr, "sombreador sin traducir: %s\n", e.what()); }
            } else ++own_recalled;
            shader_of[p[1]] = it == own_index.end() ? -1 : it->second;
          } else {
            auto it = shader_index.find(s); shader_of[p[1]] = it == shader_index.end() ? -1 : it->second;
            if (it == shader_index.end()) std::fprintf(stderr, "sombreador desconocido (%zu bytes)\n", s.size());
          }
        }
        c.obj[kind & 15][p[1]] = std::vector<u32>(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_DESTROY_OBJECT: c.obj[kind & 15].erase(p[1]); break;
      case VIRGL_CCMD_BIND_OBJECT: c.bound[kind & 15] = p[1]; break;
      case VIRGL_CCMD_BIND_SHADER: if (len >= 2 && p[2] < 6) c.shader[p[2]] = p[1]; break;
      case VIRGL_CCMD_SET_FRAMEBUFFER_STATE: c.fb.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_VIEWPORT_STATE: c.viewport.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_SCISSOR_STATE: c.scissor.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_VERTEX_BUFFERS: c.vb.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_INDEX_BUFFER: c.ib.assign(p + 1, p + 1 + len); break;
      case VIRGL_CCMD_SET_BLEND_COLOR: if (len >= 4) std::memcpy(c.blend_color, p + 1, 16); break;
      case VIRGL_CCMD_SET_CONSTANT_BUFFER: if (len >= 2 && p[1] < 2) c.consts[p[1]].assign(p + 3, p + 1 + len); break;
      case VIRGL_CCMD_SET_SAMPLER_VIEWS: if (len >= 2 && p[1] < 2) { auto& v = c.views[p[1]]; if (v.size() < p[2] + len - 2) v.resize(p[2] + len - 2); for (u32 i = 0; i + 2 < len; ++i) v[p[2] + i] = p[3 + i]; } break;
      case VIRGL_CCMD_BIND_SAMPLER_STATES: if (len >= 2 && p[1] < 2) { auto& v = c.samplers[p[1]]; if (v.size() < p[2] + len - 2) v.resize(p[2] + len - 2); for (u32 i = 0; i + 2 < len; ++i) v[p[2] + i] = p[3 + i]; } break;
      case VIRGL_CCMD_DRAW_VBO: {
        ++draws;
        // destino: la superficie del marco -> su recurso
        Res* target = nullptr;
        if (c.fb.size() >= 3 && c.fb[0] >= 1) { auto s = c.obj[VIRGL_OBJECT_SURFACE].find(c.fb[2]); if (s != c.obj[VIRGL_OBJECT_SURFACE].end()) { auto r = res.find(s->second[1]); if (r != res.end()) target = &r->second; } }
        const int vs = shader_of.count(c.shader[0]) ? shader_of[c.shader[0]] : -1, fs = shader_of.count(c.shader[1]) ? shader_of[c.shader[1]] : -1;
        if (!target || !target->fb || vs < 0 || fs < 0 || len < 7) { ++skipped; break; }
        const u32 start = p[1], count = p[2], mode = p[3], indexed = p[4], instances = p[5] ? p[5] : 1, bias = p[6], first_instance = p[7];
        VkPipeline pipe = recipe(c, mode);
        if (!pipe) { ++skipped; break; }
        if (flow_sets + 2 > 4000 || uniform_at + 2048 > uniforms.size) { flow_close(waits_full); cmd = stream(false); }
        if (in_pass != target->fb) {
          leave();
          VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; bi.renderPass = pass; bi.framebuffer = target->fb; bi.renderArea = {{0, 0}, {target->w, target->h}};
          vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE); in_pass = target->fb;
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        ++draws_on[target->fb];
        float vp[6] = {float(target->w) / 2, float(target->h) / 2, 0.5f, float(target->w) / 2, float(target->h) / 2, 0.5f};
        if (c.viewport.size() >= 7) std::memcpy(vp, &c.viewport[1], 24);
        VkViewport v{vp[3] - vp[0], vp[4] - vp[1], 2 * vp[0], 2 * vp[1], 0, 1};
        vkCmdSetViewport(cmd, 0, 1, &v);
        VkRect2D sc{{0, 0}, {target->w, target->h}};
        const auto& rs = c.obj[VIRGL_OBJECT_RASTERIZER][c.bound[VIRGL_OBJECT_RASTERIZER]];
        if (rs.size() > 1 && (rs[1] & (1u << 14)) && c.scissor.size() >= 3) {
          const u32 minx = c.scissor[1] & 0xffff, miny = c.scissor[1] >> 16, maxx = c.scissor[2] & 0xffff, maxy = c.scissor[2] >> 16;
          sc.offset = {int(std::min(minx, target->w)), int(std::min(miny, target->h))};
          sc.extent = {std::min(maxx, target->w) > minx ? std::min(maxx, target->w) - minx : 0, std::min(maxy, target->h) > miny ? std::min(maxy, target->h) - miny : 0};
        }
        vkCmdSetScissor(cmd, 0, 1, &sc); vkCmdSetBlendConstants(cmd, c.blend_color);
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
            if (c.vb.size() >= 3) { auto r = res.find(c.vb[2]); if (r != res.end() && r->second.buf.p) { std::fprintf(stderr, "   bufer %u tam %llu, datos en %u:", c.vb[2], (unsigned long long)r->second.buf.size, c.vb[1]);
              for (int k = 0; k < 16 && c.vb[1] + (k + 1) * 4 <= r->second.buf.size; ++k) { float fv; std::memcpy(&fv, r->second.buf.p + c.vb[1] + k * 4, 4); std::fprintf(stderr, " %.3f", fv); } std::fprintf(stderr, "\n"); } }
            if (indexed && c.ib.size() >= 3) { auto r = res.find(c.ib[0]); if (r != res.end() && r->second.buf.p) { std::fprintf(stderr, "   indices (bufer %u tam %llu, en %u, inicio %u):", c.ib[0], (unsigned long long)r->second.buf.size, c.ib[2], start);
              for (u32 k = 0; k < 6; ++k) { std::uint16_t iv = 0; if (c.ib[2] + (start + k + 1) * 2 <= r->second.buf.size) std::memcpy(&iv, r->second.buf.p + c.ib[2] + (start + k) * 2, 2); std::fprintf(stderr, " %u", iv); } std::fprintf(stderr, " sesgo %d\n", int(bias)); } }
          }
        }
        // datos de este dibujo: constantes y texturas
        // contenido del dibujo: si otro dibujo de la corriente ya trajo exactamente lo mismo, se usan sus datos
        VkDescriptorSet ds[2]; VkDescriptorImageInfo im[4];
        for (u32 s_ = 0; s_ < 4; ++s_) {
          im[s_] = {VK_NULL_HANDLE, white.view, VK_IMAGE_LAYOUT_GENERAL};
          const u32 vh = s_ < c.views[1].size() ? c.views[1][s_] : 0, sh = s_ < c.samplers[1].size() ? c.samplers[1][s_] : 0;
          auto vo = c.obj[VIRGL_OBJECT_SAMPLER_VIEW].find(vh);
          if (vh && vo != c.obj[VIRGL_OBJECT_SAMPLER_VIEW].end()) { auto r = res.find(vo->second[1]); if (r != res.end() && r->second.img && &r->second != target) im[s_].imageView = swizzled_view(r->second, vo->second.size() > 5 ? vo->second[5] : 0x688); }  // leer la misma superficie en la que se pinta no está definido: se da blanco
          im[s_].sampler = sampler_for(c, sh);
        }
        std::string key; key.reserve(2100);
        for (u32 stage_i = 0; stage_i < 2; ++stage_i) { const u32 n = u32(std::min<size_t>(1024, c.consts[stage_i].size() * 4)); key.append(reinterpret_cast<const char*>(&n), 4); if (n) key.append(reinterpret_cast<const char*>(c.consts[stage_i].data()), n); }
        for (u32 s_ = 0; s_ < 4; ++s_) { key.append(reinterpret_cast<const char*>(&im[s_].imageView), sizeof(VkImageView)); key.append(reinterpret_cast<const char*>(&im[s_].sampler), sizeof(VkSampler)); }
        auto known = contents.find(key);
        if (known != contents.end()) { ds[0] = known->second[0]; ds[1] = known->second[1]; ++content_hits; }
        else {
          ++content_new; flow_sets += 2;
          VkDescriptorSetLayout ls[2] = {layout0, layout1};
          VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; ai.descriptorPool = dpool; ai.descriptorSetCount = 2; ai.pSetLayouts = ls;
          VK(vkAllocateDescriptorSets(dev, &ai, ds));
          VkDescriptorBufferInfo ub[2]; VkWriteDescriptorSet wr[6]{}; u32 nw = 0;
          for (u32 stage_i = 0; stage_i < 2; ++stage_i) {
            const VkDeviceSize at_u = uniform_at; uniform_at += 1024;
            std::memset(uniforms.p + at_u, 0, 1024);
            if (!c.consts[stage_i].empty()) std::memcpy(uniforms.p + at_u, c.consts[stage_i].data(), std::min<size_t>(1024, c.consts[stage_i].size() * 4));
            ub[stage_i] = {uniforms.b, at_u, 1024};
            wr[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[nw].dstSet = ds[0]; wr[nw].dstBinding = stage_i; wr[nw].descriptorCount = 1; wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[nw].pBufferInfo = &ub[stage_i]; ++nw;
          }
          for (u32 s_ = 0; s_ < 4; ++s_) { wr[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[nw].dstSet = ds[1]; wr[nw].dstBinding = 16 + s_; wr[nw].descriptorCount = 1; wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr[nw].pImageInfo = &im[s_]; ++nw; }
          vkUpdateDescriptorSets(dev, nw, wr, 0, nullptr);
          contents.emplace(std::move(key), std::array<VkDescriptorSet, 2>{ds[0], ds[1]});
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, playout, 0, 2, ds, 0, nullptr);
        bool ok = true;
        // con índices: el primero y el último punto que de verdad se usan (se leen del búfer de índices)
        u32 min_index = 0xffffffffu, max_index = 0; bool first_index_ok = false;
        if (indexed && c.ib.size() >= 3) {
          auto r = res.find(c.ib[0]); const u32 isz = c.ib[1] == 4 ? 4 : 2;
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
            auto r = res.find(c.vb[b + 2]); if (r == res.end() || !r->second.buf.b) { ok = false; break; }
            if (VkDeviceSize(c.vb[b + 1]) + ve[e] + 16 > r->second.buf.size) { ok = false; break; }
          }
        }
        for (size_t i = 0; ok && i + 2 < c.vb.size(); i += 3) {
          auto r = res.find(c.vb[i + 2]); if (r == res.end() || !r->second.buf.b) { ok = false; break; }
          VkDeviceSize off = c.vb[i + 1]; vkCmdBindVertexBuffers(cmd, u32(i / 3), 1, &r->second.buf.b, &off);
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
          if (stride && !per_instance && (!indexed || first_index_ok) && hi - 64 > r->second.buf.size) { ok = false; break; }
          use_range(r->first, r->second, lo, std::min(hi, r->second.buf.size));
        }
        if (ok && indexed) {
          auto r = c.ib.size() >= 3 ? res.find(c.ib[0]) : res.end();
          if (r == res.end() || !r->second.buf.b || !first_index_ok) ok = false;  // índices fuera del búfer: no se dibuja
          else { use_range(r->first, r->second, c.ib[2], std::min<VkDeviceSize>(r->second.buf.size, VkDeviceSize(c.ib[2]) + VkDeviceSize(count) * (c.ib[1] == 4 ? 4 : 2))); vkCmdBindIndexBuffer(cmd, r->second.buf.b, c.ib[2], c.ib[1] == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16); vkCmdDrawIndexed(cmd, count, instances, 0, int(bias), first_instance); }  // con índices, el inicio ya va en el desplazamiento del búfer (así lo hace la referencia)
        } else if (ok) vkCmdDraw(cmd, count, instances, start, first_instance);
        if (!ok) ++skipped;
        break;
      }
      default: break;
    }
    at += 1 + len;
  }
  if (lineal) flow_close(waits_lineal);
}
inline void flow_close(std::uint64_t& why) {
  if (!flow) return;
  if (flow_pass) { vkCmdEndRenderPass(flow); flow_pass = VK_NULL_HANDLE; }
  end_cmd(flow); flow = VK_NULL_HANDLE; ++why;
  VK(vkResetDescriptorPool(dev, dpool, 0)); uniform_at = 0; flow_sets = 0; flow_staging = 0; contents.clear(); stage_at = 0;
  for (u32 id : flow_buffers) { auto it = res.find(id); if (it != res.end()) it->second.pending = false; }
  flow_buffers.clear();
  drop_garbage();
  for (auto& b : retired) { if (spare.size() < 64) spare.emplace(b.size, b); else { vkDestroyBuffer(dev, b.b, nullptr); vkFreeMemory(dev, b.m, nullptr); } }
  retired.clear(); retired_bytes = 0;
}


// ---- lo que llama quien tiene el motor
inline bool started = false;
inline bool start_raw() {
  if (started) return true;
  if (!load_vulkan()) { broken_why = "sin Vulkan"; return false; }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &app;
  if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) { broken_why = "sin Vulkan"; return false; }
  u32 n = 1; vkEnumeratePhysicalDevices(inst, &n, &phys); if (!n) { broken_why = "sin grafica Vulkan"; return false; }
  { u32 nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr); std::vector<VkQueueFamilyProperties> q(nq); vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, q.data());
    bool found = false; for (u32 i = 0; i < nq; ++i) if (q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { qfam = i; found = true; break; }
    if (!found) { broken_why = "sin cola de dibujo"; return false; } }
  // Lo que el escritorio usa de verdad tiene que existir en esta gráfica; si no, el motor no se anuncia.
  { const VkFormat verts[] = {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16B16A16_SSCALED};
    for (VkFormat f : verts) { VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, f, &fp); if (!(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) { broken_why = "formato de puntos " + std::to_string(int(f)) + " no existe en esta grafica"; return false; } }
    VkFormatProperties fp{}; vkGetPhysicalDeviceFormatProperties(phys, VK_FORMAT_B8G8R8A8_UNORM, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) { broken_why = "sin superficie BGRA pintable"; return false; } }
  float prio = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = qfam; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkPhysicalDeviceFeatures have{}; vkGetPhysicalDeviceFeatures(phys, &have);
  VkPhysicalDeviceFeatures feat{}; feat.depthClamp = have.depthClamp; feat.dualSrcBlend = have.dualSrcBlend; feat.robustBufferAccess = have.robustBufferAccess;  // leer fuera de un búfer nunca es un fallo de la gráfica
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qi; dci.pEnabledFeatures = &feat;
  if (vkCreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) { broken_why = "la grafica no abre"; return false; }
  vkGetDeviceQueue(dev, qfam, 0, &queue);
  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = qfam; pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; VK(vkCreateCommandPool(dev, &pci, nullptr, &pool));
  VkAttachmentDescription ad{}; ad.format = VK_FORMAT_B8G8R8A8_UNORM; ad.samples = VK_SAMPLE_COUNT_1_BIT; ad.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ad.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; ad.initialLayout = ad.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
  VkAttachmentReference ar{0, VK_IMAGE_LAYOUT_GENERAL}; VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ar;
  VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rpi.attachmentCount = 1; rpi.pAttachments = &ad; rpi.subpassCount = 1; rpi.pSubpasses = &sp; VK(vkCreateRenderPass(dev, &rpi, nullptr, &pass));
  VkDescriptorSetLayoutBinding b0[2] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}, {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
  VkDescriptorSetLayoutCreateInfo l0{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; l0.bindingCount = 2; l0.pBindings = b0; VK(vkCreateDescriptorSetLayout(dev, &l0, nullptr, &layout0));
  VkDescriptorSetLayoutBinding b1[4]; for (u32 i = 0; i < 4; ++i) b1[i] = {16 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo l1{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; l1.bindingCount = 4; l1.pBindings = b1; VK(vkCreateDescriptorSetLayout(dev, &l1, nullptr, &layout1));
  VkDescriptorSetLayout ls[2] = {layout0, layout1}; VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount = 2; pli.pSetLayouts = ls; VK(vkCreatePipelineLayout(dev, &pli, nullptr, &playout));
  VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192}};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 4096; dpi.poolSizeCount = 2; dpi.pPoolSizes = ps; VK(vkCreateDescriptorPool(dev, &dpi, nullptr, &dpool));
  uniforms = make_buf(4u << 20, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  white.format = VIRGL_FORMAT_R8G8B8A8_UNORM; white.w = white.h = 1; make_texture(white);
  return started = true;
}
inline void free_resource(Res& x) {
  if (x.img && shapes_bytes < (192u << 20)) {  // la superficie se guarda por su forma: la próxima igual ya está hecha
    shapes_bytes += VkDeviceSize(x.w) * x.h * bpp(x.format); shapes.emplace(Shape{x.format, x.w, x.h}, x); x = Res{}; return;
  }
  if (x.buf.b && !x.img) { retired.push_back(x.buf); retired_bytes += x.buf.size; x = Res{}; if (!flow) { std::uint64_t none = 0; (void)none; for (auto& b : retired) { if (spare.size() < 64) spare.emplace(b.size, b); else { vkDestroyBuffer(dev, b.b, nullptr); vkFreeMemory(dev, b.m, nullptr); } } retired.clear(); retired_bytes = 0; } return; }
  Garbage g; g.fb = x.fb; for (auto& [k, v] : x.swizzled) g.views.push_back(v); if (x.view) g.views.push_back(x.view);
  g.img = x.img; g.mem = x.mem; g.buf = x.buf.b; g.bmem = x.buf.m;
  garbage.push_back(std::move(g)); x = Res{};
  if (!flow) drop_garbage();  // nada pendiente: se suelta ya
}
// RESOURCE_CREATE_3D: id, destino, formato, bind, ancho, alto
inline void resource_create_raw(u32 id, u32 target, u32 format, u32 bind, u32 w, u32 h) {
  auto old = res.find(id); if (old != res.end()) free_resource(old->second);  // el id se reutiliza: lo viejo se suelta entero
  Res& x = res[id]; x.target = target; x.format = format; x.bind = bind; x.w = std::max<u32>(1, w); x.h = std::max<u32>(1, h);
  if (x.target == 0) {
    const VkDeviceSize size = std::max<u32>(x.w, 16); auto sp = spare.find(size);
    if (sp != spare.end()) { x.buf = sp->second; spare.erase(sp); std::memset(x.buf.p, 0, size); ++versions_reused; }
    else x.buf = make_buf(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
  } else {
    auto known = shapes.find(Shape{x.format, x.w, x.h});
    if (known != shapes.end()) {
      // misma forma: la superficie ya existe; sólo se limpia (en orden, dentro de la corriente)
      const u32 target_ = x.target, bind_ = x.bind; x = known->second; x.target = target_; x.bind = bind_; shapes.erase(known);
      shapes_bytes -= VkDeviceSize(x.w) * x.h * bpp(x.format); ++shape_hits;
      auto cb = stream(true); VkClearColorValue zero{}; VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdClearColorImage(cb, x.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
      if (lineal) flow_close(waits_lineal);
    } else { make_texture(x); ++shape_new; }
  }
}
inline void resource_destroy_raw(u32 id) { auto it = res.find(id); if (it != res.end()) { free_resource(it->second); res.erase(it); } }
// TRANSFER_TO_HOST_3D: caja x,y,z,w,h,d; paso de fila (0 = el del recurso entero); datos = filas con ese paso.
inline void upload_raw(u32 id, const u32 box[6], u32 paso, const std::uint8_t* dat, std::size_t bytes) {
  auto it = res.find(id); if (it == res.end()) return; Res& x = it->second;
  if (x.target == 0) {
    if (x.pending && box[0] < x.used_hi && VkDeviceSize(box[0]) + box[3] > x.used_lo) {
      Buf nb; auto sp = spare.find(x.buf.size);
      if (sp != spare.end()) { nb = sp->second; spare.erase(sp); ++versions_reused; }
      else nb = make_buf(x.buf.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
      std::memcpy(nb.p, x.buf.p, x.buf.size); retired.push_back(x.buf); retired_bytes += x.buf.size; x.buf = nb; x.pending = false; ++versions;
      if (retired_bytes > (64u << 20)) flow_close(waits_full);  // tope de memoria en versiones
    }
    if (box[0] < x.buf.size) std::memcpy(x.buf.p + box[0], dat, std::min(std::min(size_t(box[3]), bytes), size_t(x.buf.size - box[0]))); return; }
  if (!box[3] || !box[4] || box[0] + box[3] > x.w || box[1] + box[4] > x.h) return;
  const size_t punto = bpp(x.format), fila = size_t(box[3]) * punto, salto = paso ? paso : size_t(x.w) * punto;
  const size_t need = fila * box[4]; if (bytes < (size_t(box[4]) - 1) * salto + fila) return;
  Buf st; VkDeviceSize st_at = 0; const bool big = need > (8u << 20);
  if (big) { st = make_buf(need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT); ++stage_big; }
  else {
    if (!stage.b) stage = make_buf(32u << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    if (stage_at + need > stage.size) flow_close(waits_full);
    st = stage; st_at = stage_at; stage_at += (need + 15) & ~VkDeviceSize(15); ++stage_uses;
  }
  for (u32 row = 0; row < box[4]; ++row) std::memcpy(st.p + st_at + row * fila, dat + row * salto, fila);
  auto c = stream(true); VkBufferImageCopy rg{}; rg.bufferOffset = st_at; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageOffset = {int(box[0]), int(box[1]), 0}; rg.imageExtent = {box[3], box[4], 1};
  vkCmdCopyBufferToImage(c, st.b, x.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
  if (big) { Garbage g; g.buf = st.b; g.bmem = st.m; garbage.push_back(std::move(g)); flow_staging += need; }
  if (lineal) flow_close(waits_lineal); else if (flow_staging > (96u << 20)) flow_close(waits_full);
}
// Lee una caja de una textura (para la pantalla y para TRANSFER_FROM_HOST_3D): filas seguidas, bytes del formato.
inline bool read_box_raw(u32 id, u32 bx, u32 by, u32 bw, u32 bh, std::vector<std::uint8_t>& out) {
  auto it = res.find(id); if (it == res.end()) return false; Res& x = it->second;
  flow_close(waits_read);  // quien lee necesita lo pintado: aquí, y sólo aquí, se espera
  if (x.target == 0) { if (bx >= x.buf.size) return false; out.assign(x.buf.p + bx, x.buf.p + std::min<VkDeviceSize>(x.buf.size, VkDeviceSize(bx) + bw)); return true; }
  if (!x.img || !bw || !bh || bx + bw > x.w || by + bh > x.h) return false;
  const size_t bytes = size_t(bw) * bh * bpp(x.format); Buf o = make_buf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  auto c = begin_cmd(); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageOffset = {int(bx), int(by), 0}; rg.imageExtent = {bw, bh, 1};
  vkCmdCopyImageToBuffer(c, x.img, VK_IMAGE_LAYOUT_GENERAL, o.b, 1, &rg); end_cmd(c);
  out.assign(o.p, o.p + bytes); vkDestroyBuffer(dev, o.b, nullptr); vkFreeMemory(dev, o.m, nullptr);
  return true;
}
inline void submit_raw(u32 ctx, const std::uint8_t* data, std::size_t bytes) {
  std::vector<u32> w(bytes / 4); std::memcpy(w.data(), data, w.size() * 4); run_submit(ctxs[ctx], w);
}
inline bool size_of(u32 id, u32& w, u32& h) { auto it = res.find(id); if (it == res.end() || !it->second.img) return false; w = it->second.w; h = it->second.h; return true; }
// Reloj del motor: tiempo real que se pasa dentro de cada puerta (para saber dónde se va el tiempo).
inline std::uint64_t ns_submit = 0, ns_upload = 0, ns_read = 0, ns_create = 0, n_read = 0, read_bytes = 0;
struct Clock { std::uint64_t& into; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(); ~Clock() { into += std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); } };
// Puertas del motor: nada de lo que pase dentro sale como caída de la máquina.
inline void fail(const std::exception& e) { if (!broken) { broken = true; broken_why = e.what(); std::fprintf(stderr, "motor OpenGL Mundo X detenido: %s\n", e.what()); } }
inline bool start() { if (broken) return false; try { if (start_raw()) return true; } catch (const std::exception& e) { broken_why = e.what(); } broken = true; std::fprintf(stderr, "motor OpenGL Mundo X no arranca: %s\n", broken_why.c_str()); return false; }
inline void resource_create(u32 id, u32 target, u32 format, u32 bind, u32 w, u32 h) { if (broken) return; Clock k{ns_create}; try { resource_create_raw(id, target, format, bind, w, h); } catch (const std::exception& e) { res.erase(id); std::fprintf(stderr, "superficie %u sin hacer: %s\n", id, e.what()); ++unmade; } }
inline void resource_destroy(u32 id) { if (broken) return; try { resource_destroy_raw(id); } catch (const std::exception& e) { fail(e); } }
inline void upload(u32 id, const u32 box[6], u32 paso, const std::uint8_t* dat, std::size_t bytes) { if (broken) return; Clock k{ns_upload}; try { upload_raw(id, box, paso, dat, bytes); } catch (const std::exception& e) { fail(e); } }
inline bool read_box(u32 id, u32 bx, u32 by, u32 bw, u32 bh, std::vector<std::uint8_t>& out) { if (broken) return false; Clock k{ns_read}; ++n_read; read_bytes += std::uint64_t(bw) * bh * 4; try { return read_box_raw(id, bx, by, bw, bh, out); } catch (const std::exception& e) { fail(e); return false; } }
inline void submit(u32 ctx, const std::uint8_t* data, std::size_t bytes) { if (broken) return; Clock k{ns_submit}; try { submit_raw(ctx, data, bytes); } catch (const std::exception& e) { fail(e); } }
inline void context_destroy(u32 ctx) { ctxs.erase(ctx); }
// Para el informe de la app: qué hizo el motor.
inline std::string stats_json() {
  std::string why; for (char ch : broken_why) why.push_back(ch == '"' || ch == '\\' || ch < 32 ? ' ' : ch);
  char b[1400]; std::snprintf(b, sizeof b, "{\"on\":%d,\"broken\":%d,\"why\":\"%s\",\"draws\":%llu,\"skipped\":%llu,\"recipes\":%zu,\"shaders_translated\":%llu,\"shaders_known\":%llu,\"unmade\":%llu,\"waits_read\":%llu,\"waits_full\":%llu,\"versions\":%llu,\"shape_hits\":%llu,\"shape_new\":%llu,\"content_hits\":%llu,\"content_new\":%llu,\"ms_submit\":%llu,\"ms_upload\":%llu,\"ms_read\":%llu,\"ms_create\":%llu,\"reads\":%llu,\"read_mb\":%llu}",
    int(started), int(broken), why.c_str(), (unsigned long long)draws, (unsigned long long)skipped, pipelines.size(), (unsigned long long)own_translated, (unsigned long long)own_recalled, (unsigned long long)unmade,
    (unsigned long long)waits_read, (unsigned long long)waits_full, (unsigned long long)versions, (unsigned long long)shape_hits, (unsigned long long)shape_new, (unsigned long long)content_hits, (unsigned long long)content_new, (unsigned long long)(ns_submit / 1000000), (unsigned long long)(ns_upload / 1000000), (unsigned long long)(ns_read / 1000000), (unsigned long long)(ns_create / 1000000), (unsigned long long)n_read, (unsigned long long)(read_bytes >> 20));
  return b;
}
}  // namespace mundox_gl::motor
