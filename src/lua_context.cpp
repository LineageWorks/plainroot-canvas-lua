#include "lua_context.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace plainroot::canvas_lua {
namespace {
constexpr uint32_t kMaximumValueDepth = 16;
constexpr uint32_t kMaximumValueNodes = 65536;
constexpr std::array<const char*, PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT>
    kThemeNames{"canvas", "surface", "surface_variant", "text_primary",
                "text_secondary", "accent", "on_accent", "focus", "danger"};
bool finite(float value) { return std::isfinite(value); }

bool valid_resource_name(const char* name, uint32_t length) {
  if (name == nullptr || length == 0 ||
      length > PLAINROOT_CANVAS_LUA_MAX_RESOURCE_NAME_LENGTH)
    return false;
  for (uint32_t index = 0; index < length; ++index) {
    const unsigned char character =
        static_cast<unsigned char>(name[index]);
    if (!((character >= 'a' && character <= 'z') ||
          (character >= 'A' && character <= 'Z') ||
          (character >= '0' && character <= '9') || character == '_' ||
          character == '-' || character == '.'))
      return false;
  }
  return true;
}

template <typename Resource>
bool unique_resource_names(const Resource* resources, uint32_t count) {
  if (count > PLAINROOT_CANVAS_LUA_MAX_HOST_RESOURCES ||
      (count != 0 && resources == nullptr))
    return false;
  for (uint32_t index = 0; index < count; ++index) {
    if (resources[index].struct_size < sizeof(Resource) ||
        !valid_resource_name(resources[index].name,
                             resources[index].name_length))
      return false;
    for (uint32_t earlier = 0; earlier < index; ++earlier)
      if (resources[earlier].name_length == resources[index].name_length &&
          std::equal(resources[earlier].name,
                     resources[earlier].name + resources[index].name_length,
                     resources[index].name))
        return false;
  }
  return true;
}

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
        if (value.type == PLAINROOT_CANVAS_LUA_VALUE_ARRAY) {
          push_value(lua, child);
          lua_rawseti(lua, -2, static_cast<lua_Integer>(index + 1));
        } else {
          lua_pushlstring(lua, child.name, child.name_length);
          push_value(lua, child);
          lua_rawset(lua, -3);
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
  lua_createtable(lua, 0, 9);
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
    lua_pushlstring(lua, value.name, value.name_length);
    push_value(lua, value);
    lua_rawset(lua, -3);
  }
  lua_setfield(lua, -2, "data");
  const auto push_resources = [lua](const auto* resources, uint32_t count,
                                    const char* field) {
    lua_createtable(lua, 0, static_cast<int>(count));
    for (uint32_t index = 0; index < count; ++index) {
      lua_pushlstring(lua, resources[index].name, resources[index].name_length);
      lua_pushboolean(lua, 1);
      lua_rawset(lua, -3);
    }
    lua_setfield(lua, -2, field);
  };
  if (context.struct_size >=
      PLAINROOT_CANVAS_LUA_CONTEXT_V1_TEXT_LAYOUTS_SIZE)
    push_resources(context.text_layouts, context.text_layout_count,
                   "text_layouts");
  else
    push_resources(
        static_cast<const plainroot_canvas_lua_text_layout_resource_v1*>(
            nullptr),
        0, "text_layouts");
  if (context.struct_size >= PLAINROOT_CANVAS_LUA_CONTEXT_V1_IMAGES_SIZE)
    push_resources(context.images, context.image_count, "images");
  else
    push_resources(
        static_cast<const plainroot_canvas_lua_image_resource_v1*>(nullptr),
        0, "images");
}


bool valid_context(const plainroot_canvas_lua_context_v1* context) {
  if (context == nullptr ||
      context->struct_size < PLAINROOT_CANVAS_LUA_CONTEXT_V1_BASE_SIZE ||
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
  if (context->struct_size >=
      PLAINROOT_CANVAS_LUA_CONTEXT_V1_TEXT_LAYOUTS_SIZE) {
    if (!unique_resource_names(context->text_layouts,
                               context->text_layout_count))
      return false;
    for (uint32_t index = 0; index < context->text_layout_count; ++index)
      if (context->text_layouts[index].layout == nullptr) return false;
  }
  if (context->struct_size >= PLAINROOT_CANVAS_LUA_CONTEXT_V1_IMAGES_SIZE) {
    if (!unique_resource_names(context->images, context->image_count))
      return false;
    for (uint32_t index = 0; index < context->image_count; ++index)
      if (context->images[index].image_id == 0) return false;
  }
  return true;
}


}  // namespace plainroot::canvas_lua
