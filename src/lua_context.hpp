#pragma once

#include <lattice/canvas_lua/canvas.h>

extern "C" {
#include <lua.h>
}

namespace lattice::canvas_lua {

void push_context(lua_State* lua, const lattice_canvas_lua_context_v1& context);
bool valid_context(const lattice_canvas_lua_context_v1* context);

}  // namespace lattice::canvas_lua
