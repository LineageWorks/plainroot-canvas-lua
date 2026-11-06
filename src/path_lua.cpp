#include "path_lua.hpp"

extern "C" {
#include <lua.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace plainroot::canvas_lua {
namespace {

void get_raw_field(lua_State* lua, int table, const char* name) {
  table = lua_absindex(lua, table);
  lua_pushstring(lua, name);
  lua_rawget(lua, table);
}

bool read_number_field(lua_State* lua, int table, const char* name,
                       double* value) {
  get_raw_field(lua, table, name);
  const bool is_number = lua_type(lua, -1) == LUA_TNUMBER;
  if (is_number) *value = lua_tonumber(lua, -1);
  lua_pop(lua, 1);
  return is_number && std::isfinite(*value);
}

bool read_color(lua_State* lua, int index, float color[4]) {
  if (!lua_istable(lua, index)) return false;
  index = lua_absindex(lua, index);
  if (lua_rawlen(lua, index) != 4) return false;
  for (int component = 0; component < 4; ++component) {
    lua_rawgeti(lua, index, component + 1);
    const bool numeric = lua_type(lua, -1) == LUA_TNUMBER;
    const double value = numeric ? lua_tonumber(lua, -1) : -1.0;
    lua_pop(lua, 1);
    if (!numeric || !std::isfinite(value) || value < 0.0 || value > 1.0)
      return false;
    color[component] = static_cast<float>(value);
  }
  return true;
}

bool read_optional_color(lua_State* lua, int options, const char* field,
                         bool* present, float color[4]) {
  get_raw_field(lua, options, field);
  *present = !lua_isnil(lua, -1);
  const bool valid = !*present || read_color(lua, -1, color);
  lua_pop(lua, 1);
  return valid;
}

bool read_option_string(lua_State* lua, int options, const char* field,
                        std::string_view fallback, std::string* value) {
  get_raw_field(lua, options, field);
  if (lua_isnil(lua, -1)) {
    *value = std::string(fallback);
    lua_pop(lua, 1);
    return true;
  }
  const char* text = lua_type(lua, -1) == LUA_TSTRING
      ? lua_tostring(lua, -1) : nullptr;
  if (text == nullptr) {
    lua_pop(lua, 1);
    return false;
  }
  *value = text;
  lua_pop(lua, 1);
  return true;
}

bool read_segment(lua_State* lua, int index,
                  plainroot::render::PathSegment* segment,
                  const plainroot_canvas_lua_area_v1& area,
                  std::string* error) {
  if (!lua_istable(lua, index)) {
    if (error != nullptr) *error = "each path segment must be a table";
    return false;
  }
  index = lua_absindex(lua, index);
  get_raw_field(lua, index, "type");
  const char* type = lua_type(lua, -1) == LUA_TSTRING
      ? lua_tostring(lua, -1) : nullptr;
  const std::string_view name = type == nullptr ? "" : type;
  lua_pop(lua, 1);
  const char* fields[6]{};
  std::size_t coordinate_count = 0;
  if (name == "move") {
    segment->verb = plainroot::render::PathVerb::move_to;
    fields[0] = "x"; fields[1] = "y"; coordinate_count = 2;
  } else if (name == "line") {
    segment->verb = plainroot::render::PathVerb::line_to;
    fields[0] = "x"; fields[1] = "y"; coordinate_count = 2;
  } else if (name == "quadratic") {
    segment->verb = plainroot::render::PathVerb::quadratic_to;
    fields[0] = "cx"; fields[1] = "cy";
    fields[2] = "x"; fields[3] = "y"; coordinate_count = 4;
  } else if (name == "cubic") {
    segment->verb = plainroot::render::PathVerb::cubic_to;
    fields[0] = "c1x"; fields[1] = "c1y";
    fields[2] = "c2x"; fields[3] = "c2y";
    fields[4] = "x"; fields[5] = "y"; coordinate_count = 6;
  } else if (name == "close") {
    segment->verb = plainroot::render::PathVerb::close;
    return true;
  } else {
    if (error != nullptr)
      *error = "path segment type must be move, line, quadratic, cubic, or close";
    return false;
  }
  for (std::size_t index_value = 0; index_value < coordinate_count;
       index_value += 2) {
    double x = 0.0;
    double y = 0.0;
    if (!read_number_field(lua, index, fields[index_value], &x) ||
        !read_number_field(lua, index, fields[index_value + 1], &y)) {
      if (error != nullptr) *error = "path segment coordinates must be finite numbers";
      return false;
    }
    if (x < 0.0 || x > area.width || y < 0.0 || y > area.height) {
      if (error != nullptr) *error = "path coordinates must fit inside the render area";
      return false;
    }
    segment->coordinates[index_value] = x;
    segment->coordinates[index_value + 1] = y;
  }
  return true;
}

plainroot_render_command_v1 common_command(
    const plainroot_canvas_lua_area_v1& area, const float color[4]) {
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
  std::copy(color, color + 4, common.color);
  return common;
}

}  // namespace

static bool parse_lua_path_impl(lua_State* lua,
                                const plainroot_canvas_lua_area_v1& area,
                                std::vector<LuaPathCommand>* commands,
                                std::string* error) {
  if (lua == nullptr || commands == nullptr || lua_gettop(lua) != 2 ||
      !lua_istable(lua, 1) || !lua_istable(lua, 2)) {
    if (error != nullptr) *error = "canvas.path expects segments and options tables";
    return false;
  }
  commands->clear();
  const int segments_index = lua_absindex(lua, 1);
  const int options_index = lua_absindex(lua, 2);
  const std::size_t segment_count = lua_rawlen(lua, segments_index);
  if (segment_count < 2 ||
      segment_count > PLAINROOT_RENDER_MAX_PATH_SEGMENTS_V2) {
    if (error != nullptr)
      *error = "canvas.path segment count must be in [2, 128]";
    return false;
  }
  std::vector<plainroot::render::PathSegment> segments;
  segments.reserve(segment_count);
  for (std::size_t index = 0; index < segment_count; ++index) {
    lua_rawgeti(lua, segments_index, static_cast<lua_Integer>(index + 1));
    plainroot::render::PathSegment segment{};
    const bool valid = read_segment(lua, -1, &segment, area, error);
    lua_pop(lua, 1);
    if (!valid) return false;
    segments.push_back(segment);
  }

  float fill_color[4]{};
  float stroke_color[4]{};
  bool has_fill = false;
  bool has_stroke = false;
  if (!read_optional_color(lua, options_index, "fill", &has_fill, fill_color) ||
      !read_optional_color(lua, options_index, "stroke", &has_stroke,
                           stroke_color)) {
    if (error != nullptr) *error = "path fill and stroke must be RGBA arrays in [0, 1]";
    return false;
  }
  if (!has_fill && !has_stroke) {
    if (error != nullptr) *error = "canvas.path requires a fill or stroke";
    return false;
  }

  double stroke_width = 0.0;
  double miter_limit = 4.0;
  if (has_stroke &&
      (!read_number_field(lua, options_index, "stroke_width", &stroke_width) ||
       stroke_width <= 0.0 || stroke_width > 4096.0)) {
    if (error != nullptr) *error = "path stroke_width must be in (0, 4096]";
    return false;
  }
  get_raw_field(lua, options_index, "miter_limit");
  if (!lua_isnil(lua, -1)) {
    const bool numeric = lua_type(lua, -1) == LUA_TNUMBER;
    miter_limit = numeric ? lua_tonumber(lua, -1) : 0.0;
    if (!numeric || !std::isfinite(miter_limit) || miter_limit < 1.0 ||
        miter_limit > 10.0) {
      lua_pop(lua, 1);
      if (error != nullptr) *error = "path miter_limit must be in [1, 10]";
      return false;
    }
  }
  lua_pop(lua, 1);

  std::string fill_rule_name;
  if (!read_option_string(lua, options_index, "fill_rule", "nonzero",
                          &fill_rule_name)) {
    if (error != nullptr) *error = "path fill_rule must be a string";
    return false;
  }
  plainroot::render::PathFillRule fill_rule{};
  if (fill_rule_name == "nonzero")
    fill_rule = plainroot::render::PathFillRule::nonzero;
  else if (fill_rule_name == "evenodd")
    fill_rule = plainroot::render::PathFillRule::even_odd;
  else {
    if (error != nullptr) *error = "path fill_rule must be nonzero or evenodd";
    return false;
  }

  std::string join_name;
  if (!read_option_string(lua, options_index, "join", "miter", &join_name)) {
    if (error != nullptr) *error = "path join must be a string";
    return false;
  }
  plainroot::render::PathJoin join{};
  if (join_name == "miter") join = plainroot::render::PathJoin::miter;
  else if (join_name == "bevel") join = plainroot::render::PathJoin::bevel;
  else if (join_name == "round") join = plainroot::render::PathJoin::round;
  else {
    if (error != nullptr) *error = "path join must be miter, bevel, or round";
    return false;
  }

  std::string cap_name;
  if (!read_option_string(lua, options_index, "cap", "butt", &cap_name)) {
    if (error != nullptr) *error = "path cap must be a string";
    return false;
  }
  plainroot::render::PathCap cap{};
  if (cap_name == "butt") cap = plainroot::render::PathCap::butt;
  else if (cap_name == "square") cap = plainroot::render::PathCap::square;
  else if (cap_name == "round") cap = plainroot::render::PathCap::round;
  else {
    if (error != nullptr) *error = "path cap must be butt, square, or round";
    return false;
  }

  try {
    commands->reserve(static_cast<std::size_t>(has_fill) +
                      static_cast<std::size_t>(has_stroke));
    if (has_fill) {
      auto common = common_command(area, fill_color);
      LuaPathCommand result;
      if (!plainroot::render::make_path_fill(common, segments, fill_rule,
              &result.command, result.packed_segments) ||
          !plainroot_render_command_v2_validate(&result.command)) {
        if (error != nullptr) *error = "path fill geometry is invalid";
        return false;
      }
      commands->push_back(std::move(result));
    }
    if (has_stroke) {
      auto common = common_command(area, stroke_color);
      LuaPathCommand result;
      if (!plainroot::render::make_path_stroke(common, segments,
              static_cast<float>(stroke_width), join, cap,
              static_cast<float>(miter_limit), &result.command,
              result.packed_segments) ||
          !plainroot_render_command_v2_validate(&result.command)) {
        if (error != nullptr) *error = "path stroke geometry is invalid";
        return false;
      }
      commands->push_back(std::move(result));
    }
    for (auto& command : *commands)
      command.command.base.spectrum = command.packed_segments.data();
  } catch (...) {
    commands->clear();
    if (error != nullptr) *error = "unable to allocate Lua canvas path";
    return false;
  }
  return true;
}

bool parse_lua_path(lua_State* lua,
                    const plainroot_canvas_lua_area_v1& area,
                    std::vector<LuaPathCommand>* commands,
                    std::string* error) {
  try {
    return parse_lua_path_impl(lua, area, commands, error);
  } catch (...) {
    if (commands != nullptr) commands->clear();
    if (error != nullptr) {
      try {
        *error = "path error";
      } catch (...) {
      }
    }
    return false;
  }
}

}  // namespace plainroot::canvas_lua
