#pragma once

#include "lua_context.hpp"

#include <plainroot/render/commands.hpp>

#include <string>
#include <vector>

namespace plainroot::canvas_lua {

struct LuaPathCommand {
  plainroot_render_command_v2 command{};
  std::vector<double> packed_segments;
};

bool parse_lua_path(lua_State* lua,
                    const plainroot_canvas_lua_area_v1& area,
                    std::vector<LuaPathCommand>* commands,
                    std::string* error);

}  // namespace plainroot::canvas_lua
