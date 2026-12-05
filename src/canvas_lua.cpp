#include <plainroot/canvas_lua/canvas.h>
#include <plainroot/core/filesystem.hpp>
#include <plainroot/render/commands.hpp>
#include "lua_context.hpp"
#include "path_lua.hpp"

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
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr size_t kDefaultMemory = 2U * 1024U * 1024U;
constexpr uint64_t kDefaultInstructions = 200'000;
constexpr uint32_t kDefaultCommands = 4096;
constexpr size_t kMaximumMemory = 64U * 1024U * 1024U;
constexpr size_t kMaximumSource = 1024U * 1024U;
constexpr uint64_t kMaximumInstructions = 10'000'000;
constexpr uint32_t kMaximumCommands = 65'536;
constexpr uint32_t kMaximumScopeDepth = PLAINROOT_RENDER_MAX_SCOPE_DEPTH_V2;

enum class ScopeKind : std::uint8_t { layer, transform };

struct TransformScope {
  ScopeKind kind = ScopeKind::layer;
  plainroot::render::AffineTransform previous_transform{};
};

struct Runtime {
  size_t memory_limit = kDefaultMemory;
  size_t memory_used = 0;
  uint64_t instruction_limit = kDefaultInstructions;
  uint64_t instruction_count = 0;
  uint32_t command_limit = kDefaultCommands;
  uint32_t command_count = 0;
  uint32_t scope_depth = 0;
  std::array<TransformScope, kMaximumScopeDepth> scope_stack{};
  plainroot::render::AffineTransform current_transform{};
  const char* error = nullptr;
  const plainroot_canvas_lua_context_v1* context = nullptr;
  plainroot_render_command_list_v2* staging = nullptr;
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

struct plainroot_canvas_lua_view {
  plainroot_canvas_lua_options_v1 options{};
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

bool compose_transform(const plainroot::render::AffineTransform& parent,
                       const plainroot::render::AffineTransform& local,
                       plainroot::render::AffineTransform* output) {
  if (output == nullptr) return false;
  const double a = static_cast<double>(parent.a) * local.a +
                   static_cast<double>(parent.c) * local.b;
  const double b = static_cast<double>(parent.b) * local.a +
                   static_cast<double>(parent.d) * local.b;
  const double c = static_cast<double>(parent.a) * local.c +
                   static_cast<double>(parent.c) * local.d;
  const double d = static_cast<double>(parent.b) * local.c +
                   static_cast<double>(parent.d) * local.d;
  const double tx = static_cast<double>(parent.a) * local.tx +
                    static_cast<double>(parent.c) * local.ty + parent.tx;
  const double ty = static_cast<double>(parent.b) * local.tx +
                    static_cast<double>(parent.d) * local.ty + parent.ty;
  const auto component_valid = [](double value, double maximum) {
    return std::isfinite(value) && std::abs(value) <= maximum;
  };
  if (!component_valid(a, PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) ||
      !component_valid(b, PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) ||
      !component_valid(c, PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) ||
      !component_valid(d, PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_COMPONENT_V2) ||
      !component_valid(tx, PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_TRANSLATION_V2) ||
      !component_valid(ty, PLAINROOT_RENDER_MAX_COMPOSED_TRANSFORM_TRANSLATION_V2))
    return false;
  *output = {static_cast<float>(a), static_cast<float>(b),
             static_cast<float>(c), static_cast<float>(d),
             static_cast<float>(tx), static_cast<float>(ty)};
  return true;
}

bool read_color(lua_State* lua, int index, float color[4]) {
  if (!lua_istable(lua, index)) return false;
  index = lua_absindex(lua, index);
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

struct Paint {
  bool gradient = false;
  uint32_t gradient_kind = 0;
  float color[4]{};
  float points[4]{};
  uint32_t stop_count = 0;
  double stops[20]{};
};

bool read_point(lua_State* lua, int index, float point[2]) {
  if (!lua_istable(lua, index)) return false;
  index = lua_absindex(lua, index);
  for (int component = 0; component < 2; ++component) {
    lua_rawgeti(lua, index, component + 1);
    if (!lua_isnumber(lua, -1)) {
      lua_pop(lua, 1);
      return false;
    }
    point[component] = static_cast<float>(lua_tonumber(lua, -1));
    lua_pop(lua, 1);
    if (!finite(point[component]) || point[component] < 0.0F ||
        point[component] > 1.0F)
      return false;
  }
  return true;
}

bool read_paint(lua_State* lua, int index, Paint* paint) {
  if (paint == nullptr || !lua_istable(lua, index)) return false;
  if (read_color(lua, index, paint->color)) return true;

  lua_getfield(lua, index, "type");
  const char* type = lua_tostring(lua, -1);
  if (type == nullptr ||
      (std::string_view(type) != "linear" && std::string_view(type) != "radial")) {
    lua_pop(lua, 1);
    return false;
  }
  paint->gradient = true;
  paint->gradient_kind = std::string_view(type) == "linear" ? 1U : 2U;
  lua_pop(lua, 1);

  lua_getfield(lua, index, "points");
  if (!lua_istable(lua, -1)) {
    lua_pop(lua, 1);
    return false;
  }
  const int points_index = lua_gettop(lua);
  for (int point = 0; point < 2; ++point) {
    lua_rawgeti(lua, points_index, point + 1);
    const bool valid = read_point(lua, -1, paint->points + point * 2);
    lua_pop(lua, 1);
    if (!valid) {
      lua_pop(lua, 1);
      return false;
    }
  }
  lua_pop(lua, 1);
  if (paint->gradient_kind == 1 && paint->points[0] == paint->points[2] &&
      paint->points[1] == paint->points[3])
    return false;
  if (paint->gradient_kind == 2 &&
      std::hypot(paint->points[2] - paint->points[0],
                 paint->points[3] - paint->points[1]) <= 0.0F)
    return false;

  lua_getfield(lua, index, "stops");
  if (!lua_istable(lua, -1)) {
    lua_pop(lua, 1);
    return false;
  }
  const int stops_index = lua_gettop(lua);
  const size_t stop_count = lua_rawlen(lua, stops_index);
  if (stop_count < 2 || stop_count > 4) {
    lua_pop(lua, 1);
    return false;
  }
  double previous = -1.0;
  for (size_t stop = 0; stop < stop_count; ++stop) {
    lua_rawgeti(lua, stops_index, static_cast<lua_Integer>(stop + 1));
    if (!lua_istable(lua, -1)) {
      lua_pop(lua, 2);
      return false;
    }
    const int stop_index = lua_gettop(lua);
    lua_rawgeti(lua, stop_index, 1);
    const bool has_offset = lua_isnumber(lua, -1);
    const double offset = has_offset ? lua_tonumber(lua, -1) : -1.0;
    lua_pop(lua, 1);
    lua_rawgeti(lua, stop_index, 2);
    float stop_color[4]{};
    const bool has_color = read_color(lua, -1, stop_color);
    lua_pop(lua, 1);
    lua_pop(lua, 1);
    if (!has_offset || !std::isfinite(offset) || offset < 0.0 || offset > 1.0 ||
        offset < previous || !has_color) {
      lua_pop(lua, 1);
      return false;
    }
    previous = offset;
    const size_t base = stop * 5;
    paint->stops[base] = offset;
    for (size_t component = 0; component < 4; ++component)
      paint->stops[base + component + 1] = stop_color[component];
  }
  lua_pop(lua, 1);
  paint->stop_count = static_cast<uint32_t>(stop_count);
  std::copy(paint->stops + 1, paint->stops + 5, paint->color);
  return true;
}

bool emit_rectangle(Runtime* runtime, float x, float y, float width,
                    float height, const Paint& paint, float radius,
                    bool ellipse = false) {
  const auto* context = runtime->context;
  if (++runtime->command_count > runtime->command_limit) {
    runtime->error = "Lua canvas command limit exceeded";
    return false;
  }
  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  if (paint.gradient) {
    command.base.type = static_cast<uint32_t>(
        ellipse ? PLAINROOT_RENDER_COMMAND_GRADIENT_ELLIPSE
                : PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE);
  } else {
    command.base.type = ellipse
        ? static_cast<uint32_t>(PLAINROOT_RENDER_COMMAND_ELLIPSE)
        : static_cast<uint32_t>(PLAINROOT_RENDER_COMMAND_RECTANGLE);
  }
  std::copy(paint.color, paint.color + 4, command.base.color);
  command.base.x = context->area.x + x;
  command.base.y = context->area.y + y;
  if (!finite(command.base.x) || !finite(command.base.y) ||
      !finite(command.base.x + width) || !finite(command.base.y + height))
    return false;
  command.base.width = width;
  command.base.height = height;
  command.base.corner_radius = radius;
  if (paint.gradient) {
    std::array<plainroot::render::GradientStop, 4> stops{};
    for (uint32_t stop = 0; stop < paint.stop_count; ++stop) {
      const size_t offset = static_cast<size_t>(stop) * 5;
      stops[stop].offset = paint.stops[offset];
      for (size_t component = 0; component < 4; ++component)
        stops[stop].color[component] =
            static_cast<float>(paint.stops[offset + component + 1]);
    }
    std::array<double, 20> packed_stops{};
    const plainroot::render::GradientPayload payload{
        .kind = static_cast<plainroot::render::GradientKind>(paint.gradient_kind),
        .points = {paint.points[0], paint.points[1], paint.points[2],
                   paint.points[3]},
        .stops = std::span<const plainroot::render::GradientStop>(
            stops.data(), paint.stop_count)};
    // make_gradient clears its output before copying the common fields. Keep
    // the input independent because command.base aliases command's storage.
    const plainroot_render_command_v1 common = command.base;
    if (!plainroot::render::make_gradient(
            common,
            ellipse ? plainroot::render::GradientShape::ellipse
                    : plainroot::render::GradientShape::rectangle,
            payload, &command, packed_stops))
      return false;
  }
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x;
  command.base.clip_y = context->area.y;
  command.base.clip_width = context->area.width;
  command.base.clip_height = context->area.height;
  return plainroot_render_command_list_v2_emit(runtime->staging, &command) != 0;
}

bool emit_rectangle(Runtime* runtime, float x, float y, float width,
                    float height, const float color[4], float radius) {
  Paint paint;
  std::copy(color, color + 4, paint.color);
  return emit_rectangle(runtime, x, y, width, height, paint, radius);
}

int canvas_circle(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 4 && count != 6)
    return luaL_error(lua, "canvas.circle expects x, y, radius, fill paint, and optional stroke paint and width");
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
  Paint fill;
  if (!read_paint(lua, 4, &fill))
    return luaL_error(lua, "canvas.circle fill must be an RGBA color or gradient paint");
  Paint stroke;
  float stroke_width = 0.0F;
  if (count == 6) {
    if (!read_paint(lua, 5, &stroke))
      return luaL_error(lua, "canvas.circle stroke must be an RGBA color or gradient paint");
    if (!lua_isnumber(lua, 6))
      return luaL_error(lua, "canvas.circle stroke width must be numeric");
    stroke_width = static_cast<float>(lua_tonumber(lua, 6));
    if (!finite(stroke_width) || stroke_width < 0.0F)
      return luaL_error(lua, "canvas.circle stroke width must be nonnegative and finite");
  }
  if (stroke_width > 0.0F &&
      !emit_rectangle(runtime, values[0] - values[2], values[1] - values[2],
                      values[2] * 2.0F, values[2] * 2.0F, stroke, 0.0F, true))
    return luaL_error(lua, "unable to record Lua canvas circle stroke");
  const float fill_radius = std::max(0.0F, values[2] - stroke_width);
  if (fill_radius == 0.0F) return 0;
  if (!emit_rectangle(runtime, values[0] - fill_radius, values[1] - fill_radius,
                      fill_radius * 2.0F, fill_radius * 2.0F, fill, 0.0F, true))
    return luaL_error(lua, "unable to record Lua canvas circle");
  return 0;
}

int canvas_ellipse(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int count = lua_gettop(lua);
  if (count != 5 && count != 7)
    return luaL_error(lua, "canvas.ellipse expects x, y, radius_x, radius_y, fill paint, and optional stroke paint and width");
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
  Paint fill;
  if (!read_paint(lua, 5, &fill))
    return luaL_error(lua, "canvas.ellipse fill must be an RGBA color or gradient paint");
  Paint stroke;
  float stroke_width = 0.0F;
  if (count == 7) {
    if (!read_paint(lua, 6, &stroke))
      return luaL_error(lua, "canvas.ellipse stroke must be an RGBA color or gradient paint");
    if (!lua_isnumber(lua, 7))
      return luaL_error(lua, "canvas.ellipse stroke width must be numeric");
    stroke_width = static_cast<float>(lua_tonumber(lua, 7));
    if (!finite(stroke_width) || stroke_width < 0.0F)
      return luaL_error(lua, "canvas.ellipse stroke width must be nonnegative and finite");
  }
  if (stroke_width > 0.0F &&
      !emit_rectangle(runtime, values[0] - values[2], values[1] - values[3],
                      values[2] * 2.0F, values[3] * 2.0F, stroke, 0.0F, true))
    return luaL_error(lua, "unable to record Lua canvas ellipse stroke");
  const float fill_radius_x = values[2] - stroke_width;
  const float fill_radius_y = values[3] - stroke_width;
  if (fill_radius_x > 0.0F && fill_radius_y > 0.0F &&
      !emit_rectangle(runtime, values[0] - fill_radius_x,
                      values[1] - fill_radius_y, fill_radius_x * 2.0F,
                      fill_radius_y * 2.0F, fill, 0.0F, true))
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

bool record_polyline(Runtime& runtime, float thickness,
                     std::span<const plainroot::render::PolylinePoint> points) {
  const auto& area = runtime.context->area;
  plainroot_render_command_v1 common{};
  common.struct_size = sizeof(common);
  common.x = area.x;
  common.y = area.y;
  common.width = area.width;
  common.height = area.height;
  common.has_clip = 1;
  common.clip_x = area.x;
  common.clip_y = area.y;
  common.clip_width = area.width;
  common.clip_height = area.height;
  std::ranges::copy(points.front().color, common.color);
  std::vector<double> packed_points;
  plainroot_render_command_v2 command{};
  return plainroot::render::make_polyline(
             common, thickness, points, &command, packed_points) &&
         plainroot_render_command_list_v2_emit(runtime.staging, &command);
}

constexpr size_t kMaximumPolylinePoints = 4096;

const char* record_colored_polyline(lua_State* lua, Runtime& runtime,
                                    size_t count, float thickness) {
  const auto& area = runtime.context->area;
  std::vector<plainroot::render::PolylinePoint> points;
  points.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    lua_rawgeti(lua, 1, static_cast<lua_Integer>(index + 1));
    if (!lua_istable(lua, -1) || lua_rawlen(lua, -1) != 6) {
      lua_pop(lua, 1);
      return "each polyline point must contain x, y, and RGBA";
    }
    plainroot::render::PolylinePoint point;
    for (int component = 0; component < 6; ++component) {
      lua_rawgeti(lua, -1, component + 1);
      int numeric = 0;
      const double value = lua_tonumberx(lua, -1, &numeric);
      lua_pop(lua, 1);
      if (!numeric || !std::isfinite(value) || value < 0.0 ||
          (component >= 2 && value > 1.0)) {
        lua_pop(lua, 1);
        return "polyline coordinates and colors are out of range";
      }
      if (component == 0)
        point.x = value;
      else if (component == 1)
        point.y = value;
      else
        point.color[component - 2] = static_cast<float>(value);
    }
    lua_pop(lua, 1);
    if (point.x > area.width || point.y > area.height)
      return "polyline coordinates must fit inside the render area";
    points.push_back(point);
  }
  return record_polyline(runtime, thickness, points) ? nullptr :
      "unable to record Lua canvas polyline";
}

int canvas_polyline(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != 2 || !lua_istable(lua, 1) || !lua_isnumber(lua, 2))
    return luaL_error(lua, "canvas.polyline expects colored points and thickness");
  const size_t count = lua_rawlen(lua, 1);
  const float thickness = static_cast<float>(lua_tonumber(lua, 2));
  if (count < 2 || count > kMaximumPolylinePoints)
    return luaL_error(lua, "canvas.polyline point count must be in [2, 4096]");
  if (!finite(thickness) || thickness <= 0.0F)
    return luaL_error(lua, "canvas.polyline thickness must be positive and finite");
  if (++runtime->command_count > runtime->command_limit) {
    runtime->error = "Lua canvas command limit exceeded";
    return luaL_error(lua, "%s", runtime->error);
  }
  const char* error = nullptr;
  try {
    error = record_colored_polyline(lua, *runtime, count, thickness);
  } catch (...) {
    error = "unable to allocate Lua canvas polyline";
  }
  if (error != nullptr) return luaL_error(lua, "%s", error);
  return 0;
}

double catmull_rom(double previous, double start, double end, double next,
                   double t) {
  const double t2 = t * t;
  const double t3 = t2 * t;
  return 0.5 * (2 * start + (-previous + end) * t +
                (2 * previous - 5 * start + 4 * end - next) * t2 +
                (-previous + 3 * start - 3 * end + next) * t3);
}

const char* record_smooth_polyline(Runtime& runtime,
                                  std::span<const std::array<double, 2>> controls,
                                  size_t subdivisions,
                                  float thickness, const std::array<float, 4>& color) {
  const auto& area = runtime.context->area;
  const size_t count = controls.size();
  std::vector<plainroot::render::PolylinePoint> points;
  points.reserve((count - 1) * subdivisions + 1);
  for (size_t index = 0; index + 1 < count; ++index) {
    const auto& previous = controls[index == 0 ? 0 : index - 1];
    const auto& start = controls[index];
    const auto& end = controls[index + 1];
    const auto& next = controls[std::min(index + 2, count - 1)];
    for (size_t step = 0; step < subdivisions; ++step) {
      const double t = static_cast<double>(step) / static_cast<double>(subdivisions);
      points.push_back({
          .x = std::clamp(catmull_rom(previous[0], start[0], end[0], next[0], t),
                          0.0, static_cast<double>(area.width)),
          .y = std::clamp(catmull_rom(previous[1], start[1], end[1], next[1], t),
                          0.0, static_cast<double>(area.height)),
          .color = color,
      });
    }
  }
  points.push_back({.x = controls.back()[0], .y = controls.back()[1], .color = color});
  return record_polyline(runtime, thickness, points) ? nullptr :
      "unable to record smooth Lua canvas polyline";
}

double read_stroke_value(lua_State* lua, lua_Integer index) {
  lua_rawgeti(lua, 1, index);
  int numeric = 0;
  const double value = lua_tonumberx(lua, -1, &numeric);
  lua_pop(lua, 1);
  return numeric ? value : std::numeric_limits<double>::quiet_NaN();
}

const char* record_smooth_stroke(lua_State* lua, Runtime& runtime,
                                size_t length, size_t count, size_t subdivisions,
                                float thickness, const std::array<float, 4>& color,
                                bool plot) {
  const auto& area = runtime.context->area;
  std::vector<std::array<double, 2>> controls;
  controls.reserve(count);
  const double baseline = plot ? lua_tonumber(lua, 6) : 0.0;
  const double amplitude = plot ? lua_tonumber(lua, 7) : 0.0;
  for (size_t index = 0; index < count; ++index) {
    std::array<double, 2> point{};
    if (plot) {
      const double progress = static_cast<double>(index) / static_cast<double>(count - 1);
      const auto sample_index = static_cast<lua_Integer>(progress * static_cast<double>(length - 1)) + 1;
      const double sample = read_stroke_value(lua, sample_index);
      if (!std::isfinite(sample))
        return "canvas.smooth_plot samples must be finite numbers";
      point = {progress * area.width, baseline - std::clamp(sample, -1.0, 1.0) * amplitude};
    } else {
      point = {read_stroke_value(lua, static_cast<lua_Integer>(2 * index + 1)),
               read_stroke_value(lua, static_cast<lua_Integer>(2 * index + 2))};
      if (!std::isfinite(point[0]) || !std::isfinite(point[1]) ||
          point[0] < 0 || point[0] > area.width || point[1] < 0 || point[1] > area.height)
        return "canvas.smooth_polyline control points must be finite and inside the render area";
    }
    controls.push_back(point);
  }
  return record_smooth_polyline(runtime, controls, subdivisions, thickness, color);
}

int canvas_smooth_stroke(lua_State* lua, bool plot) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != (plot ? 7 : 4) || !lua_istable(lua, 1) ||
      !lua_isnumber(lua, 2) || !lua_isinteger(lua, 4) ||
      (plot && (!lua_isinteger(lua, 5) || !lua_isnumber(lua, 6) || !lua_isnumber(lua, 7))))
    return luaL_error(lua, "%s", plot
        ? "canvas.smooth_plot expects samples, thickness, color, subdivisions, count, baseline, and amplitude"
        : "canvas.smooth_polyline expects flat coordinates, thickness, color, and subdivisions");
  const size_t length = lua_rawlen(lua, 1);
  if (plot ? (length < 2 || length > kMaximumPolylinePoints)
           : (length < 4 || length % 2 != 0 || length / 2 > kMaximumPolylinePoints))
    return luaL_error(lua, "invalid smooth stroke array length");
  const auto count = plot ? lua_tointeger(lua, 5) : static_cast<lua_Integer>(length / 2);
  const auto subdivisions = lua_tointeger(lua, 4);
  if (count < 2 || count > static_cast<lua_Integer>(kMaximumPolylinePoints) ||
      subdivisions < 1 || subdivisions >= static_cast<lua_Integer>(kMaximumPolylinePoints) ||
      (count - 1) * subdivisions + 1 > static_cast<lua_Integer>(kMaximumPolylinePoints))
    return luaL_error(lua, "smooth strokes require 2 to 4096 points after subdivision");
  if (plot) {
    const double baseline = lua_tonumber(lua, 6);
    const double amplitude = lua_tonumber(lua, 7);
    if (!std::isfinite(baseline) || !std::isfinite(amplitude) || amplitude < 0.0 ||
        baseline - amplitude < 0.0 || baseline + amplitude > runtime->context->area.height)
      return luaL_error(lua, "canvas.smooth_plot must fit its baseline and amplitude inside the render area");
  }
  const float thickness = static_cast<float>(lua_tonumber(lua, 2));
  if (!finite(thickness) || thickness <= 0.0F)
    return luaL_error(lua, "canvas.smooth_polyline thickness must be positive and finite");
  std::array<float, 4> color{};
  if (!read_color(lua, 3, color.data()))
    return luaL_error(lua, "canvas.smooth_polyline color must be an RGBA array in [0, 1]");
  if (++runtime->command_count > runtime->command_limit) {
    runtime->error = "Lua canvas command limit exceeded";
    return luaL_error(lua, "%s", runtime->error);
  }
  const char* error = nullptr;
  try {
    error = record_smooth_stroke(lua, *runtime, length, static_cast<size_t>(count),
                                 static_cast<size_t>(subdivisions), thickness, color, plot);
  } catch (...) {
    error = "unable to allocate smooth Lua canvas polyline";
  }
  if (error != nullptr) return luaL_error(lua, "%s", error);
  return 0;
}

int canvas_smooth_polyline(lua_State* lua) {
  return canvas_smooth_stroke(lua, false);
}

int canvas_smooth_plot(lua_State* lua) {
  return canvas_smooth_stroke(lua, true);
}

bool emit_extended_command(Runtime* runtime,
                           const plainroot_render_command_v2& command) {
  if (++runtime->command_count > runtime->command_limit) {
    runtime->error = "Lua canvas command limit exceeded";
    return false;
  }
  if (!plainroot_render_command_list_v2_emit(runtime->staging, &command)) {
    runtime->error = "unable to record Lua canvas render command";
    return false;
  }
  return true;
}

template <typename Resource>
const Resource* find_named_resource(const Resource* resources, uint32_t count,
                                    std::string_view name) {
  for (uint32_t index = 0; index < count; ++index) {
    const auto& resource = resources[index];
    if (resource.name_length == name.size() &&
        std::string_view(resource.name, resource.name_length) == name)
      return &resource;
  }
  return nullptr;
}

bool read_resource_name(lua_State* lua, int index, std::string_view* name) {
  if (name == nullptr || lua_type(lua, index) != LUA_TSTRING) return false;
  size_t length = 0;
  const char* value = lua_tolstring(lua, index, &length);
  if (value == nullptr || length == 0 ||
      length > PLAINROOT_CANVAS_LUA_MAX_RESOURCE_NAME_LENGTH)
    return false;
  *name = std::string_view(value, length);
  return true;
}

bool read_uv_rectangle(lua_State* lua, int first, float uv[4]) {
  for (int index = 0; index < 4; ++index) {
    if (!lua_isnumber(lua, first + index)) return false;
    uv[index] = static_cast<float>(lua_tonumber(lua, first + index));
    if (!finite(uv[index]) || uv[index] < 0.0F || uv[index] > 1.0F)
      return false;
  }
  return uv[2] > uv[0] && uv[3] > uv[1];
}

int canvas_text(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* context = runtime->context;
  if (context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != 4)
    return luaL_error(lua,
                      "canvas.text expects layout name, x, baseline y, and color");
  std::string_view name;
  if (!read_resource_name(lua, 1, &name))
    return luaL_error(lua, "canvas.text layout name is invalid");
  if (context->struct_size <
      PLAINROOT_CANVAS_LUA_CONTEXT_V1_TEXT_LAYOUTS_SIZE)
    return luaL_error(lua, "canvas.text has no host layout resources");
  const auto* layout = find_named_resource(context->text_layouts,
                                           context->text_layout_count, name);
  if (layout == nullptr || layout->layout == nullptr)
    return luaL_error(lua, "canvas.text references an unknown layout");
  float position[2]{};
  for (int index = 0; index < 2; ++index) {
    if (!lua_isnumber(lua, index + 2))
      return luaL_error(lua, "canvas.text position must be numeric");
    position[index] = static_cast<float>(lua_tonumber(lua, index + 2));
    if (!finite(position[index]))
      return luaL_error(lua, "canvas.text position must be finite");
  }
  float color[4]{};
  if (!read_color(lua, 4, color))
    return luaL_error(lua, "canvas.text color must be an RGBA array in [0, 1]");

  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT;
  command.base.x = context->area.x + position[0];
  command.base.y = context->area.y + position[1];
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x;
  command.base.clip_y = context->area.y;
  command.base.clip_width = context->area.width;
  command.base.clip_height = context->area.height;
  std::copy(color, color + 4, command.base.color);
  command.layout = const_cast<plainroot_render_text_layout*>(layout->layout);
  if (!finite(command.base.x) || !finite(command.base.y) ||
      !emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error == nullptr
                                     ? "canvas.text exceeds render limits"
                                     : runtime->error);
  return 0;
}

int canvas_image(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* context = runtime->context;
  if (context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  const int argument_count = lua_gettop(lua);
  if (argument_count != 5 && argument_count != 6 && argument_count != 9 &&
      argument_count != 10)
    return luaL_error(lua, "canvas.image expects name, x, y, width, height, "
                           "and optional tint and UV bounds");
  std::string_view name;
  if (!read_resource_name(lua, 1, &name))
    return luaL_error(lua, "canvas.image resource name is invalid");
  if (context->struct_size < PLAINROOT_CANVAS_LUA_CONTEXT_V1_IMAGES_SIZE)
    return luaL_error(lua, "canvas.image has no host image resources");
  const auto* image = find_named_resource(context->images,
                                          context->image_count, name);
  if (image == nullptr || image->image_id == 0)
    return luaL_error(lua, "canvas.image references an unknown image");

  float geometry[4]{};
  for (int index = 0; index < 4; ++index) {
    if (!lua_isnumber(lua, index + 2))
      return luaL_error(lua, "canvas.image geometry must be numeric");
    geometry[index] = static_cast<float>(lua_tonumber(lua, index + 2));
    if (!finite(geometry[index]))
      return luaL_error(lua, "canvas.image geometry must be finite");
  }
  if (geometry[2] <= 0.0F || geometry[3] <= 0.0F ||
      !finite(geometry[0] + geometry[2]) ||
      !finite(geometry[1] + geometry[3]))
    return luaL_error(lua, "canvas.image size must be positive and finite");

  float tint[4]{1.0F, 1.0F, 1.0F, 1.0F};
  float uv[4]{0.0F, 0.0F, 1.0F, 1.0F};
  if ((argument_count == 6 || argument_count == 10) &&
      !read_color(lua, 6, tint))
    return luaL_error(lua, "canvas.image tint must be an RGBA array in [0, 1]");
  if ((argument_count == 9 && !read_uv_rectangle(lua, 6, uv)) ||
      (argument_count == 10 && !read_uv_rectangle(lua, 7, uv)))
    return luaL_error(lua, "canvas.image UV bounds must be an increasing "
                           "normalized rectangle");

  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = PLAINROOT_RENDER_COMMAND_IMAGE;
  command.base.x = context->area.x + geometry[0];
  command.base.y = context->area.y + geometry[1];
  command.base.width = geometry[2];
  command.base.height = geometry[3];
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x;
  command.base.clip_y = context->area.y;
  command.base.clip_width = context->area.width;
  command.base.clip_height = context->area.height;
  std::copy(tint, tint + 4, command.base.color);
  command.image_id = image->image_id;
  std::copy(uv, uv + 4, command.uv);
  if (!finite(command.base.x) || !finite(command.base.y) ||
      !finite(command.base.x + command.base.width) ||
      !finite(command.base.y + command.base.height) ||
      !emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error == nullptr
                                     ? "canvas.image exceeds render limits"
                                     : runtime->error);
  return 0;
}

int canvas_arc(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* context = runtime->context;
  if (context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != 7)
    return luaL_error(lua, "canvas.arc expects center x, center y, radius, "
                           "start turn, sweep turn, color, and thickness");
  float values[5]{};
  for (int index = 0; index < 5; ++index) {
    if (!lua_isnumber(lua, index + 1))
      return luaL_error(lua, "canvas.arc geometry must be numeric");
    values[index] = static_cast<float>(lua_tonumber(lua, index + 1));
    if (!finite(values[index]))
      return luaL_error(lua, "canvas.arc geometry must be finite");
  }
  float color[4]{};
  if (!read_color(lua, 6, color))
    return luaL_error(lua, "canvas.arc color must be an RGBA array in [0, 1]");
  if (!lua_isnumber(lua, 7))
    return luaL_error(lua, "canvas.arc thickness must be numeric");
  const float thickness = static_cast<float>(lua_tonumber(lua, 7));
  if (values[2] <= 0.0F || values[3] < 0.0F || values[3] >= 1.0F ||
      values[4] < 0.0F || values[4] > 1.0F || !finite(thickness) ||
      thickness <= 0.0F || thickness > values[2])
    return luaL_error(
        lua, "canvas.arc radius, turns, or thickness are out of range");

  plainroot_render_command_v1 common{};
  common.struct_size = sizeof(common);
  common.type = PLAINROOT_RENDER_COMMAND_ARC;
  common.x = context->area.x + values[0] - values[2];
  common.y = context->area.y + values[1] - values[2];
  common.width = values[2] * 2.0F;
  common.height = values[2] * 2.0F;
  common.corner_radius = thickness;
  common.has_clip = 1;
  common.clip_x = context->area.x;
  common.clip_y = context->area.y;
  common.clip_width = context->area.width;
  common.clip_height = context->area.height;
  std::copy(color, color + 4, common.color);
  const auto command =
      plainroot::render::make_arc(common, {.start_turn = values[3],
                                           .sweep_turn = values[4],
                                           .stroke_width = thickness});
  if (!plainroot_render_command_v2_validate(&command))
    return luaL_error(lua, "canvas.arc geometry exceeds render limits");
  if (!emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error);
  return 0;
}

int canvas_polygon(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* context = runtime->context;
  if (context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != 2 || !lua_istable(lua, 1))
    return luaL_error(lua, "canvas.polygon expects points and a fill color");
  const int points_index = lua_absindex(lua, 1);
  const size_t point_count = lua_rawlen(lua, points_index);
  if (point_count < 3 || point_count > 64)
    return luaL_error(lua, "canvas.polygon point count must be in [3, 64]");
  float color[4]{};
  if (!read_color(lua, 2, color))
    return luaL_error(lua,
                      "canvas.polygon fill must be an RGBA array in [0, 1]");

  std::array<double, 128> points{};
  for (size_t index = 0; index < point_count; ++index) {
    lua_rawgeti(lua, points_index, static_cast<lua_Integer>(index + 1));
    if (!lua_istable(lua, -1) || lua_rawlen(lua, -1) != 2) {
      lua_pop(lua, 1);
      return luaL_error(lua, "each polygon point must contain x and y");
    }
    const int point_index = lua_absindex(lua, -1);
    float coordinates[2]{};
    for (int axis = 0; axis < 2; ++axis) {
      lua_rawgeti(lua, point_index, axis + 1);
      if (!lua_isnumber(lua, -1)) {
        lua_pop(lua, 2);
        return luaL_error(lua, "polygon coordinates must be numeric");
      }
      coordinates[axis] = static_cast<float>(lua_tonumber(lua, -1));
      lua_pop(lua, 1);
      const float extent =
          axis == 0 ? context->area.width : context->area.height;
      if (!finite(coordinates[axis]) || coordinates[axis] < 0.0F ||
          coordinates[axis] > extent) {
        lua_pop(lua, 1);
        return luaL_error(
            lua, "polygon coordinates must fit inside the render area");
      }
    }
    points[index * 2] = context->area.x + coordinates[0];
    points[index * 2 + 1] = context->area.y + coordinates[1];
    lua_pop(lua, 1);
  }

  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON;
  command.base.x = context->area.x;
  command.base.y = context->area.y;
  command.base.width = context->area.width;
  command.base.height = context->area.height;
  std::copy(color, color + 4, command.base.color);
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x;
  command.base.clip_y = context->area.y;
  command.base.clip_width = context->area.width;
  command.base.clip_height = context->area.height;
  command.base.bar_count = static_cast<uint32_t>(point_count);
  command.base.spectrum = points.data();
  command.base.spectrum_count = static_cast<uint32_t>(point_count * 2);
  if (!plainroot_render_command_v2_validate(&command))
    return luaL_error(
        lua, "canvas.polygon points must form a non-degenerate convex polygon");
  if (!emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error);
  return 0;
}

int canvas_path(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  char error_message[256]{};
  {
    std::vector<plainroot::canvas_lua::LuaPathCommand> commands;
    std::string error;
    if (!plainroot::canvas_lua::parse_lua_path(
            lua, runtime->context->area, &commands, &error)) {
      std::snprintf(error_message, sizeof(error_message), "%s",
          error.empty() ? "canvas.path contains invalid geometry"
                        : error.c_str());
    } else if (runtime->command_count > runtime->command_limit ||
               commands.size() >
                   runtime->command_limit - runtime->command_count) {
      runtime->error = "Lua canvas command limit exceeded";
      std::snprintf(error_message, sizeof(error_message), "%s",
                    runtime->error);
    } else {
      for (const auto& command : commands) {
        if (!emit_extended_command(runtime, command.command)) {
          std::snprintf(error_message, sizeof(error_message), "%s",
                        runtime->error);
          break;
        }
      }
    }
  }
  if (error_message[0] != '\0')
    return luaL_error(lua, "%s", error_message);
  return 0;
}

bool read_layer_clip(lua_State* lua, int index,
                     const plainroot_canvas_lua_area_v1& area, float clip[4]) {
  if (!lua_istable(lua, index))
    return false;
  index = lua_absindex(lua, index);
  const char* fields[] = {"x", "y", "width", "height"};
  for (int field = 0; field < 4; ++field) {
    lua_getfield(lua, index, fields[field]);
    const bool numeric = lua_isnumber(lua, -1);
    clip[field] = numeric ? static_cast<float>(lua_tonumber(lua, -1)) : 0.0F;
    lua_pop(lua, 1);
    if (!numeric || !finite(clip[field]))
      return false;
  }
  return clip[0] >= 0.0F && clip[1] >= 0.0F && clip[2] > 0.0F &&
         clip[3] > 0.0F && clip[0] + clip[2] <= area.width &&
         clip[1] + clip[3] <= area.height;
}

int emit_transform_push(lua_State* lua,
                        const plainroot::render::AffineTransform& local,
                        const char* function_name) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (runtime->scope_depth >= kMaximumScopeDepth)
    return luaL_error(lua, "canvas scope nesting limit exceeded");
  const auto within = [](float value, float maximum) {
    return finite(value) && std::abs(value) <= maximum;
  };
  if (!within(local.a, PLAINROOT_RENDER_MAX_TRANSFORM_COMPONENT_V2) ||
      !within(local.b, PLAINROOT_RENDER_MAX_TRANSFORM_COMPONENT_V2) ||
      !within(local.c, PLAINROOT_RENDER_MAX_TRANSFORM_COMPONENT_V2) ||
      !within(local.d, PLAINROOT_RENDER_MAX_TRANSFORM_COMPONENT_V2) ||
      !within(local.tx, PLAINROOT_RENDER_MAX_TRANSFORM_TRANSLATION_V2) ||
      !within(local.ty, PLAINROOT_RENDER_MAX_TRANSFORM_TRANSLATION_V2))
    return luaL_error(lua, "%s values exceed the finite transform limits",
                      function_name);
  plainroot::render::AffineTransform composed{};
  if (!compose_transform(runtime->current_transform, local, &composed))
    return luaL_error(lua, "%s composition exceeds the transform limits",
                      function_name);

  plainroot_render_command_v1 common{};
  common.struct_size = sizeof(common);
  const auto command = plainroot::render::make_push_transform(common, local);
  if (!emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error);
  runtime->scope_stack[runtime->scope_depth++] = {
      ScopeKind::transform, runtime->current_transform};
  runtime->current_transform = composed;
  return 0;
}

int canvas_push_transform(lua_State* lua) {
  if (lua_gettop(lua) != 6)
    return luaL_error(lua,
                      "canvas.push_transform expects a, b, c, d, tx, and ty");
  for (int index = 1; index <= 6; ++index)
    if (!lua_isnumber(lua, index))
      return luaL_error(lua,
                        "canvas.push_transform expects six numeric values");
  return emit_transform_push(
      lua, {static_cast<float>(lua_tonumber(lua, 1)),
            static_cast<float>(lua_tonumber(lua, 2)),
            static_cast<float>(lua_tonumber(lua, 3)),
            static_cast<float>(lua_tonumber(lua, 4)),
            static_cast<float>(lua_tonumber(lua, 5)),
            static_cast<float>(lua_tonumber(lua, 6))},
      "canvas.push_transform");
}

int canvas_push_translation(lua_State* lua) {
  if (lua_gettop(lua) != 2 || !lua_isnumber(lua, 1) ||
      !lua_isnumber(lua, 2))
    return luaL_error(lua, "canvas.push_translation expects x and y");
  return emit_transform_push(
      lua, {1.0F, 0.0F, 0.0F, 1.0F,
            static_cast<float>(lua_tonumber(lua, 1)),
            static_cast<float>(lua_tonumber(lua, 2))},
      "canvas.push_translation");
}

int canvas_push_scale(lua_State* lua) {
  if (lua_gettop(lua) != 2 || !lua_isnumber(lua, 1) ||
      !lua_isnumber(lua, 2))
    return luaL_error(lua, "canvas.push_scale expects x and y scale factors");
  return emit_transform_push(
      lua, {static_cast<float>(lua_tonumber(lua, 1)), 0.0F, 0.0F,
            static_cast<float>(lua_tonumber(lua, 2)), 0.0F, 0.0F},
      "canvas.push_scale");
}

int canvas_push_rotation(lua_State* lua) {
  if (lua_gettop(lua) != 1 || !lua_isnumber(lua, 1))
    return luaL_error(lua, "canvas.push_rotation expects a radians angle");
  const double angle = lua_tonumber(lua, 1);
  if (!std::isfinite(angle))
    return luaL_error(lua, "canvas.push_rotation angle must be finite");
  const float cosine = static_cast<float>(std::cos(angle));
  const float sine = static_cast<float>(std::sin(angle));
  return emit_transform_push(lua, {cosine, sine, -sine, cosine, 0.0F, 0.0F},
                             "canvas.push_rotation");
}

int canvas_pop_transform(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != 0)
    return luaL_error(lua, "canvas.pop_transform takes no arguments");
  if (runtime->scope_depth == 0 ||
      runtime->scope_stack[runtime->scope_depth - 1].kind !=
          ScopeKind::transform)
    return luaL_error(lua,
                      "canvas.pop_transform has no matching top transform scope");
  plainroot_render_command_v1 common{};
  common.struct_size = sizeof(common);
  const auto command = plainroot::render::make_pop_transform(common);
  if (!emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error);
  runtime->current_transform =
      runtime->scope_stack[--runtime->scope_depth].previous_transform;
  return 0;
}

int canvas_push_layer(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* context = runtime->context;
  const int count = lua_gettop(lua);
  if (context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if ((count != 3 && count != 4) || !lua_isnumber(lua, 1) ||
      !lua_isnumber(lua, 2) || !lua_isnumber(lua, 3))
    return luaL_error(
        lua, "canvas.push_layer expects x, y, opacity, and optional clip");
  const float x = static_cast<float>(lua_tonumber(lua, 1));
  const float y = static_cast<float>(lua_tonumber(lua, 2));
  const float opacity = static_cast<float>(lua_tonumber(lua, 3));
  if (!finite(x) || !finite(y) || !finite(opacity) || opacity < 0.0F ||
      opacity > 1.0F)
    return luaL_error(
        lua,
        "canvas.push_layer translation must be finite and opacity in [0, 1]");
  if (runtime->scope_depth >= kMaximumScopeDepth)
    return luaL_error(lua, "canvas scope nesting limit exceeded");

  float clip[4] = {0.0F, 0.0F, context->area.width, context->area.height};
  if (count == 4 && !read_layer_clip(lua, 4, context->area, clip))
    return luaL_error(lua,
                      "canvas.push_layer clip must fit inside the render area");

  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = PLAINROOT_RENDER_COMMAND_PUSH_LAYER;
  command.base.x = x;
  command.base.y = y;
  command.base.color[3] = opacity;
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x + clip[0];
  command.base.clip_y = context->area.y + clip[1];
  command.base.clip_width = clip[2];
  command.base.clip_height = clip[3];
  if (!plainroot_render_command_v2_validate(&command))
    return luaL_error(lua, "canvas.push_layer values exceed render limits");
  if (!emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error);
  runtime->scope_stack[runtime->scope_depth++] = {
      ScopeKind::layer, runtime->current_transform};
  return 0;
}

int canvas_pop_layer(lua_State* lua) {
  auto* runtime = *static_cast<Runtime**>(lua_getextraspace(lua));
  if (runtime->context == nullptr || runtime->staging == nullptr)
    return luaL_error(lua, "canvas used outside a render call");
  if (lua_gettop(lua) != 0)
    return luaL_error(lua, "canvas.pop_layer takes no arguments");
  if (runtime->scope_depth == 0 ||
      runtime->scope_stack[runtime->scope_depth - 1].kind != ScopeKind::layer)
    return luaL_error(lua,
                      "canvas.pop_layer has no matching top layer scope");
  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = PLAINROOT_RENDER_COMMAND_POP_LAYER;
  if (!emit_extended_command(runtime, command))
    return luaL_error(lua, "%s", runtime->error);
  --runtime->scope_depth;
  return 0;
}

bool valid_options(const plainroot_canvas_lua_options_v1* options) {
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
    return luaL_error(lua, "canvas.rect expects x, y, width, height, fill paint, and optional radius, stroke paint, and stroke width");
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
  Paint fill;
  if (!read_paint(lua, 5, &fill))
    return luaL_error(lua, "canvas.rect fill must be an RGBA color or gradient paint");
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
  Paint stroke;
  float stroke_width = 0.0F;
  if (stroke_color_index != 0) {
    if (!read_paint(lua, stroke_color_index, &stroke))
      return luaL_error(lua, "canvas.rect stroke must be an RGBA color or gradient paint");
    if (!lua_isnumber(lua, stroke_width_index))
      return luaL_error(lua, "canvas.rect stroke width must be numeric");
    stroke_width = static_cast<float>(lua_tonumber(lua, stroke_width_index));
    if (!finite(stroke_width) || stroke_width < 0.0F)
      return luaL_error(lua, "canvas.rect stroke width must be nonnegative and finite");
  }
  if (stroke_width > 0.0F &&
      !emit_rectangle(runtime, values[0], values[1], values[2], values[3],
                      stroke, radius))
    return luaL_error(lua, runtime->error == nullptr
                               ? "unable to record Lua canvas rectangle stroke"
                               : runtime->error);
  const float inset = std::min(stroke_width, 0.5F * std::min(values[2], values[3]));
  if (values[2] > inset * 2.0F && values[3] > inset * 2.0F &&
      !emit_rectangle(runtime, values[0] + inset, values[1] + inset,
                      values[2] - inset * 2.0F, values[3] - inset * 2.0F,
                      fill, std::max(0.0F, radius - inset)))
    return luaL_error(lua, runtime->error == nullptr
                               ? "unable to record Lua canvas rectangle fill"
                               : runtime->error);
  return 0;
}

void push_canvas(lua_State* lua) {
  lua_createtable(lua, 0, 19);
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
  lua_pushcfunction(lua, canvas_polyline);
  lua_setfield(lua, -2, "polyline");
  lua_pushcfunction(lua, canvas_smooth_polyline);
  lua_setfield(lua, -2, "smooth_polyline");
  lua_pushcfunction(lua, canvas_smooth_plot);
  lua_setfield(lua, -2, "smooth_plot");
  lua_pushcfunction(lua, canvas_arc);
  lua_setfield(lua, -2, "arc");
  lua_pushcfunction(lua, canvas_polygon);
  lua_setfield(lua, -2, "polygon");
  lua_pushcfunction(lua, canvas_path);
  lua_setfield(lua, -2, "path");
  lua_pushcfunction(lua, canvas_text);
  lua_setfield(lua, -2, "text");
  lua_pushcfunction(lua, canvas_image);
  lua_setfield(lua, -2, "image");
  lua_pushcfunction(lua, canvas_push_layer);
  lua_setfield(lua, -2, "push_layer");
  lua_pushcfunction(lua, canvas_pop_layer);
  lua_setfield(lua, -2, "pop_layer");
  lua_pushcfunction(lua, canvas_push_transform);
  lua_setfield(lua, -2, "push_transform");
  lua_pushcfunction(lua, canvas_push_translation);
  lua_setfield(lua, -2, "push_translation");
  lua_pushcfunction(lua, canvas_push_scale);
  lua_setfield(lua, -2, "push_scale");
  lua_pushcfunction(lua, canvas_push_rotation);
  lua_setfield(lua, -2, "push_rotation");
  lua_pushcfunction(lua, canvas_pop_transform);
  lua_setfield(lua, -2, "pop_transform");
}


struct ScriptSource {
  const char* bytes;
  size_t length;
  const char* path;
};

int load_script(lua_State* lua) {
  auto& runtime = **static_cast<Runtime**>(lua_getextraspace(lua));
  const auto* source = static_cast<const ScriptSource*>(lua_touserdata(lua, 1));
  open_safe_environment(lua);
  if (luaL_loadbufferx(lua, source->bytes, source->length, source->path, "t") != LUA_OK)
    return lua_error(lua);
  lua_call(lua, 0, 1);
  if (!lua_istable(lua, -1)) return luaL_error(lua, "Lua canvas view must return a table");
  lua_getfield(lua, -1, "api_version");
  const bool correct_api = lua_isinteger(lua, -1) &&
      lua_tointeger(lua, -1) == 1;
  lua_pop(lua, 1);
  lua_getfield(lua, -1, "render");
  const bool has_render = lua_isfunction(lua, -1);
  lua_pop(lua, 1);
  lua_getfield(lua, -1, "bar_count");
  if (lua_isnil(lua, -1)) {
    runtime.requested_bar_count = 0;
  } else if (lua_isinteger(lua, -1) &&
             lua_tointeger(lua, -1) >= 0 &&
             lua_tointeger(lua, -1) <=
                 PLAINROOT_CANVAS_LUA_MAX_REQUESTED_BARS) {
    runtime.requested_bar_count =
        static_cast<uint32_t>(lua_tointeger(lua, -1));
  } else {
    return luaL_error(lua, "Lua view bar_count must be an integer from 0 to 1024");
  }
  lua_pop(lua, 1);
  if (!correct_api || !has_render) {
    return luaL_error(lua, "Lua canvas view must define api_version 1 and render(ctx, canvas)");
  }
  lua_getfield(lua, -1, "render");
  runtime.render_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
  lua_pop(lua, 1);
  return 0;
}

int render_script(lua_State* lua) {
  auto& runtime = **static_cast<Runtime**>(lua_getextraspace(lua));
  lua_rawgeti(lua, LUA_REGISTRYINDEX, runtime.render_ref);
  plainroot::canvas_lua::push_context(lua, *runtime.context);
  push_canvas(lua);
  lua_call(lua, 2, 0);
  return 0;
}

bool initialize_runtime(OwnedRuntime* owned,
                        const plainroot_canvas_lua_options_v1& options,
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
#if LUA_VERSION_NUM >= 505
  runtime.lua = lua_newstate(limited_alloc, &runtime, luaL_makeseed(nullptr));
#else
  runtime.lua = lua_newstate(limited_alloc, &runtime);
#endif
  if (runtime.lua == nullptr) {
    if (error != nullptr) *error = "unable to allocate a Lua state";
    return false;
  }
  *static_cast<Runtime**>(lua_getextraspace(runtime.lua)) = &runtime;

  const size_t maximum_source = std::min(
      {runtime.memory_limit, kMaximumMemory, kMaximumSource});
  plainroot::core::filesystem::Buffer source_buffer;
  const auto read_result = plainroot::core::filesystem::read_bytes(
      path, source_buffer, {maximum_source});
  if (read_result == PLAINROOT_CORE_FS_TOO_LARGE) {
    if (error != nullptr) *error = "Lua canvas view exceeds the source limit";
    return false;
  }
  if (read_result != PLAINROOT_CORE_FS_OK) {
    if (error != nullptr) *error = "unable to open Lua canvas view";
    return false;
  }
  const auto bytes = source_buffer.text();
  ScriptSource source{bytes.data(), bytes.size(), path};
  runtime.instruction_count = 0;
  lua_pushcfunction(runtime.lua, load_script);
  lua_pushlightuserdata(runtime.lua, &source);
  lua_sethook(runtime.lua, instruction_hook, LUA_MASKCOUNT, 1000);
  const int call_result = lua_pcall(runtime.lua, 1, 0, 0);
  lua_sethook(runtime.lua, nullptr, 0, 0);
  if (call_result != LUA_OK || runtime.instruction_count > runtime.instruction_limit) {
    const char* message = call_result != LUA_OK && lua_type(runtime.lua, -1) == LUA_TSTRING
                              ? lua_tostring(runtime.lua, -1) : nullptr;
    if (error != nullptr)
      *error = runtime.error == nullptr
                   ? (message == nullptr ? "Lua canvas view initialization failed"
                                         : message)
                   : runtime.error;
    return false;
  }
  return true;
}

bool copy_commands(const plainroot_render_command_list_v2* source,
                   plainroot_render_command_list_v2* destination) {
  const size_t count = plainroot_render_command_list_v2_count(source);
  for (size_t index = 0; index < count; ++index) {
    plainroot_render_command_v2 command{};
    command.struct_size = sizeof(command);
    if (!plainroot_render_command_list_v2_get(source, index, &command) ||
        !plainroot_render_command_list_v2_emit(destination, &command))
      return false;
  }
  return true;
}

struct RenderStage {
  Runtime* runtime;
  plainroot_render_command_list_v2* commands;
  ~RenderStage() {
    runtime->context = nullptr;
    runtime->staging = nullptr;
    plainroot_render_command_list_v2_destroy(commands);
  }
};

}  // namespace

extern "C" uint32_t plainroot_canvas_lua_abi_version(void) {
  return PLAINROOT_CANVAS_LUA_ABI_VERSION;
}

extern "C" plainroot_canvas_lua_result_v1
plainroot_canvas_lua_options_default_v1(plainroot_canvas_lua_options_v1* options) {
  if (options == nullptr) return PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  options->struct_size = sizeof(*options);
  options->max_memory_bytes = kDefaultMemory;
  options->max_instructions_per_call = kDefaultInstructions;
  options->max_commands_per_call = kDefaultCommands;
  return PLAINROOT_CANVAS_LUA_RESULT_OK;
}

extern "C" plainroot_canvas_lua_view* plainroot_canvas_lua_view_create_v1(
    const plainroot_canvas_lua_options_v1* options) {
  if (!valid_options(options)) return nullptr;
  try {
    auto view = std::make_unique<plainroot_canvas_lua_view>();
    view->options = *options;
    view->options.struct_size = sizeof(view->options);
    return view.release();
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}

extern "C" void plainroot_canvas_lua_view_destroy(
    plainroot_canvas_lua_view* view) {
  delete view;
}

extern "C" plainroot_canvas_lua_result_v1
plainroot_canvas_lua_view_get_bar_count_v1(
    const plainroot_canvas_lua_view* view, uint32_t* bar_count) {
  if (view == nullptr || view->active == nullptr || bar_count == nullptr)
    return PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  *bar_count = view->active->runtime.requested_bar_count;
  return PLAINROOT_CANVAS_LUA_RESULT_OK;
}

extern "C" plainroot_canvas_lua_result_v1 plainroot_canvas_lua_view_load_v1(
    plainroot_canvas_lua_view* view, const char* script_path,
    char* error_buffer, size_t error_buffer_size) {
  if (view == nullptr || script_path == nullptr || script_path[0] == '\0')
    return PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  try {
    auto candidate = std::make_unique<OwnedRuntime>();
    std::string error;
    if (!initialize_runtime(candidate.get(), view->options, script_path, &error)) {
      set_error(error_buffer, error_buffer_size, error.c_str());
    return error.find("memory") != std::string::npos ||
                   error.find("instruction limit") != std::string::npos ||
                   error.find("source limit") != std::string::npos
                 ? PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED
                 : PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR;
    }
    view->active = std::move(candidate);
    set_error(error_buffer, error_buffer_size, "");
    return PLAINROOT_CANVAS_LUA_RESULT_OK;
  } catch (const std::bad_alloc&) {
    set_error(error_buffer, error_buffer_size, "out of memory loading Lua view");
    return PLAINROOT_CANVAS_LUA_RESULT_OUT_OF_MEMORY;
  } catch (...) {
    set_error(error_buffer, error_buffer_size, "unexpected error loading Lua view");
    return PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR;
  }
}

extern "C" plainroot_canvas_lua_result_v1 plainroot_canvas_lua_view_render_v1(
    plainroot_canvas_lua_view* view,
    const plainroot_canvas_lua_context_v1* context,
    plainroot_render_command_list_v2* commands, char* error_buffer,
    size_t error_buffer_size) {
  if (view == nullptr || view->active == nullptr || commands == nullptr ||
      !plainroot::canvas_lua::valid_context(context))
    return PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT;
  try {
    Runtime& runtime = view->active->runtime;
    runtime.error = nullptr;
    auto* staging = plainroot_render_command_list_v2_create();
    if (staging == nullptr) return PLAINROOT_CANVAS_LUA_RESULT_OUT_OF_MEMORY;
    RenderStage stage{&runtime, staging};
    runtime.context = context;
    runtime.staging = staging;
    runtime.command_count = 0;
    runtime.scope_depth = 0;
    runtime.current_transform = {};
    runtime.instruction_count = 0;
    lua_pushcfunction(runtime.lua, render_script);
    lua_sethook(runtime.lua, instruction_hook, LUA_MASKCOUNT, 1000);
    const int call_result = lua_pcall(runtime.lua, 0, 0, 0);
    lua_sethook(runtime.lua, nullptr, 0, 0);
    const bool unbalanced_scopes = runtime.scope_depth != 0;
    runtime.scope_depth = 0;
    runtime.current_transform = {};
    runtime.context = nullptr;
    runtime.staging = nullptr;
    if (call_result != LUA_OK ||
        runtime.instruction_count > runtime.instruction_limit) {
      const char* message = call_result != LUA_OK && lua_type(runtime.lua, -1) == LUA_TSTRING
                              ? lua_tostring(runtime.lua, -1) : nullptr;
      set_error(error_buffer, error_buffer_size,
                runtime.error == nullptr
                    ? (message == nullptr ? "Lua canvas render failed" : message)
                    : runtime.error);
      if (call_result != LUA_OK) lua_pop(runtime.lua, 1);
      const bool limit_exceeded = call_result == LUA_ERRMEM ||
          (runtime.error != nullptr
                                      ? std::string(runtime.error).find("limit") !=
                                            std::string::npos
                                      : false);
      return limit_exceeded
                 ? PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED
                 : PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR;
    }
    if (unbalanced_scopes ||
        !plainroot_render_command_list_v2_validate(staging)) {
      set_error(error_buffer, error_buffer_size,
                "canvas layer and transform scopes must be balanced and within renderer limits");
      return PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR;
    }
    if (!copy_commands(staging, commands)) {
      set_error(error_buffer, error_buffer_size, "unable to append Lua draw commands");
      return PLAINROOT_CANVAS_LUA_RESULT_RENDER_ERROR;
    }
    set_error(error_buffer, error_buffer_size, "");
    return PLAINROOT_CANVAS_LUA_RESULT_OK;
  } catch (const std::bad_alloc&) {
    set_error(error_buffer, error_buffer_size, "out of memory rendering Lua view");
    return PLAINROOT_CANVAS_LUA_RESULT_OUT_OF_MEMORY;
  } catch (...) {
    set_error(error_buffer, error_buffer_size, "unexpected error rendering Lua view");
    return PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR;
  }
}
