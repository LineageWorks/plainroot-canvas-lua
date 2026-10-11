#pragma once

#include <plainroot/canvas_lua/canvas.h>

extern "C" {
#include <lua.h>
}

namespace plainroot::canvas_lua {

void push_context(lua_State* lua, const plainroot_canvas_lua_context_v1& context);
bool valid_context(const plainroot_canvas_lua_context_v1* context);

}  // namespace plainroot::canvas_lua
