#include <lattice/canvas_lua/canvas.h>
#include "lua_context.hpp"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {

constexpr size_t kDefaultMemory = 2U * 1024U * 1024U;
constexpr uint64_t kDefaultInstructions = 200'000;
constexpr uint32_t kDefaultCommands = 4096;
constexpr size_t kMaximumMemory = 64U * 1024U * 1024U;
constexpr size_t kMaximumSource = 1024U * 1024U;
constexpr uint64_t kMaximumInstructions = 10'000'000;
constexpr uint32_t kMaximumCommands = 65'536;

struct Runtime {
  size_t memory_limit = kDefaultMemory;
  size_t memory_used = 0;
  uint64_t instruction_limit = kDefaultInstructions;
  uint64_t instruction_count = 0;
  uint32_t command_limit = kDefaultCommands;
  uint32_t command_count = 0;
  const char* error = nullptr;
  const lattice_canvas_lua_context_v1* context = nullptr;
  lattice_render_command_list_v2* staging = nullptr;
  int render_ref = LUA_NOREF;
  uint32_t requested_bar_count = 0;
  lua_State* lua = nullptr;

  ~Runtime() {
    if (lua != nullptr) lua_close(lua);
  }
};

struct OwnedRuntime {
  Runtime runtime;

  OwnedRuntime() = default;
  OwnedRuntime(const OwnedRuntime&) = delete;
  OwnedRuntime& operator=(const OwnedRuntime&) = delete;
};

}  // namespace

struct lattice_canvas_lua_view {
  lattice_canvas_lua_options_v1 options{};
  std::unique_ptr<OwnedRuntime> active;
};

namespace {

void set_error(char* buffer, size_t capacity, const char* message) {
  if (buffer == nullptr || capacity == 0) return;
  const char* source = message == nullptr ? "unknown Lua canvas error" : message;
  std::snprintf(buffer, capacity, "%s", source);
}

void* limited_alloc(void* userdata, void* pointer, size_t old_size,
                    size_t new_size) {
  auto* runtime = static_cast<Runtime*>(userdata);
  if (new_size == 0) {
    std::free(pointer);
    if (pointer != nullptr)
      runtime->memory_used -= std::min(runtime->memory_used, old_size);
    return nullptr;
  }
  const size_t old_actual = pointer == nullptr ? 0 : old_size;
  const size_t base = runtime->memory_used -
                      std::min(runtime->memory_used, old_actual);
  if (new_size > runtime->memory_limit - std::min(base, runtime->memory_limit))
    return nullptr;
  void* replacement = std::realloc(pointer, new_size);
  if (replacement == nullptr) return nullptr;
  runtime->memory_used = base + new_size;
  return replacement;
}

void instruction_hook(lua_State* lua, lua_Debug*) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  runtime->instruction_count += 1000;
  if (runtime->instruction_count > runtime->instruction_limit) {
    runtime->error = "Lua instruction limit exceeded";
    luaL_error(lua, "%s", runtime->error);
  }
}

void open_library(lua_State* lua, const char* name, lua_CFunction opener) {
  luaL_requiref(lua, name, opener, 1);
  lua_pop(lua, 1);
}

void open_safe_environment(lua_State* lua) {
  open_library(lua, LUA_GNAME, luaopen_base);
  open_library(lua, LUA_TABLIBNAME, luaopen_table);
  open_library(lua, LUA_STRLIBNAME, luaopen_string);
  open_library(lua, LUA_MATHLIBNAME, luaopen_math);
  open_library(lua, LUA_UTF8LIBNAME, luaopen_utf8);
  lua_getglobal(lua, LUA_GNAME);
  for (const char* name : {"dofile", "loadfile", "load", "collectgarbage",
                           "print"}) {
    lua_pushnil(lua);
    lua_setfield(lua, -2, name);
  }
  lua_getfield(lua, -1, LUA_MATHLIBNAME);
  lua_pushnil(lua);
  lua_setfield(lua, -2, "random");
  lua_pushnil(lua);
  lua_setfield(lua, -2, "randomseed");
  lua_pop(lua, 2);
}

bool finite(float value) { return std::isfinite(value); }

bool read_color(lua_State* lua, int index, float color[4]) {
  if (!lua_istable(lua, index)) return false;
  for (int component = 0; component < 4; ++component) {
    lua_rawgeti(lua, index, component + 1);
    if (!lua_isnumber(lua, -1)) {
      lua_pop(lua, 1);
      return false;
    }
    color[component] = static_cast<float>(lua_tonumber(lua, -1));
    lua_pop(lua, 1);
    if (!finite(color[component]) || color[component] < 0.0F ||
        color[component] > 1.0F)
      return false;
  }
  return true;
}

bool emit_rectangle(Runtime* runtime, float x, float y, float width,
                    float height, const float color[4], float radius) {
  const auto* context = runtime->context;
  if (++runtime->command_count > runtime->command_limit) return false;
  lattice_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = LATTICE_RENDER_COMMAND_RECTANGLE;
  std::copy(color, color + 4, command.base.color);
  command.base.x = context->area.x + x;
  command.base.y = context->area.y + y;
  if (!finite(command.base.x) || !finite(command.base.y) ||
      !finite(command.base.x + width) || !finite(command.base.y + height))
    return false;
  command.base.width = width;
  command.base.height = height;
  command.base.corner_radius = radius;
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x;
  command.base.clip_y = context->area.y;
  command.base.clip_width = context->area.width;
  command.base.clip_height = context->area.height;
  return lattice_render_command_list_v2_emit(runtime->staging, &command) != 0;
}

int canvas_circle(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 4 && count != 6)
    return luaL_error(lua, "canvas.circle expects x, y, radius, fill color, and optional stroke color and width");
  float values[3]{};
  for (int i = 0; i < 3; ++i) {
    if (!lua_isnumber(lua, i + 1))
      return luaL_error(lua, "canvas.circle geometry must be numeric");
    values[i] = static_cast<float>(lua_tonumber(lua, i + 1));
    if (!finite(values[i]))
      return luaL_error(lua, "canvas.circle geometry must be finite");
  }
  if (values[2] <= 0.0F)
    return luaL_error(lua, "canvas.circle radius must be positive");
  float color[4]{};
  if (!read_color(lua, 4, color))
    return luaL_error(lua, "canvas.circle color must be an RGBA array in [0, 1]");
  float stroke_color[4]{};
  float stroke_width = 0.0F;
  if (count == 6) {
    if (!read_color(lua, 5, stroke_color))
      return luaL_error(lua, "canvas.circle stroke color must be an RGBA array in [0, 1]");
    if (!lua_isnumber(lua, 6))
      return luaL_error(lua, "canvas.circle stroke width must be numeric");
    stroke_width = static_cast<float>(lua_tonumber(lua, 6));
    if (!finite(stroke_width) || stroke_width < 0.0F)
      return luaL_error(lua, "canvas.circle stroke width must be nonnegative and finite");
  }
  if (stroke_width > 0.0F &&
      !emit_rectangle(runtime, values[0] - values[2], values[1] - values[2],
                      values[2] * 2.0F, values[2] * 2.0F, stroke_color, values[2]))
    return luaL_error(lua, "unable to record Lua canvas circle stroke");
  const float fill_radius = std::max(0.0F, values[2] - stroke_width);
  if (fill_radius == 0.0F) return 0;
  if (!emit_rectangle(runtime, values[0] - fill_radius, values[1] - fill_radius,
                      fill_radius * 2.0F, fill_radius * 2.0F, color, fill_radius))
    return luaL_error(lua, "unable to record Lua canvas circle");
  return 0;
}

int canvas_ellipse(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 5 && count != 7)
    return luaL_error(lua, "canvas.ellipse expects x, y, radius_x, radius_y, fill color, and optional stroke color and width");
  float values[4]{};
  for (int i = 0; i < 4; ++i) {
    if (!lua_isnumber(lua, i + 1))
      return luaL_error(lua, "canvas.ellipse geometry must be numeric");
    values[i] = static_cast<float>(lua_tonumber(lua, i + 1));
    if (!finite(values[i]))
      return luaL_error(lua, "canvas.ellipse geometry must be finite");
  }
  if (values[2] <= 0.0F || values[3] <= 0.0F)
    return luaL_error(lua, "canvas.ellipse radii must be positive");
  float color[4]{};
  if (!read_color(lua, 5, color))
    return luaL_error(lua, "canvas.ellipse color must be an RGBA array in [0, 1]");
  float stroke_color[4]{};
  float stroke_width = 0.0F;
  if (count == 7) {
    if (!read_color(lua, 6, stroke_color))
      return luaL_error(lua, "canvas.ellipse stroke color must be an RGBA array in [0, 1]");
    if (!lua_isnumber(lua, 7))
      return luaL_error(lua, "canvas.ellipse stroke width must be numeric");
    stroke_width = static_cast<float>(lua_tonumber(lua, 7));
    if (!finite(stroke_width) || stroke_width < 0.0F)
      return luaL_error(lua, "canvas.ellipse stroke width must be nonnegative and finite");
  }
  const auto draw_ellipse = [&](float radius_x, float radius_y,
                                const float draw_color[4]) {
    constexpr uint32_t strips = 96;
    const float strip_height = radius_y * 2.0F / strips;
    for (uint32_t i = 0; i < strips; ++i) {
      const float y = -radius_y + (static_cast<float>(i) + 0.5F) * strip_height;
      const float ratio = y / radius_y;
      const float half_width = radius_x * std::sqrt(std::max(0.0F, 1.0F - ratio * ratio));
      if (!emit_rectangle(runtime, values[0] - half_width,
                          values[1] + y - strip_height * 0.5F,
                          half_width * 2.0F, strip_height + 0.05F,
                          draw_color, 0.0F))
        return false;
    }
    return true;
  };
  if (stroke_width > 0.0F &&
      !draw_ellipse(values[2], values[3], stroke_color))
    return luaL_error(lua, "unable to record Lua canvas ellipse stroke");
  const float fill_radius_x = values[2] - stroke_width;
  const float fill_radius_y = values[3] - stroke_width;
  if (fill_radius_x > 0.0F && fill_radius_y > 0.0F &&
      !draw_ellipse(fill_radius_x, fill_radius_y, color))
    return luaL_error(lua, "unable to record Lua canvas ellipse");
  return 0;
}

bool draw_line(Runtime* runtime, float x1, float y1, float x2, float y2,
               float thickness, const float color[4]) {
  const auto* context = runtime->context;
  const double dx = static_cast<double>(x2) - x1;
  const double dy = static_cast<double>(y2) - y1;

  // Clip the centerline before tessellating it into rounded rectangle stamps.
  // The emitted stamps already carry the render-area clip, so keeping their
  // centers inside the area preserves edge coverage and avoids work far
  // outside the widget bounds.
  const double left = 0.0;
  const double top = 0.0;
  const double right = context->area.width;
  const double bottom = context->area.height;
  double t_min = 0.0;
  double t_max = 1.0;
  const auto clip = [&t_min, &t_max](double p, double q) {
    if (std::abs(p) < 1e-12) return q >= 0.0;
    const double ratio = q / p;
    if (p < 0.0) {
      if (ratio > t_max) return false;
      t_min = std::max(t_min, ratio);
    } else {
      if (ratio < t_min) return false;
      t_max = std::min(t_max, ratio);
    }
    return true;
  };
  if (!clip(-dx, static_cast<double>(x1) - left) ||
      !clip(dx, right - static_cast<double>(x1)) ||
      !clip(-dy, static_cast<double>(y1) - top) ||
      !clip(dy, bottom - static_cast<double>(y1)) || t_min > t_max)
    return true;
  const float clipped_x1 = static_cast<float>(x1 + dx * t_min);
  const float clipped_y1 = static_cast<float>(y1 + dy * t_min);
  const float clipped_x2 = static_cast<float>(x1 + dx * t_max);
  const float clipped_y2 = static_cast<float>(y1 + dy * t_max);
  const double distance = std::hypot(
      static_cast<double>(clipped_x2) - clipped_x1,
      static_cast<double>(clipped_y2) - clipped_y1);
  const auto steps = static_cast<uint32_t>(std::clamp(
      std::ceil(distance / std::max(0.5, static_cast<double>(thickness) * 0.45)),
      1.0, 2048.0));
  for (uint32_t step = 0; step <= steps; ++step) {
    const float t = static_cast<float>(step) / steps;
    const float x = clipped_x1 + (clipped_x2 - clipped_x1) * t;
    const float y = clipped_y1 + (clipped_y2 - clipped_y1) * t;
    if (!emit_rectangle(runtime, x - thickness * 0.5F,
                        y - thickness * 0.5F, thickness, thickness, color,
                        thickness * 0.5F))
      return false;
  }
  return true;
}

int canvas_line(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 5 && count != 6)
    return luaL_error(lua, "canvas.line expects x1, y1, x2, y2, color, and optional thickness");
  float values[4]{};
  for (int i = 0; i < 4; ++i) {
    if (!lua_isnumber(lua, i + 1))
      return luaL_error(lua, "canvas.line geometry must be numeric");
    values[i] = static_cast<float>(lua_tonumber(lua, i + 1));
    if (!finite(values[i]))
      return luaL_error(lua, "canvas.line geometry must be finite");
  }
  float color[4]{};
  if (!read_color(lua, 5, color))
    return luaL_error(lua, "canvas.line color must be an RGBA array in [0, 1]");
  float thickness = 2.0F;
  if (count == 6) {
    if (!lua_isnumber(lua, 6))
      return luaL_error(lua, "canvas.line thickness must be numeric");
    thickness = static_cast<float>(lua_tonumber(lua, 6));
  }
  if (!finite(thickness) || thickness <= 0.0F)
    return luaL_error(lua, "canvas.line thickness must be positive and finite");
  if (!draw_line(runtime, values[0], values[1], values[2], values[3], thickness, color))
    return luaL_error(lua, "unable to record Lua canvas line");
  return 0;
}

int canvas_curve(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 9 && count != 10)
    return luaL_error(lua, "canvas.curve expects four points, color, and optional thickness");
  float p[8]{};
  for (int i = 0; i < 8; ++i) {
    if (!lua_isnumber(lua, i + 1))
      return luaL_error(lua, "canvas.curve points must be numeric");
    p[i] = static_cast<float>(lua_tonumber(lua, i + 1));
    if (!finite(p[i]))
      return luaL_error(lua, "canvas.curve points must be finite");
  }
  float color[4]{};
  if (!read_color(lua, 9, color))
    return luaL_error(lua, "canvas.curve color must be an RGBA array in [0, 1]");
  float thickness = 2.0F;
  if (count == 10) {
    if (!lua_isnumber(lua, 10))
      return luaL_error(lua, "canvas.curve thickness must be numeric");
    thickness = static_cast<float>(lua_tonumber(lua, 10));
  }
  if (!finite(thickness) || thickness <= 0.0F)
    return luaL_error(lua, "canvas.curve thickness must be positive and finite");
  const double estimate = std::hypot(p[2] - p[0], p[3] - p[1]) +
      std::hypot(p[4] - p[2], p[5] - p[3]) +
      std::hypot(p[6] - p[4], p[7] - p[5]);
  const uint32_t segments = static_cast<uint32_t>(std::clamp(
      std::ceil(estimate / std::max(0.5, static_cast<double>(thickness) * 0.45)),
      1.0, 2048.0));
  float previous_x = p[0];
  float previous_y = p[1];
  for (uint32_t i = 1; i <= segments; ++i) {
    const float t = static_cast<float>(i) / segments;
    const float u = 1.0F - t;
    const float x = u*u*u*p[0] + 3*u*u*t*p[2] + 3*u*t*t*p[4] + t*t*t*p[6];
    const float y = u*u*u*p[1] + 3*u*u*t*p[3] + 3*u*t*t*p[5] + t*t*t*p[7];
    if (!draw_line(runtime, previous_x, previous_y, x, y, thickness, color))
      return luaL_error(lua, "unable to record Lua canvas curve");
    previous_x = x;
    previous_y = y;
  }
  return 0;
}

bool valid_options(const lattice_canvas_lua_options_v1* options) {
  return options != nullptr && options->struct_size >= sizeof(*options) &&
         (options->max_memory_bytes == 0 ||
          options->max_memory_bytes <= kMaximumMemory) &&
         (options->max_instructions_per_call == 0 ||
          options->max_instructions_per_call <= kMaximumInstructions) &&
         (options->max_commands_per_call == 0 ||
          options->max_commands_per_call <= kMaximumCommands);
}

int canvas_rect(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* context = runtime->context;
  if (context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 5 && count != 6 && count != 7 && count != 8)
    return luaL_error(lua, "canvas.rect expects x, y, width, height, fill color, and optional radius, stroke color, and stroke width");
  float values[4]{};
  for (int index = 0; index < 4; ++index) {
    if (!lua_isnumber(lua, index + 1))
      return luaL_error(lua, "canvas.rect geometry must be numeric");
    values[index] = static_cast<float>(lua_tonumber(lua, index + 1));
    if (!finite(values[index]))
      return luaL_error(lua, "canvas.rect geometry must be finite");
  }
  if (values[2] <= 0.0F || values[3] <= 0.0F)
    return luaL_error(lua, "canvas.rect dimensions must be positive");
  if (!lua_istable(lua, 5))
    return luaL_error(lua, "canvas.rect color must be an RGBA array");
  float color[4]{};
  for (int index = 0; index < 4; ++index) {
    lua_rawgeti(lua, 5, index + 1);
    if (!lua_isnumber(lua, -1)) {
      lua_pop(lua, 1);
      return luaL_error(lua, "canvas.rect color must have four numeric components");
    }
    color[index] = static_cast<float>(lua_tonumber(lua, -1));
    lua_pop(lua, 1);
    if (!finite(color[index]) || color[index] < 0.0F || color[index] > 1.0F)
      return luaL_error(lua, "canvas.rect color components must be in [0, 1]");
  }
  float radius = 0.0F;
  int stroke_color_index = 0;
  int stroke_width_index = 0;
  if (count == 6 || count == 8) {
    if (!lua_isnumber(lua, 6))
      return luaL_error(lua, "canvas.rect radius must be numeric");
    radius = static_cast<float>(lua_tonumber(lua, 6));
    if (!finite(radius) || radius < 0.0F)
      return luaL_error(lua, "canvas.rect radius must be finite and nonnegative");
    if (count == 8) {
      stroke_color_index = 7;
      stroke_width_index = 8;
    }
  } else if (count == 7) {
    stroke_color_index = 6;
    stroke_width_index = 7;
  }
  float stroke_color[4]{};
  float stroke_width = 0.0F;
  if (stroke_color_index != 0) {
    if (!read_color(lua, stroke_color_index, stroke_color))
      return luaL_error(lua, "canvas.rect stroke color must be an RGBA array in [0, 1]");
    if (!lua_isnumber(lua, stroke_width_index))
      return luaL_error(lua, "canvas.rect stroke width must be numeric");
    stroke_width = static_cast<float>(lua_tonumber(lua, stroke_width_index));
    if (!finite(stroke_width) || stroke_width < 0.0F)
      return luaL_error(lua, "canvas.rect stroke width must be nonnegative and finite");
  }
  if (stroke_width > 0.0F &&
      !emit_rectangle(runtime, values[0], values[1], values[2], values[3],
                      stroke_color, radius))
    return luaL_error(lua, "unable to record Lua canvas rectangle stroke");
  const float inset = std::min(stroke_width, 0.5F * std::min(values[2], values[3]));
  if (values[2] > inset * 2.0F && values[3] > inset * 2.0F &&
      !emit_rectangle(runtime, values[0] + inset, values[1] + inset,
                      values[2] - inset * 2.0F, values[3] - inset * 2.0F,
                      color, std::max(0.0F, radius - inset)))
    return luaL_error(lua, "unable to record Lua canvas rectangle");
  return 0;
}

void push_canvas(lua_State* lua) {
  lua_createtable(lua, 0, 5);
  lua_pushcfunction(lua, canvas_rect);
  lua_setfield(lua, -2, "rect");
  lua_pushcfunction(lua, canvas_circle);
  lua_setfield(lua, -2, "circle");
  lua_pushcfunction(lua, canvas_ellipse);
  lua_setfield(lua, -2, "ellipse");
  lua_pushcfunction(lua, canvas_line);
  lua_setfield(lua, -2, "line");
  lua_pushcfunction(lua, canvas_curve);
  lua_setfield(lua, -2, "curve");
}


bool initialize_runtime(OwnedRuntime* owned,
                        const lattice_canvas_lua_options_v1& options,
                        const char* path, std::string* error) {
  Runtime& runtime = owned->runtime;
  runtime.error = nullptr;
  runtime.memory_limit = options.max_memory_bytes == 0
                             ? kDefaultMemory : options.max_memory_bytes;
  runtime.instruction_limit = options.max_instructions_per_call == 0
                                  ? kDefaultInstructions
                                  : options.max_instructions_per_call;
  runtime.command_limit = options.max_commands_per_call == 0
                              ? kDefaultCommands : options.max_commands_per_call;
  runtime.lua = lua_newstate(limited_alloc, &runtime);
  if (runtime.lua == nullptr) {
    if (error != nullptr) *error = "unable to allocate a Lua state";
    return false;
  }
  *static_cast<Runtime**>(lua_getextraspace(runtime.lua)) = &runtime;
  open_safe_environment(runtime.lua);

  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    if (error != nullptr) *error = "unable to open Lua canvas view";
    return false;
  }
  const std::streampos source_size = file.tellg();
  if (source_size < 0 || static_cast<uintmax_t>(source_size) >
                             std::min({runtime.memory_limit, kMaximumMemory,
                                       kMaximumSource})) {
    if (error != nullptr) *error = "Lua canvas view exceeds the source limit";
    return false;
  }
  std::string source(static_cast<size_t>(source_size), '\0');
  file.seekg(0, std::ios::beg);
  if (!source.empty() && !file.read(source.data(), source.size())) {
    if (error != nullptr) *error = "unable to read Lua canvas view";
    return false;
  }
  if (luaL_loadbufferx(runtime.lua, source.data(), source.size(), path, "t") !=
      LUA_OK) {
    const char* message = lua_tostring(runtime.lua, -1);
    if (error != nullptr)
      *error = message == nullptr ? "unable to parse Lua canvas view" : message;
    return false;
  }
  runtime.instruction_count = 0;
  lua_sethook(runtime.lua, instruction_hook, LUA_MASKCOUNT, 1000);
  const int call_result = lua_pcall(runtime.lua, 0, 1, 0);
  lua_sethook(runtime.lua, nullptr, 0, 0);
  if (call_result != LUA_OK || runtime.instruction_count > runtime.instruction_limit) {
    const char* message = lua_tostring(runtime.lua, -1);
    if (error != nullptr)
      *error = runtime.error == nullptr
                   ? (message == nullptr ? "Lua canvas view initialization failed"
                                         : message)
                   : runtime.error;
    return false;
  }
  if (!lua_istable(runtime.lua, -1)) {
    if (error != nullptr) *error = "Lua canvas view must return a table";
    return false;
  }
  lua_getfield(runtime.lua, -1, "api_version");
  const bool correct_api = lua_isinteger(runtime.lua, -1) &&
      lua_tointeger(runtime.lua, -1) == 1;
  lua_pop(runtime.lua, 1);
  lua_getfield(runtime.lua, -1, "render");
  const bool has_render = lua_isfunction(runtime.lua, -1);
  lua_pop(runtime.lua, 1);
  lua_getfield(runtime.lua, -1, "bar_count");
  if (lua_isnil(runtime.lua, -1)) {
    runtime.requested_bar_count = 0;
  } else if (lua_isinteger(runtime.lua, -1) &&
             lua_tointeger(runtime.lua, -1) >= 0 &&
             lua_tointeger(runtime.lua, -1) <=
                 LATTICE_CANVAS_LUA_MAX_REQUESTED_BARS) {
    runtime.requested_bar_count =
        static_cast<uint32_t>(lua_tointeger(runtime.lua, -1));
  } else {
    lua_pop(runtime.lua, 2);
    if (error != nullptr)
      *error = "Lua view bar_count must be an integer from 0 to 1024";
    return false;
  }
  lua_pop(runtime.lua, 1);
  if (!correct_api || !has_render) {
    lua_pop(runtime.lua, 1);
    if (error != nullptr)
      *error = "Lua canvas view must define api_version 1 and render(ctx, canvas)";
    return false;
  }
  lua_getfield(runtime.lua, -1, "render");
  runtime.render_ref = luaL_ref(runtime.lua, LUA_REGISTRYINDEX);
  lua_pop(runtime.lua, 1);
  return true;
}

bool copy_commands(const lattice_render_command_list_v2* source,
                   lattice_render_command_list_v2* destination) {
  const size_t count = lattice_render_command_list_v2_count(source);
  for (size_t index = 0; index < count; ++index) {
    lattice_render_command_v2 command{};
    command.struct_size = sizeof(command);
    if (!lattice_render_command_list_v2_get(source, index, &command) ||
        !lattice_render_command_list_v2_emit(destination, &command))
      return false;
  }
  return true;
}

struct RenderStage {
  Runtime* runtime;
  lattice_render_command_list_v2* commands;
  ~RenderStage() {
    runtime->context = nullptr;
    runtime->staging = nullptr;
    lattice_render_command_list_v2_destroy(commands);
  }
};

}  // namespace

extern "C" uint32_t lattice_canvas_lua_abi_version(void) {
  return LATTICE_CANVAS_LUA_ABI_VERSION;
}

extern "C" lattice_canvas_lua_result_v1
lattice_canvas_lua_options_default_v1(lattice_canvas_lua_options_v1* options) {
  if (options == nullptr) return LATTICE_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  options->struct_size = sizeof(*options);
  options->max_memory_bytes = kDefaultMemory;
  options->max_instructions_per_call = kDefaultInstructions;
  options->max_commands_per_call = kDefaultCommands;
  return LATTICE_CANVAS_LUA_RESULT_OK;
}

extern "C" lattice_canvas_lua_view* lattice_canvas_lua_view_create_v1(
    const lattice_canvas_lua_options_v1* options) {
  if (!valid_options(options)) return nullptr;
  try {
    auto view = std::make_unique<lattice_canvas_lua_view>();
    view->options = *options;
    view->options.struct_size = sizeof(view->options);
    return view.release();
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}

extern "C" void lattice_canvas_lua_view_destroy(
    lattice_canvas_lua_view* view) {
  delete view;
}

extern "C" lattice_canvas_lua_result_v1
lattice_canvas_lua_view_get_bar_count_v1(
    const lattice_canvas_lua_view* view, uint32_t* bar_count) {
  if (view == nullptr || view->active == nullptr || bar_count == nullptr)
    return LATTICE_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  *bar_count = view->active->runtime.requested_bar_count;
  return LATTICE_CANVAS_LUA_RESULT_OK;
}

extern "C" lattice_canvas_lua_result_v1 lattice_canvas_lua_view_load_v1(
    lattice_canvas_lua_view* view, const char* script_path,
    char* error_buffer, size_t error_buffer_size) {
  if (view == nullptr || script_path == nullptr || script_path[0] == '\0')
    return LATTICE_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  try {
    auto candidate = std::make_unique<OwnedRuntime>();
    std::string error;
    if (!initialize_runtime(candidate.get(), view->options, script_path, &error)) {
      set_error(error_buffer, error_buffer_size, error.c_str());
    return error.find("memory") != std::string::npos ||
                   error.find("instruction limit") != std::string::npos ||
                   error.find("source limit") != std::string::npos
                 ? LATTICE_CANVAS_LUA_RESULT_LIMIT_EXCEEDED
                 : LATTICE_CANVAS_LUA_RESULT_SCRIPT_ERROR;
    }
    view->active = std::move(candidate);
    set_error(error_buffer, error_buffer_size, "");
    return LATTICE_CANVAS_LUA_RESULT_OK;
  } catch (const std::bad_alloc&) {
    set_error(error_buffer, error_buffer_size, "out of memory loading Lua view");
    return LATTICE_CANVAS_LUA_RESULT_OUT_OF_MEMORY;
  } catch (...) {
    set_error(error_buffer, error_buffer_size, "unexpected error loading Lua view");
    return LATTICE_CANVAS_LUA_RESULT_SCRIPT_ERROR;
  }
}

extern "C" lattice_canvas_lua_result_v1 lattice_canvas_lua_view_render_v1(
    lattice_canvas_lua_view* view,
    const lattice_canvas_lua_context_v1* context,
    lattice_render_command_list_v2* commands, char* error_buffer,
    size_t error_buffer_size) {
  if (view == nullptr || view->active == nullptr || commands == nullptr ||
      !lattice::canvas_lua::valid_context(context))
    return LATTICE_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  try {
    Runtime& runtime = view->active->runtime;
    runtime.error = nullptr;
    auto* staging = lattice_render_command_list_v2_create();
    if (staging == nullptr) return LATTICE_CANVAS_LUA_RESULT_OUT_OF_MEMORY;
    RenderStage stage{&runtime, staging};
    runtime.context = context;
    runtime.staging = staging;
    runtime.command_count = 0;
    runtime.instruction_count = 0;
    lua_rawgeti(runtime.lua, LUA_REGISTRYINDEX, runtime.render_ref);
    lattice::canvas_lua::push_context(runtime.lua, *context);
    push_canvas(runtime.lua);
    lua_sethook(runtime.lua, instruction_hook, LUA_MASKCOUNT, 1000);
    const int call_result = lua_pcall(runtime.lua, 2, 0, 0);
    lua_sethook(runtime.lua, nullptr, 0, 0);
    runtime.context = nullptr;
    runtime.staging = nullptr;
    if (call_result != LUA_OK ||
        runtime.instruction_count > runtime.instruction_limit) {
      const char* message = lua_tostring(runtime.lua, -1);
      set_error(error_buffer, error_buffer_size,
                runtime.error == nullptr
                    ? (message == nullptr ? "Lua canvas render failed" : message)
                    : runtime.error);
      lua_pop(runtime.lua, 1);
      const bool limit_exceeded = call_result == LUA_ERRMEM ||
          (runtime.error != nullptr
                                      ? std::string(runtime.error).find("limit") !=
                                            std::string::npos
                                      : false);
      return limit_exceeded
                 ? LATTICE_CANVAS_LUA_RESULT_LIMIT_EXCEEDED
                 : LATTICE_CANVAS_LUA_RESULT_SCRIPT_ERROR;
    }
    if (!copy_commands(staging, commands)) {
      set_error(error_buffer, error_buffer_size, "unable to append Lua draw commands");
      return LATTICE_CANVAS_LUA_RESULT_RENDER_ERROR;
    }
    set_error(error_buffer, error_buffer_size, "");
    return LATTICE_CANVAS_LUA_RESULT_OK;
  } catch (const std::bad_alloc&) {
    set_error(error_buffer, error_buffer_size, "out of memory rendering Lua view");
    return LATTICE_CANVAS_LUA_RESULT_OUT_OF_MEMORY;
  } catch (...) {
    set_error(error_buffer, error_buffer_size, "unexpected error rendering Lua view");
    return LATTICE_CANVAS_LUA_RESULT_SCRIPT_ERROR;
  }
}
