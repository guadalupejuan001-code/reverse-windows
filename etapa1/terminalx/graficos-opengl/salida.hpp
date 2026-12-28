// Salida Mundo X: la gráfica -> la pantalla del teléfono. La CPU ordena; la imagen nunca vuelve a su memoria.
//
// Una sola pasada: la pantalla de Linux y el puntero se componen dentro de la gráfica, con el acercamiento que
// pide el visor, sobre la imagen que la pantalla va a mostrar. Mover el puntero no toca la pantalla de Linux.
// La máquina no espera nunca a la pantalla: si no hay imagen libre, el cuadro queda anotado y sale en el
// siguiente giro (siempre el más nuevo). Se incluye al final de motor_gl.hpp.
#pragma once
#include <mutex>

namespace mundox_gl::motor {
inline const std::uint32_t kSalidaVert[] = {0x7230203,0x10000,0x8000b,0x2c,0x0,0x20011,0x1,0x6000b,0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,0x7000f,0x0,0x4,0x6e69616d,0x0,0xc,0x1d,0x40047,0xc,0xb,0x2a,0x30047,0x1b,0x2,0x50048,0x1b,0x0,0xb,0x0,0x50048,0x1b,0x1,0xb,0x1,0x50048,0x1b,0x2,0xb,0x3,0x50048,0x1b,0x3,0xb,0x4,0x20013,0x2,0x30021,0x3,0x2,0x30016,0x6,0x20,0x40017,0x7,0x6,0x2,0x40015,0xa,0x20,0x1,0x40020,0xb,0x1,0xa,0x4003b,0xb,0xc,0x1,0x4002b,0xa,0xe,0x1,0x4002b,0xa,0x10,0x2,0x40017,0x17,0x6,0x4,0x40015,0x18,0x20,0x0,0x4002b,0x18,0x19,0x1,0x4001c,0x1a,0x6,0x19,0x6001e,0x1b,0x17,0x6,0x1a,0x1a,0x40020,0x1c,0x3,0x1b,0x4003b,0x1c,0x1d,0x3,0x4002b,0xa,0x1e,0x0,0x4002b,0x6,0x20,0x40000000,0x4002b,0x6,0x22,0x3f800000,0x4002b,0x6,0x25,0x0,0x40020,0x29,0x3,0x17,0x5002c,0x7,0x2b,0x22,0x22,0x50036,0x2,0x4,0x0,0x3,0x200f8,0x5,0x4003d,0xa,0xd,0xc,0x500c4,0xa,0xf,0xd,0xe,0x500c7,0xa,0x11,0xf,0x10,0x4006f,0x6,0x12,0x11,0x500c7,0xa,0x14,0xd,0x10,0x4006f,0x6,0x15,0x14,0x50050,0x7,0x16,0x12,0x15,0x5008e,0x7,0x21,0x16,0x20,0x50083,0x7,0x24,0x21,0x2b,0x50051,0x6,0x26,0x24,0x0,0x50051,0x6,0x27,0x24,0x1,0x70050,0x17,0x28,0x26,0x27,0x25,0x22,0x50041,0x29,0x2a,0x1d,0x1e,0x3003e,0x2a,0x28,0x100fd,0x10038};
inline const std::uint32_t kSalidaFrag[] = {0x7230203,0x10000,0x8000b,0xcd,0x0,0x20011,0x1,0x6000b,0x1,0x4c534c47,0x6474732e,0x3035342e,0x0,0x3000e,0x0,0x1,0x7000f,0x4,0x4,0x6e69616d,0x0,0xc,0x44,0x30010,0x4,0x7,0x40047,0xc,0xb,0xf,0x30047,0x10,0x2,0x50048,0x10,0x0,0x23,0x0,0x50048,0x10,0x1,0x23,0x8,0x50048,0x10,0x2,0x23,0x10,0x50048,0x10,0x3,0x23,0x18,0x50048,0x10,0x4,0x23,0x20,0x50048,0x10,0x5,0x23,0x24,0x40047,0x44,0x1e,0x0,0x40047,0x56,0x21,0x0,0x40047,0x56,0x22,0x0,0x40047,0x97,0x21,0x1,0x40047,0x97,0x22,0x0,0x20013,0x2,0x30021,0x3,0x2,0x30016,0x6,0x20,0x40017,0x7,0x6,0x2,0x40017,0xa,0x6,0x4,0x40020,0xb,0x1,0xa,0x4003b,0xb,0xc,0x1,0x40015,0xf,0x20,0x1,0x8001e,0x10,0x7,0x7,0x7,0x7,0x6,0xf,0x40020,0x11,0x9,0x10,0x4003b,0x11,0x12,0x9,0x4002b,0xf,0x13,0x0,0x40020,0x14,0x9,0x7,0x4002b,0xf,0x18,0x4,0x40020,0x19,0x9,0x6,0x20014,0x1e,0x40015,0x1f,0x20,0x0,0x4002b,0x1f,0x20,0x0,0x4002b,0x6,0x24,0x0,0x4002b,0x1f,0x29,0x1,0x4002b,0xf,0x33,0x1,0x40020,0x43,0x3,0xa,0x4003b,0x43,0x44,0x3,0x4002b,0x6,0x45,0x3f800000,0x7002c,0xa,0x46,0x24,0x24,0x24,0x45,0x40017,0x48,0x6,0x3,0x4002b,0xf,0x4b,0x5,0x40020,0x4c,0x9,0xf,0x90019,0x53,0x6,0x1,0x0,0x0,0x0,0x1,0x0,0x3001b,0x54,0x53,0x40020,0x55,0x0,0x54,0x4003b,0x55,0x56,0x0,0x40017,0x61,0xf,0x2,0x4002b,0xf,0x69,0x2,0x4002b,0xf,0x6d,0x3,0x4003b,0x55,0x97,0x0,0x4002b,0x6,0xcb,0x3b800000,0x5002c,0x7,0xcc,0xcb,0xcb,0x50036,0x2,0x4,0x0,0x3,0x200f8,0x5,0x300f7,0xb3,0x0,0x300fb,0x20,0xb4,0x200f8,0xb4,0x4003d,0xa,0xd,0xc,0x7004f,0x7,0xe,0xd,0xd,0x0,0x1,0x50041,0x14,0x15,0x12,0x13,0x4003d,0x7,0x16,0x15,0x50083,0x7,0x17,0xe,0x16,0x50041,0x19,0x1a,0x12,0x18,0x4003d,0x6,0x1b,0x1a,0x50050,0x7,0x1c,0x1b,0x1b,0x50088,0x7,0x1d,0x17,0x1c,0x50051,0x6,0x23,0x1d,0x0,0x500b8,0x1e,0x25,0x23,0x24,0x400a8,0x1e,0x26,0x25,0x300f7,0x28,0x0,0x400fa,0x26,0x27,0x28,0x200f8,0x27,0x50051,0x6,0x2b,0x1d,0x1,0x500b8,0x1e,0x2c,0x2b,0x24,0x200f9,0x28,0x200f8,0x28,0x700f5,0x1e,0x2d,0x25,0xb4,0x2c,0x27,0x400a8,0x1e,0x2e,0x2d,0x300f7,0x30,0x0,0x400fa,0x2e,0x2f,0x30,0x200f8,0x2f,0x60041,0x19,0x34,0x12,0x33,0x20,0x4003d,0x6,0x35,0x34,0x500be,0x1e,0x36,0x23,0x35,0x200f9,0x30,0x200f8,0x30,0x700f5,0x1e,0x37,0x2d,0x28,0x36,0x2f,0x400a8,0x1e,0x38,0x37,0x300f7,0x3a,0x0,0x400fa,0x38,0x39,0x3a,0x200f8,0x39,0x50051,0x6,0x3c,0x1d,0x1,0x60041,0x19,0x3d,0x12,0x33,0x29,0x4003d,0x6,0x3e,0x3d,0x500be,0x1e,0x3f,0x3c,0x3e,0x200f9,0x3a,0x200f8,0x3a,0x700f5,0x1e,0x40,0x37,0x30,0x3f,0x39,0x300f7,0x42,0x0,0x400fa,0x40,0x41,0x42,0x200f8,0x41,0x3003e,0x44,0x46,0x200f9,0xb3,0x200f8,0x42,0x50041,0x4c,0x4d,0x12,0x4b,0x4003d,0xf,0x4e,0x4d,0x500ab,0x1e,0x4f,0x4e,0x13,0x300f7,0x52,0x0,0x400fa,0x4f,0x51,0x5e,0x200f8,0x51,0x4003d,0x54,0x57,0x56,0x50041,0x14,0x59,0x12,0x33,0x4003d,0x7,0x5a,0x59,0x50088,0x7,0x5b,0x1d,0x5a,0x70058,0xa,0x5c,0x57,0x5b,0x2,0x24,0x8004f,0x48,0x5d,0x5c,0x5c,0x0,0x1,0x2,0x200f9,0x52,0x200f8,0x5e,0x4003d,0x54,0x5f,0x56,0x4006e,0x61,0x62,0x1d,0x40064,0x53,0x63,0x5f,0x7005f,0xa,0x64,0x63,0x62,0x2,0x13,0x8004f,0x48,0x65,0x64,0x64,0x0,0x1,0x2,0x200f9,0x52,0x200f8,0x52,0x700f5,0x48,0xc2,0x5d,0x51,0x65,0x5e,0x50041,0x14,0x6a,0x12,0x69,0x4003d,0x7,0x6b,0x6a,0x50083,0x7,0x6c,0x1d,0x6b,0x60041,0x19,0x6e,0x12,0x6d,0x20,0x4003d,0x6,0x6f,0x6e,0x500ba,0x1e,0x70,0x6f,0x24,0x300f7,0x72,0x0,0x400fa,0x70,0x71,0x72,0x200f8,0x71,0x50051,0x6,0x74,0x6c,0x0,0x500be,0x1e,0x75,0x74,0x24,0x200f9,0x72,0x200f8,0x72,0x700f5,0x1e,0x76,0x70,0x52,0x75,0x71,0x300f7,0x78,0x0,0x400fa,0x76,0x77,0x78,0x200f8,0x77,0x50051,0x6,0x7a,0x6c,0x1,0x500be,0x1e,0x7b,0x7a,0x24,0x200f9,0x78,0x200f8,0x78,0x700f5,0x1e,0x7c,0x76,0x72,0x7b,0x77,0x300f7,0x7e,0x0,0x400fa,0x7c,0x7d,0x7e,0x200f8,0x7d,0x50051,0x6,0x80,0x6c,0x0,0x500b8,0x1e,0x83,0x80,0x6f,0x200f9,0x7e,0x200f8,0x7e,0x700f5,0x1e,0x84,0x7c,0x78,0x83,0x7d,0x300f7,0x86,0x0,0x400fa,0x84,0x85,0x86,0x200f8,0x85,0x50051,0x6,0x88,0x6c,0x1,0x60041,0x19,0x89,0x12,0x6d,0x29,0x4003d,0x6,0x8a,0x89,0x500b8,0x1e,0x8b,0x88,0x8a,0x200f9,0x86,0x200f8,0x86,0x700f5,0x1e,0x8c,0x84,0x7e,0x8b,0x85,0x300f7,0x8e,0x0,0x400fa,0x8c,0x8d,0x8e,0x200f8,0x8d,0x300f7,0x96,0x0,0x400fa,0x4f,0x95,0x9e,0x200f8,0x95,0x4003d,0x54,0x98,0x97,0x50085,0x7,0x9c,0x6c,0xcc,0x70058,0xa,0x9d,0x98,0x9c,0x2,0x24,0x200f9,0x96,0x200f8,0x9e,0x4003d,0x54,0x9f,0x97,0x4006e,0x61,0xa1,0x6c,0x40064,0x53,0xa2,0x9f,0x7005f,0xa,0xa3,0xa2,0xa1,0x2,0x13,0x200f9,0x96,0x200f8,0x96,0x700f5,0xa,0xc3,0x9d,0x95,0xa3,0x9e,0x8004f,0x48,0xa6,0xc3,0xc3,0x0,0x1,0x2,0x50051,0x6,0xaa,0xc3,0x3,0x50083,0x6,0xab,0x45,0xaa,0x5008e,0x48,0xac,0xc2,0xab,0x50081,0x48,0xad,0xa6,0xac,0x200f9,0x8e,0x200f8,0x8e,0x700f5,0x48,0xc9,0xc2,0x86,0xad,0x96,0x50051,0x6,0xaf,0xc9,0x0,0x50051,0x6,0xb0,0xc9,0x1,0x50051,0x6,0xb1,0xc9,0x2,0x70050,0xa,0xb2,0xaf,0xb0,0xb1,0x45,0x3003e,0x44,0xb2,0x200f9,0xb3,0x200f8,0xb3,0x100fd,0x10038};
inline constexpr u32 kPuntero = 256;   // lado mayor de un puntero

#define MXGL_SALIDA(X) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkDestroyRenderPass) X(vkResetCommandBuffer) \
  X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
  X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkDestroySurfaceKHR) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) \
  X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)

struct Salida {
#define X(n) PFN_##n n = nullptr;
  MXGL_SALIDA(X)
#undef X
  // Lo que llega desde la interfaz (otro hilo): la ventana y el acercamiento.
  std::mutex puerta; void* nueva = nullptr; bool hay_nueva = false; float nx = 0, ny = 0, nescala = 0, nancho = 0; bool nsuave = false, hay_vista = false;
  void (*suelta)(void*) = nullptr;      // cómo se suelta una ventana (ANativeWindow_release en Android)
  void* ventana = nullptr;
  float vx = 0, vy = 0, vescala = 0, vancho = 0; bool vsuave = false;  // escala 0: toda la pantalla, centrada

  bool lista = false, rendida = false, encendida = false, sucia = false; u32 id = 0; unsigned tropiezos = 0;
  VkSurfaceKHR sup = VK_NULL_HANDLE; VkSwapchainKHR cadena = VK_NULL_HANDLE; VkExtent2D tam{}; VkFormat formato = VK_FORMAT_UNDEFINED; bool leible = false, rehacer = false;
  std::vector<VkImage> imagenes; std::vector<VkImageView> vistas; std::vector<VkFramebuffer> marcos; std::vector<VkSemaphore> hechas;
  std::map<VkFormat, std::pair<VkRenderPass, VkPipeline>> recetas;
  VkDescriptorSetLayout dl = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE; VkDescriptorPool dp = VK_NULL_HANDLE; VkSampler ms = VK_NULL_HANDLE; VkShaderModule mv = VK_NULL_HANDLE, mf = VK_NULL_HANDLE;
  struct Turno { VkCommandBuffer c = VK_NULL_HANDLE; VkFence f = VK_NULL_HANDLE; VkSemaphore libre = VK_NULL_HANDLE; VkDescriptorSet ds = VK_NULL_HANDLE; Buf subida; bool vuela = false; std::uint64_t serie = 0; };
  std::array<Turno, 3> turnos; u32 turno = 0;
  // Puntero
  VkImage pi = VK_NULL_HANDLE; VkDeviceMemory pm = VK_NULL_HANDLE; VkImageView pv = VK_NULL_HANDLE; bool pi_nueva = true;
  std::vector<std::uint8_t> px; u32 pw = 0, ph = 0; std::int64_t cx = 0, cy = 0; bool px_cambio = false;
  // Cuentas (salen en el informe de la app)
  std::uint64_t cuadros = 0, sin_hueco = 0, sin_ventana = 0, ventanas = 0, fallos = 0, ns = 0;
  std::string porque;
  bool prueba = false; Buf captura; bool capturar = false;   // banco: guarda lo que de verdad se entregó
};
inline Salida& salida() { static Salida s; return s; }

// ¿La pantalla puede ir directa? En el teléfono sí aunque ahora no haya ventana (nadie mira: no se copia nada).
inline bool salida_sirve() { auto& s = salida(); return started && !broken && can_swap && !s.rendida && (wsi_android || (wsi_headless && s.prueba)); }

// La interfaz entrega su ventana (o nullptr: se fue). La salida se queda con esa referencia y la suelta.
inline void salida_ventana(void* w) { auto& s = salida(); std::lock_guard<std::mutex> l(s.puerta); if (s.hay_nueva && s.nueva && s.suelta) s.suelta(s.nueva); s.nueva = w; s.hay_nueva = true; }
// Dónde cae la pantalla de Linux dentro de la vista (en puntos de la vista) y a qué tamaño.
inline void salida_vista(float x, float y, float escala, float ancho, bool suave) { auto& s = salida(); std::lock_guard<std::mutex> l(s.puerta); s.nx = x; s.ny = y; s.nescala = escala; s.nancho = ancho; s.nsuave = suave; s.hay_vista = true; }

inline void salida_espera_turnos() { auto& s = salida(); for (auto& t : s.turnos) if (t.vuela) { vkWaitForFences(dev, 1, &t.f, VK_TRUE, ~0ull); t.vuela = false; } salida_en_vuelo = false; salida_vistas = salida_mandadas; }
// Mira qué cuadros terminó ya la pantalla. No espera. Los cuadros terminan en orden.
inline void salida_revisa() { auto& s = salida(); std::uint64_t v = salida_mandadas; for (auto& t : s.turnos) if (t.vuela) { if (vkGetFenceStatus(dev, t.f) == VK_SUCCESS) t.vuela = false; else v = std::min(v, t.serie - 1); } salida_vistas = v; salida_en_vuelo = v < salida_mandadas; }
inline void salida_suelta_cadena() {
  auto& s = salida(); if (!dev) return;
  if (s.cadena || s.sup) { salida_espera_turnos(); vkQueueWaitIdle(queue); }
  for (auto f : s.marcos) vkDestroyFramebuffer(dev, f, nullptr); for (auto v : s.vistas) vkDestroyImageView(dev, v, nullptr); for (auto h : s.hechas) s.vkDestroySemaphore(dev, h, nullptr);
  s.marcos.clear(); s.vistas.clear(); s.hechas.clear(); s.imagenes.clear();
  if (s.cadena) s.vkDestroySwapchainKHR(dev, s.cadena, nullptr); s.cadena = VK_NULL_HANDLE;
  if (s.sup) s.vkDestroySurfaceKHR(inst, s.sup, nullptr); s.sup = VK_NULL_HANDLE;
}
inline VkShaderModule salida_modulo(const std::uint32_t* w, std::size_t n) { VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; ci.codeSize = n; ci.pCode = w; VkShaderModule m; VK(vkCreateShaderModule(dev, &ci, nullptr, &m)); return m; }
inline void salida_prepara() {
  auto& s = salida(); if (s.lista) return;
#define X(n) s.n = reinterpret_cast<PFN_##n>(dlsym(vk_lib(), #n)); if (!s.n) throw std::runtime_error("falta " #n);
  MXGL_SALIDA(X)
#undef X
  VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}, {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 2; li.pBindings = b; VK(vkCreateDescriptorSetLayout(dev, &li, nullptr, &s.dl));
  VkPushConstantRange pr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 40}; VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pi.setLayoutCount = 1; pi.pSetLayouts = &s.dl; pi.pushConstantRangeCount = 1; pi.pPushConstantRanges = &pr; VK(vkCreatePipelineLayout(dev, &pi, nullptr, &s.pl));
  const u32 n = u32(s.turnos.size()); VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * n}; VkDescriptorPoolCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; di.maxSets = n; di.poolSizeCount = 1; di.pPoolSizes = &ps; VK(vkCreateDescriptorPool(dev, &di, nullptr, &s.dp));
  VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; VK(vkCreateSampler(dev, &si, nullptr, &s.ms));
  s.mv = salida_modulo(kSalidaVert, sizeof kSalidaVert); s.mf = salida_modulo(kSalidaFrag, sizeof kSalidaFrag);
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ii.imageType = VK_IMAGE_TYPE_2D; ii.format = VK_FORMAT_B8G8R8A8_UNORM; ii.extent = {kPuntero, kPuntero, 1}; ii.mipLevels = ii.arrayLayers = 1; ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VK(vkCreateImage(dev, &ii, nullptr, &s.pi)); VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, s.pi, &mr); VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ma.allocationSize = mr.size; ma.memoryTypeIndex = mem_type(mr.memoryTypeBits, 0); VK(vkAllocateMemory(dev, &ma, nullptr, &s.pm)); VK(vkBindImageMemory(dev, s.pi, s.pm, 0));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = s.pi; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ii.format; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; VK(vkCreateImageView(dev, &vi, nullptr, &s.pv));
  for (auto& t : s.turnos) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1; VK(vkAllocateCommandBuffers(dev, &ai, &t.c));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VK(vkCreateFence(dev, &fi, nullptr, &t.f)); VkSemaphoreCreateInfo se{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VK(s.vkCreateSemaphore(dev, &se, nullptr, &t.libre));
    VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; da.descriptorPool = s.dp; da.descriptorSetCount = 1; da.pSetLayouts = &s.dl; VK(vkAllocateDescriptorSets(dev, &da, &t.ds));
    t.subida = make_buf(VkDeviceSize(kPuntero) * kPuntero * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  }
  s.lista = true;
}
inline std::pair<VkRenderPass, VkPipeline> salida_receta(VkFormat f) {
  auto& s = salida(); auto it = s.recetas.find(f); if (it != s.recetas.end()) return it->second;
  VkAttachmentDescription ad{}; ad.format = f; ad.samples = VK_SAMPLE_COUNT_1_BIT; ad.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ad.storeOp = VK_ATTACHMENT_STORE_OP_STORE; ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; ad.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; ad.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  VkAttachmentReference ar{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ar;
  VkSubpassDependency de[2]{}; de[0] = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
  de[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
  VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; ri.attachmentCount = 1; ri.pAttachments = &ad; ri.subpassCount = 1; ri.pSubpasses = &sp; ri.dependencyCount = 2; ri.pDependencies = de; VkRenderPass rp; VK(vkCreateRenderPass(dev, &ri, nullptr, &rp));
  VkPipelineShaderStageCreateInfo st[2]{}; st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, s.mv, "main", nullptr}; st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, s.mf, "main", nullptr};
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vs.viewportCount = vs.scissorCount = 1; VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo mu{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; mu.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT; VkPipelineColorBlendAttachmentState ba{}; ba.colorWriteMask = 15; VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = 1; cb.pAttachments = &ba;
  VkDynamicState dy[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dn.dynamicStateCount = 2; dn.pDynamicStates = dy;
  VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vi; gi.pInputAssemblyState = &ia; gi.pViewportState = &vs; gi.pRasterizationState = &rs; gi.pMultisampleState = &mu; gi.pColorBlendState = &cb; gi.pDynamicState = &dn; gi.layout = s.pl; gi.renderPass = rp;
  VkPipeline p; VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, nullptr, &p)); return s.recetas[f] = {rp, p};
}
// Arma la cadena de imágenes de la pantalla para la ventana actual. false: esta ventana no se puede usar (queda dicho por qué).
inline bool salida_arma(u32 w, u32 h) {
  auto& s = salida(); salida_prepara();
  if (wsi_android) {
    if (!s.ventana) return false;
    struct Info { VkStructureType sType; const void* pNext; u32 flags; void* window; } ci{VkStructureType(1000008000), nullptr, 0, s.ventana};
    auto mk = wsi<VkResult (*)(VkInstance, const Info*, const VkAllocationCallbacks*, VkSurfaceKHR*)>("vkCreateAndroidSurfaceKHR");
    if (!mk || mk(inst, &ci, nullptr, &s.sup) != VK_SUCCESS) { s.sup = VK_NULL_HANDLE; s.porque = "sin superficie"; return false; }
  } else {
    struct Info { VkStructureType sType; const void* pNext; u32 flags; } ci{VkStructureType(1000256000), nullptr, 0};
    auto mk = wsi<VkResult (*)(VkInstance, const Info*, const VkAllocationCallbacks*, VkSurfaceKHR*)>("vkCreateHeadlessSurfaceEXT");
    if (!mk || mk(inst, &ci, nullptr, &s.sup) != VK_SUCCESS) { s.sup = VK_NULL_HANDLE; s.porque = "sin superficie"; return false; }
  }
  auto no = [&](const char* q) { s.porque = q; salida_suelta_cadena(); return false; };
  VkBool32 ok = VK_FALSE; s.vkGetPhysicalDeviceSurfaceSupportKHR(phys, qfam, s.sup, &ok); if (!ok) return no("la cola no presenta");
  VkSurfaceCapabilitiesKHR caps{}; if (s.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, s.sup, &caps) != VK_SUCCESS) return no("sin datos de la superficie");
  u32 n = 0; s.vkGetPhysicalDeviceSurfaceFormatsKHR(phys, s.sup, &n, nullptr); std::vector<VkSurfaceFormatKHR> sf(n); if (n) s.vkGetPhysicalDeviceSurfaceFormatsKHR(phys, s.sup, &n, sf.data());
  const VkSurfaceFormatKHR* pick = nullptr; for (auto& f : sf) if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) { pick = &f; break; } if (!pick) return no("sin formato exacto de 8 bits");
  n = 0; s.vkGetPhysicalDeviceSurfacePresentModesKHR(phys, s.sup, &n, nullptr); std::vector<VkPresentModeKHR> pm(n); if (n) s.vkGetPhysicalDeviceSurfacePresentModesKHR(phys, s.sup, &n, pm.data());
  VkPresentModeKHR modo = VK_PRESENT_MODE_FIFO_KHR; for (auto m : pm) if (m == VK_PRESENT_MODE_MAILBOX_KHR) modo = m;  // siempre el cuadro más nuevo, sin hacer cola
  s.tam = caps.currentExtent; if (s.tam.width == 0xffffffffu) s.tam = {std::clamp(w, std::max<u32>(1, caps.minImageExtent.width), caps.maxImageExtent.width), std::clamp(h, std::max<u32>(1, caps.minImageExtent.height), caps.maxImageExtent.height)};
  if (!s.tam.width || !s.tam.height) return no("ventana vacía");
  VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR}; sc.surface = s.sup; sc.minImageCount = std::max<u32>(caps.minImageCount + 1, 3); if (caps.maxImageCount) sc.minImageCount = std::min(sc.minImageCount, caps.maxImageCount);
  s.leible = s.prueba && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
  sc.imageFormat = pick->format; sc.imageColorSpace = pick->colorSpace; sc.imageExtent = s.tam; sc.imageArrayLayers = 1; sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (s.leible ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0); sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  sc.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
  sc.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; for (auto a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) if (caps.supportedCompositeAlpha & a) { sc.compositeAlpha = a; break; }
  sc.presentMode = modo; sc.clipped = VK_TRUE;
  if (s.vkCreateSwapchainKHR(dev, &sc, nullptr, &s.cadena) != VK_SUCCESS) { s.cadena = VK_NULL_HANDLE; return no("sin cadena de imágenes"); }
  s.formato = pick->format; n = 0; s.vkGetSwapchainImagesKHR(dev, s.cadena, &n, nullptr); s.imagenes.resize(n); s.vkGetSwapchainImagesKHR(dev, s.cadena, &n, s.imagenes.data());
  const auto [rp, tubo] = salida_receta(s.formato); (void)tubo;
  for (auto im : s.imagenes) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = im; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = s.formato; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; VkImageView v; VK(vkCreateImageView(dev, &vi, nullptr, &v)); s.vistas.push_back(v);
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = rp; fi.attachmentCount = 1; fi.pAttachments = &v; fi.width = s.tam.width; fi.height = s.tam.height; fi.layers = 1; VkFramebuffer f; VK(vkCreateFramebuffer(dev, &fi, nullptr, &f)); s.marcos.push_back(f);
    VkSemaphoreCreateInfo se{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VkSemaphore h_; VK(s.vkCreateSemaphore(dev, &se, nullptr, &h_)); s.hechas.push_back(h_);
  }
  s.rehacer = false; ++s.ventanas; return true;
}
inline void salida_tropieza() { auto& s = salida(); ++s.fallos; if (++s.tropiezos >= 5) { s.rendida = true; std::fprintf(stderr, "salida directa: no se puede en esta pantalla (%s); vuelve el camino de siempre\n", s.porque.c_str()); } }
// Un giro: recoge lo que dejó la interfaz y, si hay algo nuevo que mostrar, lo entrega. Nunca espera a la pantalla.
inline void salida_gira_raw() {
  auto& s = salida();
  { std::unique_lock<std::mutex> l(s.puerta);
    if (s.hay_nueva) { void* w = s.nueva; s.nueva = nullptr; s.hay_nueva = false; l.unlock(); salida_suelta_cadena(); if (s.ventana && s.suelta) s.suelta(s.ventana); s.ventana = w; s.sucia = true; s.tropiezos = 0; s.rendida = false; l.lock(); }
    if (s.hay_vista) { s.vx = s.nx; s.vy = s.ny; s.vescala = s.nescala; s.vancho = s.nancho; s.vsuave = s.nsuave; s.hay_vista = false; s.sucia = true; } }
  if (!s.encendida || !s.sucia || !salida_sirve()) return;
  if (wsi_android && !s.ventana) { ++s.sin_ventana; return; }
  auto it = res.find(s.id); if (it == res.end() || !it->second.img || it->second.depth || it->second.kind) return; Res& x = it->second;
  if (s.rehacer) salida_suelta_cadena();
  if (!s.cadena && !salida_arma(x.w, x.h)) { salida_tropieza(); return; }
  auto& t = s.turnos[s.turno];
  salida_revisa(); recoge();
  if (t.vuela || salida_mandadas - salida_vistas >= 2) { ++s.sin_hueco; return; }   // dos cuadros por delante como mucho: más sería atraso, no velocidad
  u32 k = 0; const VkResult ar = s.vkAcquireNextImageKHR(dev, s.cadena, 0, t.libre, VK_NULL_HANDLE, &k);
  if (ar == VK_NOT_READY || ar == VK_TIMEOUT) { ++s.sin_hueco; return; }
  if (ar == VK_SUBOPTIMAL_KHR) s.rehacer = true;
  else if (ar != VK_SUCCESS) { s.porque = "la pantalla cambió"; s.rehacer = true; salida_tropieza(); return; }
  flow_close(waits_present);   // lo pintado hasta aquí va antes que este cuadro
  VK(vkResetFences(dev, 1, &t.f)); VK(s.vkResetCommandBuffer(t.c, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; VK(vkBeginCommandBuffer(t.c, &bi));
  if (s.pi_nueva || s.px_cambio) {   // la imagen del puntero solo sube cuando Linux la cambia
    std::memset(t.subida.p, 0, t.subida.size); for (u32 r = 0; r < s.ph; ++r) std::memcpy(t.subida.p + std::size_t(r) * kPuntero * 4, s.px.data() + std::size_t(r) * s.pw * 4, std::size_t(s.pw) * 4);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = s.pi; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; b.oldLayout = s.pi_nueva ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL; b.newLayout = VK_IMAGE_LAYOUT_GENERAL; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(t.c, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageExtent = {kPuntero, kPuntero, 1}; vkCmdCopyBufferToImage(t.c, t.subida.b, s.pi, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    s.pi_nueva = s.px_cambio = false;
  }
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER}; mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  vkCmdPipelineBarrier(t.c, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
  VkDescriptorImageInfo di[2] = {{s.ms, x.view, VK_IMAGE_LAYOUT_GENERAL}, {s.ms, s.pv, VK_IMAGE_LAYOUT_GENERAL}}; VkWriteDescriptorSet wr[2]{};
  for (u32 i = 0; i < 2; ++i) { wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; wr[i].dstSet = t.ds; wr[i].dstBinding = i; wr[i].descriptorCount = 1; wr[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr[i].pImageInfo = &di[i]; } vkUpdateDescriptorSets(dev, 2, wr, 0, nullptr);
  struct { float ox, oy, tw, th, cx, cy, cw, ch, escala; std::int32_t suave; } v{};
  const float W = float(s.tam.width), H = float(s.tam.height), razon = s.vancho > 0 ? W / s.vancho : 1.0f;
  v.tw = float(x.w); v.th = float(x.h); if (s.vescala > 0) { v.escala = s.vescala * razon; v.ox = s.vx * razon; v.oy = s.vy * razon; v.suave = s.vsuave; } else { v.escala = std::min(W / v.tw, H / v.th); v.ox = std::floor((W - v.tw * v.escala) / 2); v.oy = std::floor((H - v.th * v.escala) / 2); v.suave = 1; }
  if (std::fabs(v.escala - 1.0f) < 1e-6f && v.ox == std::floor(v.ox) && v.oy == std::floor(v.oy)) v.suave = 0;   // punto por punto: exacto
  v.cx = float(s.cx); v.cy = float(s.cy); v.cw = float(s.pw); v.ch = float(s.ph);
  const auto [rp, tubo] = salida_receta(s.formato); VkRenderPassBeginInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; ri.renderPass = rp; ri.framebuffer = s.marcos[k]; ri.renderArea = {{0, 0}, s.tam}; vkCmdBeginRenderPass(t.c, &ri, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdBindPipeline(t.c, VK_PIPELINE_BIND_POINT_GRAPHICS, tubo); VkViewport vp{0, 0, W, H, 0, 1}; vkCmdSetViewport(t.c, 0, 1, &vp); VkRect2D sc{{0, 0}, s.tam}; vkCmdSetScissor(t.c, 0, 1, &sc);
  vkCmdBindDescriptorSets(t.c, VK_PIPELINE_BIND_POINT_GRAPHICS, s.pl, 0, 1, &t.ds, 0, nullptr); vkCmdPushConstants(t.c, s.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof v, &v); vkCmdDraw(t.c, 3, 1, 0, 0); vkCmdEndRenderPass(t.c);
  if (s.capturar && s.leible) {   // solo en el banco
    const VkDeviceSize need = VkDeviceSize(s.tam.width) * s.tam.height * 4; if (s.captura.size < need) { salida_espera_turnos(); if (s.captura.b) { vkDestroyBuffer(dev, s.captura.b, nullptr); vkFreeMemory(dev, s.captura.m, nullptr); } s.captura = make_buf(need, VK_BUFFER_USAGE_TRANSFER_DST_BIT); }
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = s.imagenes[k]; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; b.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(t.c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b); VkBufferImageCopy rg{}; rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; rg.imageExtent = {s.tam.width, s.tam.height, 1}; vkCmdCopyImageToBuffer(t.c, s.imagenes[k], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.captura.b, 1, &rg);
    b.srcAccessMask = 0; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; b.dstAccessMask = 0; vkCmdPipelineBarrier(t.c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  }
  VK(vkEndCommandBuffer(t.c)); const VkPipelineStageFlags en = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.waitSemaphoreCount = 1; si.pWaitSemaphores = &t.libre; si.pWaitDstStageMask = &en; si.commandBufferCount = 1; si.pCommandBuffers = &t.c; si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s.hechas[k];
  VK(vkQueueSubmit(queue, 1, &si, t.f)); t.vuela = true; t.serie = ++salida_mandadas; salida_en_vuelo = salida_leyo = true; s.turno = (s.turno + 1) % u32(s.turnos.size());
  VkPresentInfoKHR pr{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR}; pr.waitSemaphoreCount = 1; pr.pWaitSemaphores = &s.hechas[k]; pr.swapchainCount = 1; pr.pSwapchains = &s.cadena; pr.pImageIndices = &k; const VkResult q = s.vkQueuePresentKHR(queue, &pr);
  if (q == VK_SUBOPTIMAL_KHR) s.rehacer = true; else if (q != VK_SUCCESS) { s.porque = "la pantalla no aceptó el cuadro"; s.rehacer = true; salida_tropieza(); return; }
  s.sucia = false; s.tropiezos = 0; ++s.cuadros;
}
inline void salida_gira() { auto& s = salida(); if (!started || broken) return; Clock k{s.ns}; try { salida_gira_raw(); } catch (const std::exception& e) { fail(e); } }
// Lo que dice la tarjeta.
inline void salida_enciende(u32 id) { auto& s = salida(); s.encendida = true; s.id = id; s.sucia = true; }
inline void salida_apaga() { auto& s = salida(); s.encendida = false; s.id = 0; s.px.clear(); s.pw = s.ph = 0; s.px_cambio = true; }
// Linux avisa que esa caja de su pantalla está lista. Si nada cambió ahí, no se entrega nada.
inline void salida_muestra(u32 id, u32 bx, u32 by, u32 bw, u32 bh) {
  auto& s = salida(); auto it = res.find(id); if (it == res.end()) return; Res& x = it->second; if (s.id != id) { s.id = id; x.touch_all(); }
  const bool toca = x.dx1 > x.dx0 && x.dy1 > x.dy0 && std::max(bx, x.dx0) < std::min(bx + bw, x.dx1) && std::max(by, x.dy0) < std::min(by + bh, x.dy1);
  if (!toca) { ++reads_saved; return; } x.dx0 = x.dy0 = x.dx1 = x.dy1 = 0; s.sucia = true; salida_gira();
}
inline void salida_puntero_imagen(const std::uint8_t* px, u32 w, u32 h) { auto& s = salida(); if (px && w && h && w <= kPuntero && h <= kPuntero) { s.px.assign(px, px + std::size_t(w) * h * 4); s.pw = w; s.ph = h; } else { s.px.clear(); s.pw = s.ph = 0; } s.px_cambio = s.sucia = true; }
inline void salida_puntero_en(std::int64_t x, std::int64_t y) { auto& s = salida(); if (s.cx == x && s.cy == y) return; s.cx = x; s.cy = y; if (s.pw) s.sucia = true; }
// Tamaño de la pantalla que va directa; 0 si ahora no va (ancho << 16 | alto).
inline u32 salida_tam() { auto& s = salida(); if (!s.encendida || !salida_sirve()) return 0; u32 w = 0, h = 0; return size_of(s.id, w, h) ? (w << 16 | h) : 0; }
inline std::string salida_json() { auto& s = salida(); char b[420]; std::snprintf(b, sizeof b, "{\"puede\":%d,\"encendida\":%d,\"rendida\":%d,\"ventana\":%d,\"cuadros\":%llu,\"sin_hueco\":%llu,\"sin_ventana\":%llu,\"ventanas\":%llu,\"fallos\":%llu,\"ms\":%llu,\"ancho\":%u,\"alto\":%u,\"porque\":\"%s\"}", int(can_swap), int(s.encendida), int(s.rendida), int(s.ventana != nullptr), (unsigned long long)s.cuadros, (unsigned long long)s.sin_hueco, (unsigned long long)s.sin_ventana, (unsigned long long)s.ventanas, (unsigned long long)s.fallos, (unsigned long long)(s.ns / 1000000), s.tam.width, s.tam.height, s.porque.c_str()); return b; }
}  // namespace mundox_gl::motor
