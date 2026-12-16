#pragma once

#include "guest_triangle_work.hpp"
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace regraphics {

struct GuestRenderReceipt {
  std::uint64_t cpu_wall_ns = 0;
  std::optional<std::uint64_t> gpu_query_ns;
  std::uint64_t vertex_bytes = 0;
  bool hardware_reported = false;
  std::string renderer;
};

struct GuestEffect {
  float x, y, diameter; // Clip center and diameter in target pixels.
  std::uint32_t rgba;
};

// REgraphics GLES renderer for guest triangles and ordered effect splats.
// The context, program and buffers are reused across frames on one VM thread.
class GuestRenderer {
 public:
  GuestRenderer() = default;
  GuestRenderer(const GuestRenderer&) = delete;
  GuestRenderer& operator=(const GuestRenderer&) = delete;
  ~GuestRenderer() {
    if (display_ == EGL_NO_DISPLAY) return;
    if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
    if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
  }

  void prepare() {
    if (program_) return;
    const ScopedBinding binding;
    bind_target(1, 1);
  }
  const std::string& renderer_name() const noexcept { return name_; }
  bool hardware_reported() const noexcept { return hardware_reported_; }

  GuestRenderReceipt render(const xgpu::GuestTrianglePlan& plan, unsigned width, unsigned height,
                            std::uint32_t clear_rgba, std::vector<std::uint8_t>& bgra,
                            bool preserve_alpha = false) {
    using Clock = std::chrono::steady_clock;
    if (width == 0 || height == 0 || width > 1920 || height > 1080)
      throw std::invalid_argument("REgraphics guest target dimensions");
    if (plan.vertices.size() > xgpu::GuestTriangleWork::max_vertices || plan.vertices.size() % 3)
      throw std::invalid_argument("REgraphics guest vertex count");
    const auto started = Clock::now();
    const ScopedBinding binding;
    bind_target(width, height);

    glViewport(0, 0, width, height);
    glUseProgram(program_);
    glDisable(GL_BLEND);
    glDisable(GL_DITHER);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glClearColor(channel(clear_rgba, 0), channel(clear_rgba, 8), channel(clear_rgba, 16),
                 channel(clear_rgba, 24));
    glClearDepthf(1);
    glBindBuffer(GL_ARRAY_BUFFER, buffer_);
    const auto bytes = plan.vertices.size() * sizeof(xgpu::GuestVertex);
    if (bytes) {
      glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), plan.vertices.data(), GL_STREAM_DRAW);
      glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(xgpu::GuestVertex), nullptr);
      glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(xgpu::GuestVertex),
                            reinterpret_cast<const void*>(offsetof(xgpu::GuestVertex, rgba)));
      glEnableVertexAttribArray(0);
      glEnableVertexAttribArray(1);
    }
    check_gl("upload guest geometry");
    begin_timer();
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (bytes) glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(plan.vertices.size()));
    if (timer_) end_(GL_TIME_ELAPSED_EXT);
    check_gl("draw guest geometry");
    return readback(width, height, preserve_alpha, bytes, bgra, started);
  }

  GuestRenderReceipt render_effects(const std::vector<GuestEffect>& effects, unsigned width, unsigned height,
                                    std::uint32_t clear_rgba, std::vector<std::uint8_t>& bgra,
                                    bool preserve_alpha) {
    if (!width || !height || width > 1920 || height > 1080)
      throw std::invalid_argument("REgraphics effect target dimensions");
    const auto started = std::chrono::steady_clock::now();
    const ScopedBinding binding;
    bind_target(width, height);
    if (!effects_program_) initialize_effects();

    // Use quads so GLES2 devices with a small hardware point-size limit
    // preserve the same pixel-space footprint at full resolution.
    static constexpr std::array<std::array<float, 2>, 6> corners{{
        {{-1, -1}}, {{1, -1}}, {{1, 1}}, {{-1, -1}}, {{1, 1}}, {{-1, 1}}}};
    effect_vertices_.clear();
    effect_vertices_.reserve(effects.size() * corners.size());
    for (const auto& effect : effects) {
      const auto dx = effect.diameter / width, dy = effect.diameter / height;
      for (const auto& corner : corners) {
        effect_vertices_.push_back({effect.x + corner[0] * dx, effect.y + corner[1] * dy,
                                    corner[0], corner[1], effect.rgba});
      }
    }
    glViewport(0, 0, width, height);
    glUseProgram(effects_program_);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DITHER);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    const auto alpha = channel(clear_rgba, 24);
    glClearColor(channel(clear_rgba, 0) * alpha, channel(clear_rgba, 8) * alpha,
                 channel(clear_rgba, 16) * alpha, alpha);
    glBindBuffer(GL_ARRAY_BUFFER, buffer_);
    const auto bytes = effect_vertices_.size() * sizeof(EffectVertex);
    if (bytes) {
      glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(bytes), effect_vertices_.data(), GL_STREAM_DRAW);
      glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(EffectVertex), nullptr);
      glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(EffectVertex),
                            reinterpret_cast<const void*>(offsetof(EffectVertex, rgba)));
      glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(EffectVertex),
                            reinterpret_cast<const void*>(offsetof(EffectVertex, u)));
      glEnableVertexAttribArray(0);
      glEnableVertexAttribArray(1);
      glEnableVertexAttribArray(2);
    }
    check_gl("upload guest effect splats");
    begin_timer();
    glClear(GL_COLOR_BUFFER_BIT);
    if (bytes) glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(effect_vertices_.size()));
    if (timer_) end_(GL_TIME_ELAPSED_EXT);
    glDisableVertexAttribArray(2);
    check_gl("draw guest effect splats");
    return readback(width, height, preserve_alpha, bytes, bgra, started);
  }

 private:
  using Clock = std::chrono::steady_clock;

  void begin_timer() const {
    if (!timer_) return;
    GLint discarded = GL_FALSE;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &discarded);
    begin_(GL_TIME_ELAPSED_EXT, timer_);
  }

  GuestRenderReceipt readback(unsigned width, unsigned height, bool preserve_alpha, std::size_t bytes,
                              std::vector<std::uint8_t>& bgra, Clock::time_point started) {
    const auto pitch = std::size_t(width) * 4;
    rgba_.resize(pitch * height);
    bgra.resize(rgba_.size());
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba_.data());
    check_gl("read guest color attachment");
    std::optional<std::uint64_t> elapsed;
    if (timer_) {
      GLint disjoint = GL_FALSE;
      GLuint ready = 0;
      glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
      available_(timer_, GL_QUERY_RESULT_AVAILABLE_EXT, &ready);
      if (!disjoint && ready) {
        GLuint64 value = 0;
        result_(timer_, GL_QUERY_RESULT_EXT, &value);
        glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        if (!disjoint) elapsed = value;
      }
      check_gl("guest elapsed-time query");
    }
    for (unsigned y = 0; y < height; ++y) {
      const auto* source = rgba_.data() + (height - y - 1) * pitch;
      auto* destination = bgra.data() + y * pitch;
      for (std::size_t x = 0; x < pitch; x += 4) {
        destination[x] = source[x + 2];
        destination[x + 1] = source[x + 1];
        destination[x + 2] = source[x];
        destination[x + 3] = preserve_alpha ? source[x + 3] : 0; // VBE reserves the fourth byte.
      }
    }
    return {static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count()),
            elapsed, bytes, hardware_reported_, name_};
  }

  struct EffectVertex {
    float x, y, u, v;
    std::uint32_t rgba;
  };
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLSurface surface_ = EGL_NO_SURFACE;
  EGLConfig config_{};
  bool hardware_reported_ = false;
  unsigned width_ = 0, height_ = 0;
  GLuint program_ = 0, effects_program_ = 0, buffer_ = 0, timer_ = 0;
  PFNGLBEGINQUERYEXTPROC begin_ = nullptr;
  PFNGLENDQUERYEXTPROC end_ = nullptr;
  PFNGLGETQUERYOBJECTUIVEXTPROC available_ = nullptr;
  PFNGLGETQUERYOBJECTUI64VEXTPROC result_ = nullptr;
  std::vector<std::uint8_t> rgba_;
  std::vector<EffectVertex> effect_vertices_;
  std::string name_;

  static float channel(std::uint32_t rgba, unsigned shift) {
    return static_cast<float>((rgba >> shift) & 255U) / 255.0f;
  }
  static void require(bool value, const char* operation) {
    if (!value) throw std::runtime_error(std::string("REgraphics: ") + operation);
  }
  static void check_gl(const char* operation) { require(glGetError() == GL_NO_ERROR, operation); }

  // EGL bindings are local to a thread and client API. Startup and the first
  // draw can run on different threads and can share a caller's EGL display.
  class ScopedBinding {
   public:
    ScopedBinding() : api_(eglQueryAPI()) {
      require(eglBindAPI(EGL_OPENGL_ES_API), "select guest GLES API");
      context_ = eglGetCurrentContext();
      display_ = eglGetCurrentDisplay();
      draw_ = eglGetCurrentSurface(EGL_DRAW);
      read_ = eglGetCurrentSurface(EGL_READ);
    }
    ~ScopedBinding() {
      const auto current = eglGetCurrentDisplay();
      if (context_ != EGL_NO_CONTEXT)
        eglMakeCurrent(display_, draw_, read_, context_);
      else if (current != EGL_NO_DISPLAY)
        eglMakeCurrent(current, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (api_ != EGL_OPENGL_ES_API) eglBindAPI(api_);
    }
    ScopedBinding(const ScopedBinding&) = delete;
    ScopedBinding& operator=(const ScopedBinding&) = delete;
   private:
    EGLenum api_;
    EGLContext context_;
    EGLDisplay display_;
    EGLSurface draw_, read_;
  };

  void bind_target(unsigned width, unsigned height) {
    open(width, height);
    require(eglMakeCurrent(display_, surface_, surface_, context_), "bind guest target");
    if (!program_) initialize_program();
  }

  void open(unsigned width, unsigned height) {
    if (display_ == EGL_NO_DISPLAY) {
      // EGL_DEFAULT_DISPLAY is shared with the Android UI and other VMs.
      // Reuse one initialization per process. Each renderer owns only its
      // context and surfaces, so its destruction cannot terminate this display.
      static const EGLDisplay shared = [] {
        const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        require(display != EGL_NO_DISPLAY && eglInitialize(display, nullptr, nullptr), "initialize EGL");
        return display;
      }();
      display_ = shared;
    }
    if (context_ == EGL_NO_CONTEXT) {
      const EGLint attributes[]{EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
          EGL_DEPTH_SIZE, 24, EGL_SAMPLE_BUFFERS, 0, EGL_NONE};
      EGLint count = 0;
      require(eglChooseConfig(display_, attributes, &config_, 1, &count) && count == 1,
              "choose RGBA8888/depth pbuffer");
      const EGLint options[]{EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
      context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, options);
      require(context_ != EGL_NO_CONTEXT, "create guest GLES context");
    }
    if (surface_ == EGL_NO_SURFACE || width != width_ || height != height_) {
      const EGLint size[]{EGL_WIDTH, static_cast<EGLint>(width), EGL_HEIGHT, static_cast<EGLint>(height), EGL_NONE};
      const auto next = eglCreatePbufferSurface(display_, config_, size);
      require(next != EGL_NO_SURFACE, "create guest color attachment");
      if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
      surface_ = next;
      width_ = width;
      height_ = height;
    }
  }

  static GLuint compile(GLenum type, const char* source) {
    const auto shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint okay = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &okay);
    if (!okay) {
      std::array<GLchar, 512> log{};
      glGetShaderInfoLog(shader, log.size(), nullptr, log.data());
      glDeleteShader(shader);
      throw std::runtime_error(std::string("REgraphics guest shader: ") + log.data());
    }
    return shader;
  }

  static GLuint link_program(const char* vertex, const char* fragment, bool effect = false) {
    GLuint vs = 0, fs = 0, next = 0;
    try {
      vs = compile(GL_VERTEX_SHADER, vertex);
      fs = compile(GL_FRAGMENT_SHADER, fragment);
      next = glCreateProgram();
      glAttachShader(next, vs);
      glAttachShader(next, fs);
      glBindAttribLocation(next, 0, "position");
      glBindAttribLocation(next, 1, "color");
      if (effect) glBindAttribLocation(next, 2, "corner");
      glLinkProgram(next);
      GLint linked = 0;
      glGetProgramiv(next, GL_LINK_STATUS, &linked);
      require(linked, "link guest shader");
      check_gl("initialize guest shader");
    } catch (...) {
      if (next) glDeleteProgram(next);
      if (vs) glDeleteShader(vs);
      if (fs) glDeleteShader(fs);
      throw;
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return next;
  }

  void initialize_effects() {
    constexpr auto vertex = "attribute vec2 position; attribute vec4 color; attribute vec2 corner;"
        "varying mediump vec4 rgba; varying mediump vec2 uv; void main(){"
        "gl_Position=vec4(position,0.0,1.0);rgba=color;uv=corner;}";
    constexpr auto fragment = "precision mediump float; varying mediump vec4 rgba; varying mediump vec2 uv;"
        "void main(){float a=rgba.a*(1.0-smoothstep(0.12,1.0,dot(uv,uv)));"
        "gl_FragColor=vec4(rgba.rgb*a,a);}";
    effects_program_ = link_program(vertex, fragment, true);
  }

  void initialize_program() {
    // D3D z is [0,w], GLES z is [-w,w]. Both use +Y up before viewport.
    constexpr auto vertex = "attribute vec4 position; attribute vec4 color;"
        "varying mediump vec4 rgba; void main(){"
        "gl_Position=vec4(position.xy,2.0*position.z-position.w,position.w);rgba=color;}";
    constexpr auto fragment = "precision mediump float; varying mediump vec4 rgba;"
        "void main(){gl_FragColor=rgba;}";
    const auto next = link_program(vertex, fragment);
    GLuint buffer = 0;
    try {
      glGenBuffers(1, &buffer);
      require(buffer, "allocate guest geometry buffer");
      check_gl("initialize guest geometry buffer");
      const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
      name_ = renderer ? renderer : "";
      std::string_view name = name_;
      hardware_reported_ = name.find("Mali") != name.npos || name.find("Adreno") != name.npos ||
          name.find("PowerVR") != name.npos || name.find("Apple GPU") != name.npos;
      if (name.find("SwiftShader") != name.npos || name.find("llvmpipe") != name.npos ||
          name.find("Software") != name.npos || name.find("Emulator") != name.npos)
        hardware_reported_ = false;
      initialize_timer();
      program_ = next;
      buffer_ = buffer;
    } catch (...) {
      glDeleteBuffers(1, &buffer);
      glDeleteProgram(next);
      throw;
    }
  }

  void initialize_timer() {
    const auto* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (!extensions || (std::string(" ") + extensions + " ").find(" GL_EXT_disjoint_timer_query ") ==
            std::string::npos) return;
    const auto gen = reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
    const auto bits = reinterpret_cast<PFNGLGETQUERYIVEXTPROC>(eglGetProcAddress("glGetQueryivEXT"));
    begin_ = reinterpret_cast<PFNGLBEGINQUERYEXTPROC>(eglGetProcAddress("glBeginQueryEXT"));
    end_ = reinterpret_cast<PFNGLENDQUERYEXTPROC>(eglGetProcAddress("glEndQueryEXT"));
    available_ = reinterpret_cast<PFNGLGETQUERYOBJECTUIVEXTPROC>(eglGetProcAddress("glGetQueryObjectuivEXT"));
    result_ = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
    if (!gen || !bits || !begin_ || !end_ || !available_ || !result_) return;
    GLint precision = 0;
    bits(GL_TIME_ELAPSED_EXT, GL_QUERY_COUNTER_BITS_EXT, &precision);
    if (glGetError() == GL_NO_ERROR && precision > 0) {
      gen(1, &timer_);
      if (glGetError() != GL_NO_ERROR) timer_ = 0;
    }
  }
};

}  // namespace regraphics
