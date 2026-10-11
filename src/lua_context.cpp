#include "lua_context.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace plainroot::canvas_lua {
namespace {
constexpr uint32_t kMaximumValueDepth = 16;
constexpr uint32_t kMaximumValueNodes = 65536;
constexpr std::array<const char*, PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT>
    kThemeNames{"canvas", "surface", "surface_variant", "text_primary",
                "text_secondary", "accent", "on_accent", "focus", "danger"};
bool finite(float value) { return std::isfinite(value); }

bool valid_value(const plainroot_canvas_lua_value_v1* value, uint32_t depth,
                 uint32_t* nodes) {
  if (value == nullptr || value->struct_size < sizeof(*value) ||
      depth > kMaximumValueDepth || ++*nodes > kMaximumValueNodes)
    return false;
  if (value->name_length != 0 && value->name == nullptr) return false;
  switch (value->type) {
    case PLAINROOT_CANVAS_LUA_VALUE_BOOLEAN:
      return value->boolean_value <= 1;
    case PLAINROOT_CANVAS_LUA_VALUE_NUMBER:
      return std::isfinite(value->number_value);
    case PLAINROOT_CANVAS_LUA_VALUE_STRING:
      return value->string_length == 0 || value->string_value != nullptr;
    case PLAINROOT_CANVAS_LUA_VALUE_ARRAY:
    case PLAINROOT_CANVAS_LUA_VALUE_OBJECT:
      if (value->child_count != 0 && value->children == nullptr) return false;
      for (uint32_t index = 0; index < value->child_count; ++index) {
        const auto& child = value->children[index];
        if ((value->type == PLAINROOT_CANVAS_LUA_VALUE_OBJECT &&
             (child.name == nullptr || child.name_length == 0)) ||
            !valid_value(&child, depth + 1, nodes))
          return false;
      }
      return true;
    default:
      return false;
  }
}

void push_value(lua_State* lua, const plainroot_canvas_lua_value_v1& value) {
  switch (value.type) {
    case PLAINROOT_CANVAS_LUA_VALUE_BOOLEAN:
      lua_pushboolean(lua, value.boolean_value != 0);
      return;
    case PLAINROOT_CANVAS_LUA_VALUE_NUMBER:
      lua_pushnumber(lua, value.number_value);
      return;
    case PLAINROOT_CANVAS_LUA_VALUE_STRING:
      lua_pushlstring(lua, value.string_value == nullptr ? "" : value.string_value,
                      value.string_length);
      return;
    case PLAINROOT_CANVAS_LUA_VALUE_ARRAY:
    case PLAINROOT_CANVAS_LUA_VALUE_OBJECT:
      lua_createtable(lua, value.type == PLAINROOT_CANVAS_LUA_VALUE_ARRAY
                               ? static_cast<int>(value.child_count) : 0,
                       value.type == PLAINROOT_CANVAS_LUA_VALUE_OBJECT
                               ? static_cast<int>(value.child_count) : 0);
      for (uint32_t index = 0; index < value.child_count; ++index) {
        const auto& child = value.children[index];
        push_value(lua, child);
        if (value.type == PLAINROOT_CANVAS_LUA_VALUE_ARRAY) {
          lua_rawseti(lua, -2, static_cast<lua_Integer>(index + 1));
        } else {
          lua_setfield(lua, -2, std::string(child.name, child.name_length).c_str());
        }
      }
      return;
  }
}


void push_theme(lua_State* lua, const plainroot_canvas_lua_theme_v1& theme) {
  lua_createtable(lua, 0, 3);
  lua_createtable(lua, 0, PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT + 7);
  for (uint32_t index = 0; index < PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT;
       ++index) {
    lua_createtable(lua, 4, 0);
    for (int channel = 0; channel < 4; ++channel) {
      lua_pushnumber(lua, theme.colors[index][channel]);
      lua_rawseti(lua, -2, channel + 1);
    }
    lua_setfield(lua, -2, kThemeNames[index]);
  }
  const auto alias = [lua](const char* name, const char* source) {
    lua_getfield(lua, -1, source);
    lua_setfield(lua, -2, name);
  };
  alias("primary", "accent");
  alias("on_primary", "on_accent");
  alias("on_surface", "text_primary");
  alias("on_surface_variant", "text_secondary");
  alias("error", "danger");
  alias("surface_container_low", "surface");
  alias("surface_container", "surface_variant");
  lua_setfield(lua, -2, "colors");
  lua_pushboolean(lua, (theme.flags & PLAINROOT_CANVAS_LUA_THEME_DARK) != 0);
  lua_setfield(lua, -2, "dark");
  lua_pushboolean(lua,
                  (theme.flags & PLAINROOT_CANVAS_LUA_THEME_HIGH_CONTRAST) != 0);
  lua_setfield(lua, -2, "high_contrast");
}

}  // namespace

void push_context(lua_State* lua, const plainroot_canvas_lua_context_v1& context) {
  lua_createtable(lua, 0, 7);
  lua_createtable(lua, 0, 5);
  lua_pushnumber(lua, context.area.width); lua_setfield(lua, -2, "width");
  lua_pushnumber(lua, context.area.height); lua_setfield(lua, -2, "height");
  lua_pushnumber(lua, context.area.x); lua_setfield(lua, -2, "x");
  lua_pushnumber(lua, context.area.y); lua_setfield(lua, -2, "y");
  lua_pushnumber(lua, context.area.scale); lua_setfield(lua, -2, "scale");
  lua_setfield(lua, -2, "area");
  push_theme(lua, context.theme);
  lua_setfield(lua, -2, "theme");
  lua_pushnumber(lua, context.time_seconds); lua_setfield(lua, -2, "time");
  lua_pushnumber(lua, context.delta_seconds); lua_setfield(lua, -2, "delta");
  lua_pushinteger(lua, static_cast<lua_Integer>(context.frame_index));
  lua_setfield(lua, -2, "frame");
  lua_createtable(lua, 0, static_cast<int>(context.data_count));
  for (uint32_t index = 0; index < context.data_count; ++index) {
    const auto& value = context.data[index];
    push_value(lua, value);
    lua_setfield(lua, -2, std::string(value.name, value.name_length).c_str());
  }
  lua_setfield(lua, -2, "data");
}


bool valid_context(const plainroot_canvas_lua_context_v1* context) {
  if (context == nullptr || context->struct_size < sizeof(*context) ||
      context->area.struct_size < sizeof(context->area) ||
      context->theme.struct_size < sizeof(context->theme) ||
      !finite(context->area.x) || !finite(context->area.y) ||
      !finite(context->area.width) || !finite(context->area.height) ||
      !finite(context->area.scale) || context->area.width <= 0.0F ||
      context->area.height <= 0.0F || context->area.scale <= 0.0F ||
      !finite(context->area.x + context->area.width) ||
      !finite(context->area.y + context->area.height) ||
      (context->theme.flags & ~(PLAINROOT_CANVAS_LUA_THEME_DARK |
                                PLAINROOT_CANVAS_LUA_THEME_HIGH_CONTRAST)) != 0 ||
      !std::isfinite(context->time_seconds) ||
      !std::isfinite(context->delta_seconds) || context->delta_seconds < 0.0 ||
      (context->data_count != 0 && context->data == nullptr))
    return false;
  for (const auto& color : context->theme.colors)
    for (float component : color)
      if (!finite(component) || component < 0.0F || component > 1.0F)
        return false;
  uint32_t nodes = 0;
  for (uint32_t index = 0; index < context->data_count; ++index)
    if (context->data[index].name == nullptr ||
        context->data[index].name_length == 0 ||
        !valid_value(&context->data[index], 0, &nodes))
      return false;
  return true;
}


}  // namespace plainroot::canvas_lua
