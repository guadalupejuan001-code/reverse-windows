// El grupo de un lienzo: todo lo que Linux mandó pintar en él, completo y todavía sin escribir para la gráfica.
//   prepara (lee a Linux y junta aquí) -> transforma (tiene el grupo entero en la mano) -> lista (se escribe y se entrega) -> pinta
// Cada orden lleva todo lo suyo: nada depende de la orden anterior, así que se pueden quitar, juntar o cambiar por otras.
// Las direcciones que lee la CPU (constantes, puntos, índices) siguen vivas y sin cambiar hasta que la gráfica termina.
#pragma once
#include <array>
#include <vector>

namespace mundox_gl::motor {
struct Enlace { u32 ranura = 0, salto = 0; VkBuffer b = VK_NULL_HANDLE; VkDeviceSize en = 0, tam = 0; const std::uint8_t* p = nullptr; };   // p: el búfer entero visto por la CPU; el dibujo empieza en p + en
struct Orden {
  enum Clase : std::uint8_t { Dibuja, Limpia } clase = Dibuja;
  bool indexado = false; std::uint8_t ancho_indice = 2; std::int32_t planos = -1, rejilla = -1;   // bloques de 128 bytes del grupo (-1 = no lleva)
  VkPipeline receta = VK_NULL_HANDLE; int vs = -1, fs = -1; u32 modo = 0;                          // qué sombreadores (own[vs], own[fs]) y qué figura
  VkDescriptorSet ds[2] = {}; const std::uint8_t* constantes[2] = {}; u32 nconstantes[2] = {};     // de puntos y de color
  std::uint64_t texturas = 0;                                                                      // huella de sus texturas y muestreadores: igual huella, mismas texturas
  VkViewport visor{}; VkRect2D recorte{}; float mezcla[4] = {}; u32 plantilla = 0;
  u32 enlace0 = 0, nenlaces = 0; VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize ib_en = 0; const std::uint8_t* ib_p = nullptr;
  u32 cuenta = 0, copias = 1, inicio = 0, copia0 = 0; int sesgo = 0;
  u32 limpia0 = 0, nlimpia = 0;                                                                    // clase Limpia
};
struct Grupo {
  std::vector<Orden> ordenes; std::vector<Enlace> enlaces; std::vector<std::array<u32, 32>> bloques; std::vector<VkClearAttachment> limpiezas; u32 w = 0, h = 0;
  void vacia() { ordenes.clear(); enlaces.clear(); bloques.clear(); limpiezas.clear(); }
  std::int32_t bloque(const void* p) { if (bloques.empty() || std::memcmp(bloques.back().data(), p, 128)) { bloques.emplace_back(); std::memcpy(bloques.back().data(), p, 128); } return std::int32_t(bloques.size() - 1); }
};
}  // namespace mundox_gl::motor
#ifdef MXGL_TRANSFORMA_DE_PRUEBA
#include MXGL_TRANSFORMA_DE_PRUEBA
#else
namespace mundox_gl::motor {
// TRANSFORMA. Aquí llega el grupo completo de un lienzo, justo antes de escribirse. Hoy sale tal como entró.
inline void transforma(Grupo&) {}
}  // namespace mundox_gl::motor
#endif
