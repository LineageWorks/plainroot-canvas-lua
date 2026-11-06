# plainroot-canvas-lua

plainroot-canvas-lua hosts bounded Lua 5.4 drawing views and records their
output in plainroot-render command lists. The host supplies logical bounds,
output scale, semantic theme colors, monotonic time, and a read-only data tree.
The library does not own audio capture, UI widgets, frame scheduling, file
watching, Wayland, Vulkan, or image resources.

Scripts return a table with api_version = 1 and a render(ctx, canvas) function.
The canvas currently provides:

- Rectangles, circles, and ellipses with solid, linear-gradient, or
  radial-gradient fills. These shapes also accept optional solid or gradient
  strokes. Gradients support two to four color stops.
- Straight lines and cubic Bezier curves with solid colors and optional
  thickness.
- Polylines with per-vertex RGBA colors and a single stroke width. A polyline
  is emitted as one owned render command.
- Circular arcs and convex filled polygons.
- General paths with multiple contours, quadratic/cubic curves, nonzero or
  even-odd fill, and independently requested fill and stroke.
- Translation, opacity, and clipping through bounded, nestable layer scopes.

The Lua call shapes are:

- rect(x, y, width, height, fill, [radius], [stroke, stroke_width])
- circle(x, y, radius, fill, [stroke, stroke_width])
- ellipse(x, y, radius_x, radius_y, fill, [stroke, stroke_width])
- line(x1, y1, x2, y2, color, [thickness])
- curve(x0, y0, x1, y1, x2, y2, x3, y3, color, [thickness])
- polyline(points, stroke_width), where each point is
  {x, y, red, green, blue, alpha}
- arc(center_x, center_y, radius, start_turn, sweep_turn, color, thickness)
- polygon(points, fill_color), where each point is {x, y} and the polygon
  must be convex
- path(segments, options), where segments use `move`, `line`, `quadratic`,
  `cubic`, or `close` records
- push_layer(x, y, opacity, [clip]), followed by pop_layer(); clip is an
  optional {x, y, width, height} rectangle local to the render area

When a rectangle has a stroke but no corner radius, pass the stroke and width
directly after the fill.

~~~lua
return {
  api_version = 1,
  render = function(ctx, canvas)
    local primary = ctx.theme.colors.primary
    local surface = ctx.theme.colors.surface_container_low
    local gradient = {
      type = "linear",
      points = {{0, 0}, {1, 1}},
      stops = {
        {0, primary},
        {1, surface},
      },
    }
    local radial = {
      type = "radial",
      points = {{0.5, 0.5}, {1, 0.5}},
      stops = {{0, primary}, {1, surface}},
    }
    canvas.rect(8, 8, ctx.area.width - 16, 24, gradient, 6)
    canvas.circle(28, 64, 12, primary, surface, 2)
    canvas.ellipse(96, 64, 30, 18, radial, primary, 2)
    canvas.polyline({
      {0, 96, primary[1], primary[2], primary[3], primary[4]},
      {ctx.area.width * 0.5, 80, primary[1], primary[2], primary[3], primary[4]},
      {ctx.area.width, 96, primary[1], primary[2], primary[3], primary[4]},
    }, 3)
  end,
}
~~~

Gradient points are normalized to the shape bounds: (0, 0) is top-left and
(1, 1) is bottom-right. Linear gradients use start and end points; radial
gradients use a center and radius point. Gradient stops are position/color
pairs in nondecreasing order. Rectangle corner radius is optional and precedes
stroke arguments. See the installed examples for complete scripts.

Arc turns start at the rightmost point and increase clockwise: 0.25 is bottom,
0.5 is left, and 0.75 is top. The sweep is from zero to one full turn. Polygon
vertices are local to the render area and must define a non-degenerate convex
shape with 3..64 points. Layer translations use logical units. Their clip stays
fixed while child drawing moves, defaults to the complete render area, and an
optional clip must fit fully inside that area. Layer scopes may nest 16 deep;
every successful render must balance each push_layer with pop_layer.

Paths use logical coordinates local to the render area. Each segment is a Lua
table with `type` set to `move`, `line`, `quadratic`, `cubic`, or `close`. Move
and line records use `x` and `y`; quadratic records use `cx`, `cy`, `x`, and
`y`; cubic records use `c1x`, `c1y`, `c2x`, `c2y`, `x`, and `y`. A path has
2..128 segments, at least one drawable contour, and all supplied control and
endpoint coordinates must fit the area. Fill closes open contours. Options may
contain `fill` and/or `stroke` RGBA arrays; strokes require `stroke_width` in
(0, 4096]. `fill_rule` is `nonzero` (default) or `evenodd`; `join` is `miter`
(default), `bevel`, or `round`; `cap` is `butt` (default), `square`, or
`round`; and `miter_limit` is 1..10 (default 4). Curve flattening, intersections,
and output triangles have renderer-side bounds, so overly complex paths fail
frame submission with a diagnostic instead of consuming unbounded work. See
`examples/paths.lua` for a complete script.

A script may declare bar_count = 0..1024 in its returned table to request
spectrum bars from the host. Zero means it does not use spectrum data. The host
remains responsible for supplying any requested data under ctx.data. The
library does not depend on plainroot-audio or plainroot-audio-visualizer.

Each Lua state has configurable memory, instruction, and emitted-command
limits, with hard ceilings of 64 MiB, 10 million instructions per call, and
65,536 commands per call. Source files are capped at 1 MiB. Lua scripts do not
receive file, process, package, debug, or random APIs. The host passes a source
path to the loader, which reads it through plainroot-core's bounded filesystem
API.

Loading a replacement script constructs and validates a candidate Lua state
before replacing the active script. A failed replacement leaves the current
script usable. The library does not watch files or choose when reload happens;
a host can use plainroot-core's file watcher, debounce changes, and load the
replacement at a frame boundary. Reload diagnostics are returned to the host.

Coordinates use logical units local to the supplied area, begin at the
upper-left, and increase downward. Every emitted command is clipped to that
area. Theme colors are RGBA arrays under ctx.theme.colors. The current semantic
roles include primary, on_primary, surface_container_low, surface_container,
surface, surface_variant, on_surface, and on_surface_variant, alongside
compatibility aliases canvas, text_primary, text_secondary, accent, on_accent,
focus, and danger. The primary and accent values match; on_primary and
on_accent also match. Host-defined nested values are available under ctx.data.

The optional `plainroot-toolkit-lua-canvas` adapter connects a Canvas view to
plainroot-ui's custom-widget render callback. It passes current widget bounds,
theme, monotonic time, output scale, frame index, and caller-owned data without
retaining the UI command list. It is a separate toolkit library and does not
make `plainroot-toolkit` core depend on Lua or Canvas. The host remains
responsible for source watching, debounce, data updates, and redraw requests.
The adapter supports transactional source replacement and is paired with a
standalone toolkit demo; see the Canvas Lua roadmap in plainroot-docs for the
integration boundary and remaining work.

The packaged examples include bars.lua, which reads ctx.data.bars,
digital-clock.lua, which uses the host's monotonic ctx.time,
layers-and-shapes.lua, and paths.lua. They are installed under
share/plainroot-canvas-lua/examples.

## Build

~~~sh
meson setup builddir --prefix=/usr/local \
  --pkg-config-path=/path/to/plainroot-render/build/meson-uninstalled:/path/to/plainroot-core/build/meson-uninstalled
meson compile -C builddir
meson test -C builddir --print-errorlogs
meson install -C builddir
~~~

The contract test exercises the public C API, all packaged examples,
render-command ownership, malformed and rejected replacement scripts,
context validation, and the source, memory, instruction, and command limits.

Consumers use the installed plainroot-canvas-lua pkg-config module and
the public C header at plainroot/canvas_lua/canvas.h.

## License

Copyright © 2026 Alexei Nasra. This project is licensed under the GNU Lesser
General Public License, version 3 or any later version. See LICENSE and COPYING.
