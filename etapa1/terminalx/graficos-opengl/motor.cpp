// Motor OpenGL Mundo X (camino A), paso 2b: reproduce una grabación virgl (flujo.bin) sobre Vulkan
// y saca la pantalla a una imagen. Prototipo de servidor (lavapipe): una orden de dibujo de Linux
// -> estado -> receta (pipeline) aprendida una vez -> dibujo en la gráfica.
//   motor flujo.bin sombreadores.txt carpeta_spv salida.ppm [hasta_envio]
extern "C" {
#include "../virglrenderer-1.0.0/src/virgl_hw.h"
#include "../virglrenderer-1.0.0/src/virgl_protocol.h"
}
#include <vulkan/vulkan.h>
#include "tgsi_spirv.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using u32 = std::uint32_t;
#define VK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::fprintf(stderr, "Vulkan %d en %s (linea %d)\n", int(r_), #x, __LINE__); std::exit(2); } } while (0)

static VkInstance inst; static VkPhysicalDevice phys; static VkDevice dev; static VkQueue queue; static u32 qfam = 0;
static VkCommandPool pool; static VkRenderPass pass; static VkDescriptorSetLayout layout0, layout1; static VkPipelineLayout playout;
static VkDescriptorPool dpool;

static u32 mem_type(u32 bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(phys, &mp);
  for (u32 i = 0; i < mp.memoryTypeCount; ++i) if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
  std::fprintf(stderr, "sin tipo de memoria\n"); std::exit(2);
}
struct Buf { VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; std::uint8_t* p = nullptr; VkDeviceSize size = 0; };
static Buf make_buf(VkDeviceSize size, VkBufferUsageFlags usage) {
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
  u32 target = 0, format = 0, bind = 0, w = 0, h = 0;
  Buf buf;                                  // destino 0: búfer
  VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
  std::map<u32, VkImageView> swizzled;
};
static std::map<u32, Res> res;
static VkFormat vkfmt(u32 f) {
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
    default: std::fprintf(stderr, "formato sin regla: %u\n", f); std::exit(3);
  }
}
static u32 bpp(u32 f) { return (f == VIRGL_FORMAT_R8_UNORM || f == VIRGL_FORMAT_R8_UINT) ? 1 : 4; }
static VkCommandBuffer begin_cmd() {
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
  VkCommandBuffer c; VK(vkAllocateCommandBuffers(dev, &ai, &c));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK(vkBeginCommandBuffer(c, &bi)); return c;
}
static void end_cmd(VkCommandBuffer c) {
  VK(vkEndCommandBuffer(c));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &c;
  VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE)); VK(vkQueueWaitIdle(queue));
  vkFreeCommandBuffers(dev, pool, 1, &c);
}
static void make_texture(Res& r) {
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
  auto c = begin_cmd();  // todo vive en GENERAL: vale para pintar, muestrear y copiar (prototipo)
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = r.img; b.subresourceRange = vi.subresourceRange; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  VkClearColorValue zero{}; vkCmdClearColorImage(c, r.img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &vi.subresourceRange);
  end_cmd(c);
  if (ci.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = pass; fi.attachmentCount = 1; fi.pAttachments = &r.view; fi.width = r.w; fi.height = r.h; fi.layers = 1;
    if (ci.format == VK_FORMAT_B8G8R8A8_UNORM) VK(vkCreateFramebuffer(dev, &fi, nullptr, &r.fb));
  }
}
static VkComponentSwizzle sw(u32 s) {
  switch (s) { case 0: return VK_COMPONENT_SWIZZLE_R; case 1: return VK_COMPONENT_SWIZZLE_G; case 2: return VK_COMPONENT_SWIZZLE_B; case 3: return VK_COMPONENT_SWIZZLE_A;
               case 4: return VK_COMPONENT_SWIZZLE_ZERO; default: return VK_COMPONENT_SWIZZLE_ONE; }
}
static VkImageView swizzled_view(Res& r, u32 swz) {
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
static std::map<u32, Ctx> ctxs;
static std::map<std::string, int> shader_index;          // texto TGSI -> número de archivo SPIR-V
static std::map<u32, int> shader_of;                      // asa -> número
static std::map<int, VkShaderModule> modules; static std::string spv_dir;
static std::vector<mundox_gl::Shader> own; static std::map<std::string, int> own_index; static std::uint64_t own_translated = 0, own_recalled = 0;
static std::map<std::vector<u32>, VkPipeline> pipelines;  // lo aprendido: una receta por forma de pintar
static std::map<u32, VkSampler> vk_samplers;
static Buf uniforms; static VkDeviceSize uniform_at = 0;
static Res white;
static std::uint64_t draws = 0, skipped = 0;
static std::map<VkFramebuffer, std::uint64_t> draws_on;

static VkShaderModule module(int index, bool vert) {
  auto it = modules.find(index); if (it != modules.end()) return it->second;
  if (spv_dir == "-") {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = own[index].spirv.size() * 4; ci.pCode = own[index].spirv.data();
    VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return modules[index] = m;
  }
  char name[512]; std::snprintf(name, sizeof name, "%s/s%02d.%s.spv", spv_dir.c_str(), index, vert ? "vert" : "frag");
  if (const char* rj = std::getenv("MOTOR_ROJO")) if (!vert && index == std::atoi(rj)) std::snprintf(name, sizeof name, "%s/rojo.frag.spv", spv_dir.c_str());
  std::ifstream f(name, std::ios::binary); std::vector<char> d((std::istreambuf_iterator<char>(f)), {});
  if (d.empty()) { std::fprintf(stderr, "falta %s\n", name); std::exit(4); }
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = d.size(); ci.pCode = reinterpret_cast<const u32*>(d.data());
  VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return modules[index] = m;
}
static VkBlendFactor factor(u32 f) {
  switch (f) {
    case 1: return VK_BLEND_FACTOR_ONE; case 2: return VK_BLEND_FACTOR_SRC_COLOR; case 3: return VK_BLEND_FACTOR_SRC_ALPHA; case 4: return VK_BLEND_FACTOR_DST_ALPHA;
    case 5: return VK_BLEND_FACTOR_DST_COLOR; case 6: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE; case 7: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 8: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 9: return VK_BLEND_FACTOR_SRC1_COLOR; case 10: return VK_BLEND_FACTOR_SRC1_ALPHA; case 0x11: return VK_BLEND_FACTOR_ZERO; case 0x12: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; case 0x14: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA; case 0x15: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 0x17: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR; case 0x18: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA; case 0x19: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 0x1a: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; default: return VK_BLEND_FACTOR_ZERO;
  }
}
static VkPipeline recipe(Ctx& c, u32 mode) {
  const auto& ve = c.obj[VIRGL_OBJECT_VERTEX_ELEMENTS][c.bound[VIRGL_OBJECT_VERTEX_ELEMENTS]];
  const auto& bl = c.obj[VIRGL_OBJECT_BLEND][c.bound[VIRGL_OBJECT_BLEND]];
  const auto& rs = c.obj[VIRGL_OBJECT_RASTERIZER][c.bound[VIRGL_OBJECT_RASTERIZER]];
  const int vs = shader_of[c.shader[0]], fs = shader_of[c.shader[1]];
  std::vector<u32> key = {u32(vs), u32(fs), mode, bl.size() > 3 ? bl[3] : 0, rs.size() > 1 ? rs[1] : 0};
  key.insert(key.end(), ve.begin() + (ve.empty() ? 0 : 1), ve.end());
  for (size_t i = 0; i + 2 < c.vb.size(); i += 3) key.push_back(c.vb[i]);
  auto it = pipelines.find(key); if (it != pipelines.end()) return it->second;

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
static VkSampler sampler_for(Ctx& c, u32 handle) {
  auto it = vk_samplers.find(handle); if (it != vk_samplers.end()) return it->second;
  const auto& s = c.obj[VIRGL_OBJECT_SAMPLER_STATE][handle]; const u32 s0 = s.size() > 1 ? s[1] : 0;
  auto wrap = [](u32 w) { switch (w) { case 0: return VK_SAMPLER_ADDRESS_MODE_REPEAT; case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; case 4: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; } };
  VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  ci.addressModeU = wrap(s0 & 7); ci.addressModeV = wrap((s0 >> 3) & 7); ci.addressModeW = wrap((s0 >> 6) & 7);
  ci.minFilter = ((s0 >> 9) & 3) == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; ci.magFilter = ((s0 >> 13) & 3) == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST; ci.maxLod = 0; ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  VkSampler v; VK(vkCreateSampler(dev, &ci, nullptr, &v)); return vk_samplers[handle] = v;
}

static void run_submit(Ctx& c, const std::vector<u32>& w) {
  VkCommandBuffer cmd = begin_cmd(); VkFramebuffer in_pass = VK_NULL_HANDLE;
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
        VkDescriptorSetLayout ls[2] = {layout0, layout1}; VkDescriptorSet ds[2];
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; ai.descriptorPool = dpool; ai.descriptorSetCount = 2; ai.pSetLayouts = ls;
        VK(vkAllocateDescriptorSets(dev, &ai, ds));
        VkDescriptorBufferInfo ub[2]; VkWriteDescriptorSet wr[6]{}; u32 nw = 0;
        for (u32 stage = 0; stage < 2; ++stage) {
          const VkDeviceSize at_u = uniform_at; uniform_at += 1024; if (uniform_at > uniforms.size) { std::fprintf(stderr, "sin sitio de constantes\n"); std::exit(5); }
          std::memset(uniforms.p + at_u, 0, 1024);
          if (!c.consts[stage].empty()) std::memcpy(uniforms.p + at_u, c.consts[stage].data(), std::min<size_t>(1024, c.consts[stage].size() * 4));
          ub[stage] = {uniforms.b, at_u, 1024};
          wr[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[nw].dstSet = ds[0]; wr[nw].dstBinding = stage; wr[nw].descriptorCount = 1; wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr[nw].pBufferInfo = &ub[stage]; ++nw;
        }
        VkDescriptorImageInfo im[4];
        for (u32 s = 0; s < 4; ++s) {
          im[s] = {VK_NULL_HANDLE, white.view, VK_IMAGE_LAYOUT_GENERAL};
          const u32 vh = s < c.views[1].size() ? c.views[1][s] : 0, sh = s < c.samplers[1].size() ? c.samplers[1][s] : 0;
          auto vo = c.obj[VIRGL_OBJECT_SAMPLER_VIEW].find(vh);
          if (vh && vo != c.obj[VIRGL_OBJECT_SAMPLER_VIEW].end()) { auto r = res.find(vo->second[1]); if (r != res.end() && r->second.img) im[s].imageView = swizzled_view(r->second, vo->second.size() > 5 ? vo->second[5] : 0x688); }
          im[s].sampler = sampler_for(c, sh);
          wr[nw] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[nw].dstSet = ds[1]; wr[nw].dstBinding = 16 + s; wr[nw].descriptorCount = 1; wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr[nw].pImageInfo = &im[s]; ++nw;
        }
        vkUpdateDescriptorSets(dev, nw, wr, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, playout, 0, 2, ds, 0, nullptr);
        bool ok = true;
        for (size_t i = 0; i + 2 < c.vb.size(); i += 3) {
          auto r = res.find(c.vb[i + 2]); if (r == res.end() || !r->second.buf.b) { ok = false; break; }
          VkDeviceSize off = c.vb[i + 1]; vkCmdBindVertexBuffers(cmd, u32(i / 3), 1, &r->second.buf.b, &off);
        }
        if (ok && indexed) {
          auto r = c.ib.size() >= 3 ? res.find(c.ib[0]) : res.end();
          if (r == res.end() || !r->second.buf.b) ok = false;
          else { vkCmdBindIndexBuffer(cmd, r->second.buf.b, c.ib[2], c.ib[1] == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16); vkCmdDrawIndexed(cmd, count, instances, 0, int(bias), first_instance); }  // con índices, el inicio ya va en el desplazamiento del búfer (así lo hace la referencia)
        } else if (ok) vkCmdDraw(cmd, count, instances, start, first_instance);
        if (!ok) ++skipped;
        break;
      }
      default: break;
    }
    at += 1 + len;
  }
  leave(); end_cmd(cmd);
  VK(vkResetDescriptorPool(dev, dpool, 0)); uniform_at = 0;
}

int main(int argc, char** argv) {
  if (argc < 5) { std::fprintf(stderr, "uso: motor flujo.bin sombreadores.txt carpeta_spv salida.ppm [hasta_envio]\n"); return 1; }
  spv_dir = argv[3]; const long until = argc > 5 ? std::atol(argv[5]) : -1;
  { std::ifstream f(argv[2]); std::string line, cur; int n = -1; bool have = false;
    auto flush = [&] { if (have) { while (!cur.empty() && cur.back() == '\n') cur.pop_back(); cur += "\n"; shader_index[cur] = n; } };
    while (std::getline(f, line)) { if (line.rfind("=== tipo", 0) == 0) { flush(); ++n; cur.clear(); have = true; } else if (have) cur += line + "\n"; }
    flush(); }
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &app; VK(vkCreateInstance(&ici, nullptr, &inst));
  u32 n = 1; vkEnumeratePhysicalDevices(inst, &n, &phys); if (!n) { std::fprintf(stderr, "sin Vulkan\n"); return 2; }
  float prio = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = qfam; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkPhysicalDeviceFeatures feat{}; feat.depthClamp = VK_TRUE; feat.dualSrcBlend = VK_TRUE;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qi; dci.pEnabledFeatures = &feat;
  VK(vkCreateDevice(phys, &dci, nullptr, &dev)); vkGetDeviceQueue(dev, qfam, 0, &queue);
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

  std::FILE* f = std::fopen(argv[1], "rb"); if (!f) return 1;
  u32 scanout = 0; long submits = 0; std::uint64_t uploads = 0;
  for (;;) {
    int tipo = std::fgetc(f); u32 ncab, ndat;
    if (tipo == EOF || std::fread(&ncab, 4, 1, f) != 1 || std::fread(&ndat, 4, 1, f) != 1) break;
    std::vector<std::uint8_t> cab(ncab), dat(ndat);
    if (ncab && std::fread(cab.data(), 1, ncab, f) != ncab) break;
    if (ndat && std::fread(dat.data(), 1, ndat, f) != ndat) break;
    if (tipo == 'R') {
      u32 r[11] = {}; std::memcpy(r, cab.data(), std::min<size_t>(44, ncab));
      Res& x = res[r[0]]; x.target = r[1]; x.format = r[2]; x.bind = r[3]; x.w = std::max<u32>(1, r[4]); x.h = std::max<u32>(1, r[5]);
      if (x.target == 0) x.buf = make_buf(std::max<u32>(x.w, 16), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
      else make_texture(x);
    } else if (tipo == 'T') {
      u32 box[6]; std::memcpy(box, cab.data(), 24); u32 rid; std::memcpy(&rid, cab.data() + 32, 4);
      auto it = res.find(rid); if (it == res.end()) continue; Res& x = it->second; ++uploads;
      if (x.target == 0) { if (box[0] < x.buf.size) std::memcpy(x.buf.p + box[0], dat.data(), std::min(std::min(size_t(box[3]), dat.size()), size_t(x.buf.size - box[0]))); }
      else if (box[3] && box[4] && box[0] + box[3] <= x.w && box[1] + box[4] <= x.h) {
        // Las filas vienen con el paso del recurso entero (o el que diga la orden).
        u32 paso; std::memcpy(&paso, cab.data() + 40, 4);
        const size_t punto = bpp(x.format), fila = size_t(box[3]) * punto, salto = paso ? paso : size_t(x.w) * punto;
        const size_t need = fila * box[4]; if (dat.size() < (size_t(box[4]) - 1) * salto + fila) continue;
        Buf st = make_buf(need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        for (u32 row = 0; row < box[4]; ++row) std::memcpy(st.p + row * fila, dat.data() + row * salto, fila);
        auto c = begin_cmd(); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageOffset = {int(box[0]), int(box[1]), 0}; rg.imageExtent = {box[3], box[4], 1};
        vkCmdCopyBufferToImage(c, st.b, x.img, VK_IMAGE_LAYOUT_GENERAL, 1, &rg); end_cmd(c);
        vkDestroyBuffer(dev, st.b, nullptr); vkFreeMemory(dev, st.m, nullptr);
      }
    } else if (tipo == 'O') { u32 r[6] = {}; std::memcpy(r, cab.data(), std::min<size_t>(24, ncab)); if (r[5]) scanout = r[5]; }
    else if (tipo == 'S') {
      u32 ctx; std::memcpy(&ctx, cab.data(), 4); std::vector<u32> w(ndat / 4); std::memcpy(w.data(), dat.data(), w.size() * 4);
      run_submit(ctxs[ctx], w);
      if (until >= 0 && ++submits >= until) break;
    }
  }
  if (spv_dir == "-") std::fprintf(stderr, "sombreadores traducidos aqui %llu, reconocidos sin traducir %llu\n", (unsigned long long)own_translated, (unsigned long long)own_recalled);
  std::fprintf(stderr, "dibujos %llu, saltados %llu, recetas aprendidas %zu, subidas %llu, pantalla = recurso %u\n", (unsigned long long)draws, (unsigned long long)skipped, pipelines.size(), (unsigned long long)uploads, scanout);
  if (std::getenv("MOTOR_DEPURA")) {
    for (auto& [id, x] : res) if (x.fb && draws_on[x.fb]) {
      Buf o2 = make_buf(size_t(x.w) * x.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
      auto c2 = begin_cmd(); VkBufferImageCopy g{}; g.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; g.imageExtent = {x.w, x.h, 1};
      vkCmdCopyImageToBuffer(c2, x.img, VK_IMAGE_LAYOUT_GENERAL, o2.b, 1, &g); end_cmd(c2);
      size_t nz = 0; for (size_t i = 0; i < size_t(x.w) * x.h * 4; ++i) nz += o2.p[i] != 0;
      if (draws_on[x.fb] > 20 || id == scanout) std::fprintf(stderr, "recurso %u %ux%u: dibujos %llu, bytes no cero %zu\n", id, x.w, x.h, (unsigned long long)draws_on[x.fb], nz);
      vkDestroyBuffer(dev, o2.b, nullptr); vkFreeMemory(dev, o2.m, nullptr);
    }
  }
  auto it = res.find(scanout); if (it == res.end() || !it->second.img) { std::fprintf(stderr, "sin pantalla\n"); return 6; }
  Res& s = it->second; Buf out = make_buf(size_t(s.w) * s.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  auto c = begin_cmd(); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageExtent = {s.w, s.h, 1};
  vkCmdCopyImageToBuffer(c, s.img, VK_IMAGE_LAYOUT_GENERAL, out.b, 1, &rg); end_cmd(c);
  std::FILE* o = std::fopen(argv[4], "wb"); std::fprintf(o, "P6\n%u %u\n255\n", s.w, s.h);
  for (size_t i = 0; i < size_t(s.w) * s.h; ++i) { const std::uint8_t* px = out.p + i * 4; std::fputc(px[2], o); std::fputc(px[1], o); std::fputc(px[0], o); }
  std::fclose(o);
  return 0;
}
