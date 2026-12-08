/**
 * @file
 * @brief Canvas Lua program loading, drawing command generation, and host inputs.
 *
 * Load a view and supply its frame context from the host. The resulting
 * Render commands describe the drawing. The host controls scheduling and
 * presentation.
 */

#ifndef PLAINROOT_CANVAS_LUA_CANVAS_H
#define PLAINROOT_CANVAS_LUA_CANVAS_H

#include <plainroot/render/render.h>

#include <stddef.h>
#include <stdint.h>

#if defined _WIN32 || defined __CYGWIN__
#  ifdef PLAINROOT_CANVAS_LUA_BUILD
#    define PLAINROOT_CANVAS_LUA_API __declspec(dllexport)
#  else
#    define PLAINROOT_CANVAS_LUA_API __declspec(dllimport)
#  endif
#elif defined __GNUC__
#  define PLAINROOT_CANVAS_LUA_API __attribute__((visibility("default")))
#else
#  define PLAINROOT_CANVAS_LUA_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define PLAINROOT_CANVAS_LUA_ABI_VERSION 1u
#define PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT 9u
#define PLAINROOT_CANVAS_LUA_MAX_REQUESTED_BARS 1024u
#define PLAINROOT_CANVAS_LUA_MAX_HOST_RESOURCES 256u
#define PLAINROOT_CANVAS_LUA_MAX_RESOURCE_NAME_LENGTH 64u

typedef struct plainroot_canvas_lua_view plainroot_canvas_lua_view;

typedef enum plainroot_canvas_lua_result_v1 {
  PLAINROOT_CANVAS_LUA_RESULT_OK = 0,
  PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT = 1,
  PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED = 2,
  PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR = 3,
  PLAINROOT_CANVAS_LUA_RESULT_RENDER_ERROR = 4,
  PLAINROOT_CANVAS_LUA_RESULT_OUT_OF_MEMORY = 5,
} plainroot_canvas_lua_result_v1;

typedef enum plainroot_canvas_lua_value_type_v1 {
  PLAINROOT_CANVAS_LUA_VALUE_BOOLEAN = 1,
  PLAINROOT_CANVAS_LUA_VALUE_NUMBER = 2,
  PLAINROOT_CANVAS_LUA_VALUE_STRING = 3,
  PLAINROOT_CANVAS_LUA_VALUE_ARRAY = 4,
  PLAINROOT_CANVAS_LUA_VALUE_OBJECT = 5,
} plainroot_canvas_lua_value_type_v1;

/** A borrowed, recursively nested value tree copied into Lua tables for one
 * render call. OBJECT children require names; ARRAY children ignore names. */
typedef struct plainroot_canvas_lua_value_v1 {
  uint32_t struct_size;
  uint32_t type;
  const char *name;
  uint32_t name_length;
  uint8_t boolean_value;
  double number_value;
  const char *string_value;
  uint32_t string_length;
  const struct plainroot_canvas_lua_value_v1 *children;
  uint32_t child_count;
} plainroot_canvas_lua_value_v1;

typedef struct plainroot_canvas_lua_options_v1 {
  uint32_t struct_size;
  size_t max_memory_bytes;
  uint64_t max_instructions_per_call;
  uint32_t max_commands_per_call;
} plainroot_canvas_lua_options_v1;

typedef struct plainroot_canvas_lua_area_v1 {
  uint32_t struct_size;
  float x;
  float y;
  float width;
  float height;
  float scale;
} plainroot_canvas_lua_area_v1;

typedef struct plainroot_canvas_lua_theme_v1 {
  uint32_t struct_size;
  uint32_t flags;
  float colors[PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT][4];
} plainroot_canvas_lua_theme_v1;

/** Host-owned immutable text layouts and renderer-owned images exposed to a
 * script by a stable, ASCII resource name. Layout pointers are retained by
 * emitted command lists; image IDs are borrowed and their owner must keep
 * them alive until no submitted frame references them. */
typedef struct plainroot_canvas_lua_text_layout_resource_v1 {
  uint32_t struct_size;
  const char *name;
  uint32_t name_length;
  const plainroot_render_text_layout *layout;
} plainroot_canvas_lua_text_layout_resource_v1;

typedef struct plainroot_canvas_lua_image_resource_v1 {
  uint32_t struct_size;
  const char *name;
  uint32_t name_length;
  plainroot_render_image_id image_id;
} plainroot_canvas_lua_image_resource_v1;

enum plainroot_canvas_lua_theme_flags_v1 {
  PLAINROOT_CANVAS_LUA_THEME_DARK = 1u << 0,
  PLAINROOT_CANVAS_LUA_THEME_HIGH_CONTRAST = 1u << 1,
};

typedef struct plainroot_canvas_lua_context_v1 {
  uint32_t struct_size;
  plainroot_canvas_lua_area_v1 area;
  plainroot_canvas_lua_theme_v1 theme;
  double time_seconds;
  double delta_seconds;
  uint64_t frame_index;
  const plainroot_canvas_lua_value_v1 *data;
  uint32_t data_count;
  /** Optional additive tail. Callers using the original v1 prefix may leave
   * struct_size at offsetof(plainroot_canvas_lua_context_v1, text_layouts). */
  const plainroot_canvas_lua_text_layout_resource_v1 *text_layouts;
  uint32_t text_layout_count;
  const plainroot_canvas_lua_image_resource_v1 *images;
  uint32_t image_count;
} plainroot_canvas_lua_context_v1;

#define PLAINROOT_CANVAS_LUA_CONTEXT_V1_BASE_SIZE \
  offsetof(plainroot_canvas_lua_context_v1, text_layouts)
#define PLAINROOT_CANVAS_LUA_CONTEXT_V1_TEXT_LAYOUTS_SIZE \
  offsetof(plainroot_canvas_lua_context_v1, images)
#define PLAINROOT_CANVAS_LUA_CONTEXT_V1_IMAGES_SIZE \
  (offsetof(plainroot_canvas_lua_context_v1, image_count) + sizeof(uint32_t))

PLAINROOT_CANVAS_LUA_API uint32_t plainroot_canvas_lua_abi_version(void);
PLAINROOT_CANVAS_LUA_API plainroot_canvas_lua_result_v1
plainroot_canvas_lua_options_default_v1(plainroot_canvas_lua_options_v1 *options);
PLAINROOT_CANVAS_LUA_API plainroot_canvas_lua_view *
plainroot_canvas_lua_view_create_v1(
    const plainroot_canvas_lua_options_v1 *options);
PLAINROOT_CANVAS_LUA_API void plainroot_canvas_lua_view_destroy(
    plainroot_canvas_lua_view *view);
/** Returns the view's requested spectrum bar count. A value of zero means the
 * view does not consume spectrum data. Views may request up to 1024 bars. */
PLAINROOT_CANVAS_LUA_API plainroot_canvas_lua_result_v1
plainroot_canvas_lua_view_get_bar_count_v1(
    const plainroot_canvas_lua_view *view, uint32_t *bar_count);
/** Loads into a candidate Lua state and replaces the active script only after
 * parsing, initialization, and API validation succeed. */
PLAINROOT_CANVAS_LUA_API plainroot_canvas_lua_result_v1
plainroot_canvas_lua_view_load_v1(plainroot_canvas_lua_view *view,
                                const char *script_path,
                                char *error_buffer, size_t error_buffer_size);
/** The script returns { api_version = 1, render = function(ctx, canvas) ... }.
 * Optional bar_count metadata requests 0..1024 spectrum bars from the host.
 * The canvas table provides rectangles, circles, ellipses, arcs, convex
 * polygons, lines, cubic Bezier curves, colored polylines, general paths,
 * affine transform scopes, host-provided text layouts, and host-owned images.
 * The host may provide named resources in the context tail. Lua can inspect
 * their names through `ctx.text_layouts` and `ctx.images`; scripts never see
 * renderer handles or font data. `canvas.text(name, x, baseline_y, color)`
 * draws a retained immutable layout. `canvas.image(name, x, y, width, height)`
 * draws the full image; optional color and normalized UVs can tint or crop it.
 * The host must keep image IDs alive until no submitted frame references them.
 * `path(segments, options)` supports move, line,
 * quadratic, cubic, and close segments with 2..128 records; coordinates are
 * local to the render area and must fit its bounds. Options accept `fill`
 * and/or `stroke` RGBA arrays, `stroke_width` in (0, 4096], `fill_rule` of
 * `nonzero` or `evenodd`, `join` of `miter`, `bevel`, or `round`, `cap` of
 * `butt`, `square`, or `round`, and `miter_limit` in [1, 10]. Fill closes
 * open contours. Shape fills and strokes accept solid colors or linear/radial
 * gradients with two to four color stops. `arc` takes center x/y, radius,
 * start turn, sweep turn, solid color, and thickness. `polygon` takes 3..64
 * local {x, y} points and a solid fill; points must form a non-degenerate
 * convex polygon inside the render area. `push_layer` takes translation x/y,
 * opacity, and an optional local clip rectangle; clips default to the full
 * render area and must be fully contained by it. Layer scopes must be balanced.
 * `push_transform(a, b, c, d, tx, ty)` maps x'=a*x+c*y+tx and
 * y'=b*x+d*y+ty. `push_translation`, `push_scale`, and `push_rotation`
 * provide common matrices; rotation takes radians and positive angles move
 * clockwise because canvas +Y points down. Transform matrices compose
 * parent*local and apply to drawable geometry; command and layer clips remain
 * target-local. Layer translations retain their existing target-space
 * behavior. `pop_transform` closes the most recent transform scope. Layer and
 * transform scopes share one balanced 16-level nesting limit and must close
 * in last-in, first-out order. Local transform components are bounded to 1024
 * and translations to 1,000,000; composed components are bounded to 65,536
 * and translations to 10,000,000. `polyline` accepts colored points as
 * {x, y, red, green, blue, alpha} tuples and a stroke width; the full path is
 * emitted as one owned render command.
 * Script commands are staged and appended after script success. If the
 * destination list rejects an append, earlier appends may remain. */
PLAINROOT_CANVAS_LUA_API plainroot_canvas_lua_result_v1
plainroot_canvas_lua_view_render_v1(
    plainroot_canvas_lua_view *view,
    const plainroot_canvas_lua_context_v1 *context,
    plainroot_render_command_list_v2 *commands, char *error_buffer,
    size_t error_buffer_size);

#ifdef __cplusplus
}
#endif

#endif
