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
  if (count != 5 && count != 6)
    return luaL_error(lua, "canvas.rect expects x, y, width, height, color, and optional radius");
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
  if (count == 6) {
    if (!lua_isnumber(lua, 6))
      return luaL_error(lua, "canvas.rect radius must be numeric");
    radius = static_cast<float>(lua_tonumber(lua, 6));
    if (!finite(radius) || radius < 0.0F)
      return luaL_error(lua, "canvas.rect radius must be finite and nonnegative");
  }
  if (++runtime->command_count > runtime->command_limit)
    return luaL_error(lua, "Lua canvas draw-command limit exceeded");

  lattice_render_command_v2 command{};
  command.struct_size = sizeof(command);
  command.base.struct_size = sizeof(command.base);
  command.base.type = LATTICE_RENDER_COMMAND_RECTANGLE;
  std::copy(color, color + 4, command.base.color);
  command.base.x = context->area.x + values[0];
  command.base.y = context->area.y + values[1];
  if (!finite(command.base.x) || !finite(command.base.y) ||
      !finite(command.base.x + values[2]) ||
      !finite(command.base.y + values[3]))
    return luaL_error(lua, "canvas.rect coordinates exceed the supported range");
  command.base.width = values[2];
  command.base.height = values[3];
  command.base.corner_radius = radius;
  command.base.has_clip = 1;
  command.base.clip_x = context->area.x;
  command.base.clip_y = context->area.y;
  command.base.clip_width = context->area.width;
  command.base.clip_height = context->area.height;
  if (!lattice_render_command_list_v2_emit(runtime->staging, &command))
    return luaL_error(lua, "unable to record Lua canvas rectangle");
  return 0;
}

void push_canvas(lua_State* lua) {
  lua_createtable(lua, 0, 1);
  lua_pushcfunction(lua, canvas_rect);
  lua_setfield(lua, -2, "rect");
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
  if (!correct_api || !has_render) {
    lua_pop(runtime.lua, 2);
    if (error != nullptr)
      *error = "Lua canvas view must define api_version 1 and render(ctx, canvas)";
    return false;
  }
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
