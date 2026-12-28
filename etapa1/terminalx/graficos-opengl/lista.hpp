// La lista entre Linux y la tarjeta: Linux deja el pedido y sigue; el motor OpenGL lo hace en su propio hilo.
//
// Avisar a la tarjeta ocurre con el bus de la máquina tomado: antes, todo el trabajo del motor cabía ahí dentro y los
// demás procesadores que pedían el bus se quedaban parados. Ahora dentro del bus sólo se anota.
//   · Un solo orden: subidas, dibujos, pantalla, puntero y bajas pasan por aquí, uno detrás de otro.
//   · Sólo se espera cuando Linux quiere leer lo pintado, o cuando la lista está llena.
//   · Los pedidos llevan su propia copia de los datos: Linux puede reusar su memoria en cuanto sigue.
#pragma once
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include "motor_gl.hpp"

namespace mundox_gl::lista {
using motor::u32;
#ifndef MXGL_LISTA_BYTES
#define MXGL_LISTA_BYTES (64u << 20)
#endif
#ifndef MXGL_LISTA_PEDIDOS
#define MXGL_LISTA_PEDIDOS 4096u
#endif
inline constexpr unsigned kCuadros = 2;   // cuadros anotados sin hacer: más sería atraso, no velocidad

class Lista {
 public:
  Lista() { (void)motor::salida(); hilo_ = std::thread([this] { trabaja(); }); }
  ~Lista() { { std::lock_guard<std::mutex> l(m_); fin_ = true; } hay_.notify_all(); hilo_.join(); }

  std::uint64_t pon(std::function<void()> f, std::size_t bytes = 0, bool cuadro = false) {
    const auto t0 = ahora(); std::unique_lock<std::mutex> l(m_);
    auto llena = [&] { return dentro_ && (bytes_ + bytes > MXGL_LISTA_BYTES || dentro_ >= MXGL_LISTA_PEDIDOS || (cuadro && cuadros_ >= kCuadros)); };
    if (llena()) { ++topes; ++esperan_; cupo_.wait(l, [&] { return !llena(); }); --esperan_; ns_topes += ahora() - t0; }
    q_.push_back({std::move(f), bytes, cuadro}); ++dentro_; bytes_ += bytes; cuadros_ += cuadro; const auto n = ++puestos_; hondo = std::max<std::uint64_t>(hondo, dentro_);
    const bool despierta = duerme_; l.unlock(); if (despierta) hay_.notify_one();
    ns_anota += ahora() - t0; return n;
  }
  // Pone el pedido y espera a que esté hecho (con todo lo anterior).
  void haz(std::function<void()> f) {
    const auto n = pon(std::move(f)); const auto t0 = ahora(); std::unique_lock<std::mutex> l(m_);
    ++esperan_; cupo_.wait(l, [&] { return hechos_ >= n; }); --esperan_; ++lecturas; ns_lecturas += ahora() - t0;
  }
  std::string json() {
    std::lock_guard<std::mutex> l(m_); char b[360];
    std::snprintf(b, sizeof b, "{\"pedidos\":%llu,\"hondo\":%llu,\"topes\":%llu,\"ms_topes\":%llu,\"esperas\":%llu,\"ms_esperas\":%llu,\"ms_anota\":%llu,\"ms_motor\":%llu}", (unsigned long long)puestos_, (unsigned long long)hondo, (unsigned long long)topes,
      (unsigned long long)(ns_topes / 1000000), (unsigned long long)lecturas, (unsigned long long)(ns_lecturas / 1000000), (unsigned long long)(ns_anota / 1000000), (unsigned long long)(ns_motor.load() / 1000000)); return b;
  }
  // Lo que los demás hilos pueden mirar sin esperar: el motor lo publica al acabar cada pedido.
  std::atomic<bool> sirve{false}, pendiente{false}, gira_puesta{false}; std::atomic<u32> tam{0};
  std::uint64_t hondo = 0, topes = 0, ns_topes = 0, lecturas = 0, ns_lecturas = 0; std::atomic<std::uint64_t> ns_anota{0}, ns_motor{0};

 private:
  using u64 = std::uint64_t;
  static u64 ahora() { return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
  struct Pedido { std::function<void()> f; std::size_t bytes = 0; bool cuadro = false; };
  void publica() {
    auto& s = motor::salida(); sirve = motor::salida_sirve(); tam = motor::salida_tam();
    std::lock_guard<std::mutex> l(s.puerta); pendiente = s.hay_nueva || s.hay_vista || (s.encendida && s.sucia && (s.ventana || !motor::wsi_android));
  }
  void trabaja() {
    std::unique_lock<std::mutex> l(m_);
    for (;;) {
      duerme_ = true; hay_.wait(l, [&] { return fin_ || !q_.empty(); }); duerme_ = false;
      if (q_.empty()) return;
      Pedido p = std::move(q_.front()); q_.pop_front(); l.unlock();
      const auto t0 = ahora(); try { p.f(); } catch (const std::exception& e) { motor::fail(e); }
      publica(); p.f = nullptr; ns_motor += ahora() - t0;
      l.lock(); ++hechos_; --dentro_; bytes_ -= p.bytes; cuadros_ -= p.cuadro; if (esperan_) cupo_.notify_all();
    }
  }
  std::mutex m_; std::condition_variable hay_, cupo_; std::deque<Pedido> q_; std::size_t dentro_ = 0, bytes_ = 0; unsigned cuadros_ = 0, esperan_ = 0; u64 puestos_ = 0, hechos_ = 0; bool fin_ = false, duerme_ = false;
  std::thread hilo_;
};
inline std::atomic<bool> encendida{false};
inline Lista& la() { static Lista l; encendida = true; return l; }

// Las mismas puertas del motor, por la lista.
inline bool start() { bool ok = false; la().haz([&] { ok = motor::start(); }); return ok; }
struct Creacion { u32 niveles = 1, fondo = 1, capas = 1; };
inline void resource_create(u32 id, u32 target, u32 format, u32 bind, u32 w, u32 h, Creacion c) {
  la().pon([=] { motor::next_levels = c.niveles; motor::next_depth = c.fondo; motor::next_layers = c.capas; motor::resource_create(id, target, format, bind, w, h); });
}
inline void resource_destroy(u32 id) { la().pon([=] { motor::resource_destroy(id); }); }
inline void context_destroy(u32 ctx) { la().pon([=] { motor::context_destroy(ctx); }); }
inline void upload(u32 id, const u32* caja, u32 paso, u32 nivel, u32 paso_capa, std::vector<std::uint8_t> d) {
  const std::array<u32, 6> c{caja[0], caja[1], caja[2], caja[3], caja[4], caja[5]}; const auto n = d.size();
  la().pon([=, d = std::move(d)] { motor::next_level = nivel; motor::next_layer_stride = paso_capa; motor::upload(id, c.data(), paso, d.data(), d.size()); }, n);
}
inline void submit(u32 ctx, const std::uint8_t* p, std::size_t n) { la().pon([ctx, d = std::vector<std::uint8_t>(p, p + n)] { motor::submit(ctx, d.data(), d.size()); }, n); }
inline bool read_box(u32 id, u32 x, u32 y, u32 w, u32 h, std::vector<std::uint8_t>& out) { bool ok = false; la().haz([&] { ok = motor::read_box(id, x, y, w, h, out); }); return ok; }
inline bool read_into(u32 id, u32 x, u32 y, u32 w, u32 h, std::uint8_t* d, std::size_t paso) { bool ok = false; la().haz([&] { ok = motor::read_into(id, x, y, w, h, d, paso); }); return ok; }
inline std::uint64_t read_changed(u32 id, u32 x, u32 y, u32 w, u32 h, std::uint8_t* d, std::size_t paso, u32* caja) { std::uint64_t n = 0; la().haz([&] { n = motor::read_changed(id, x, y, w, h, d, paso, caja); }); return n; }
inline void touch_all(u32 id) { la().pon([=] { motor::touch_all(id); }); }
inline void espera() { if (encendida) la().haz([] {}); }

// La pantalla.
inline bool salida_sirve() { return encendida && la().sirve; }
inline u32 salida_tam() { return encendida ? la().tam.load() : 0; }
inline void salida_gira() {   // sólo si hay algo que entregar, y una sola a la vez
  if (!encendida) return; auto& l = la(); if (!l.pendiente || l.gira_puesta.exchange(true)) return;
  l.pon([&l] { l.gira_puesta = false; motor::salida_gira(); });
}
inline void salida_enciende(u32 id) { la().pon([=] { motor::salida_enciende(id); }); }
inline void salida_apaga() { if (encendida) la().pon([] { motor::salida_apaga(); }); else motor::salida_apaga(); }
inline void salida_muestra(u32 id, u32 x, u32 y, u32 w, u32 h) { la().pon([=] { motor::salida_muestra(id, x, y, w, h); }, 0, true); }
inline void salida_puntero_imagen(const std::uint8_t* px, u32 w, u32 h) {
  std::vector<std::uint8_t> d; if (px && w && h && w <= motor::kPuntero && h <= motor::kPuntero) d.assign(px, px + std::size_t(w) * h * 4); const auto n = d.size();
  la().pon([w, h, d = std::move(d)] { motor::salida_puntero_imagen(d.empty() ? nullptr : d.data(), w, h); }, n); la().pendiente = true;
}
inline void salida_puntero_en(std::int64_t x, std::int64_t y) { la().pon([=] { motor::salida_puntero_en(x, y); }); la().pendiente = true; }
inline void salida_vista(float x, float y, float escala, float ancho, bool suave) { motor::salida_vista(x, y, escala, ancho, suave); if (encendida) la().pendiente = true; }
// La ventana anterior queda suelta al volver de aquí: Android la destruye justo después.
inline void salida_ventana(void* w) { motor::salida_ventana(w); if (encendida) la().haz([] { motor::salida_gira(); }); }
inline std::string stats_json() {
  if (!encendida) return motor::stats_json();
  std::string s; la().haz([&] { s = motor::stats_json(); }); if (!s.empty() && s.back() == '}') { s.pop_back(); s += ",\"lista\":" + la().json() + "}"; } return s;
}
}  // namespace mundox_gl::lista
