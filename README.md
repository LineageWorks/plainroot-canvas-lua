# plainroot-canvas-lua

`plainroot-canvas-lua` hosts Lua 5.4 view scripts and records their drawing into
`plainroot-render` command lists. The host supplies the logical render area,
scale, semantic theme colors, time, and an arbitrary read-only data tree. The
library does not access audio, UI, Wayland, or Vulkan APIs directly.

Scripts return a table with `api_version = 1` and a `render(ctx, canvas)`
function. The canvas API includes filled rectangles, circles, and ellipses with
independent fill and stroke paints. A paint can be a solid RGBA array, a linear
gradient, or a radial gradient. Gradients support two to four color stops.
Their points use normalized shape coordinates: `(0, 0)` is the top-left and
`(1, 1)` is the bottom-right. Linear gradients use start and end points; radial
gradients use center and radius points. Set stroke width to `0` to disable the
stroke. Rectangles keep their optional corner radius before stroke arguments:

```lua
return {
  api_version = 1,
  render = function(ctx, canvas)
    local primary = ctx.theme.colors.primary
    local container = ctx.theme.colors.surface_container_low
    local fill = {
      type = "linear",
      points = {{0, 0}, {1, 1}},
      stops = {
        {0, {0.1, 0.4, 0.9, 1}},
        {0.5, primary},
        {1, {0.9, 0.2, 0.5, 1}},
      },
    }
    local stroke = {
      type = "radial",
      points = {{0.5, 0.5}, {1, 0.5}},
      stops = {{0, container}, {1, primary}},
    }
    canvas.rect(8, 8, ctx.area.width - 16, 40, fill, 6, stroke, 2)
    canvas.circle(32, 80, 18, fill, stroke, 2)
    canvas.ellipse(96, 80, 30, 18, primary, stroke, 2)
  end,
}
```

`rect` accepts `x, y, width, height, fill, [radius], [stroke, stroke_width]`.
When omitting the radius, pass the stroke pair directly after the fill. `circle`
and `ellipse` accept stroke paint and width after their fill paint. Gradient
stops are `{position, color}` pairs, with positions from `0` to `1` in
nondecreasing order. Line and curve calls take a solid color and optional
thickness.

Lua states have configurable memory, instruction, and emitted-command limits,
with hard library ceilings of 64 MiB, 10 million instructions per call, and
65,536 commands per call. Scripts are capped at 1 MiB. File, process, package,
debug, and random APIs are not exposed. A changed file can be loaded at a frame
boundary, and a failed replacement leaves the last working script active.

Coordinates are local to the supplied area, use logical units, start at the
top-left, and increase downward. `ctx.theme.colors` exposes RGBA arrays for the semantic roles
`primary`, `on_primary`, `surface_container_low`, `surface_container`,
`surface`, `surface_variant`, `on_surface`, and `on_surface_variant`, alongside
the compatibility aliases `canvas`, `text_primary`, `text_secondary`,
`accent`, `on_accent`, `focus`, and `danger` (`primary` and `accent` share the
same value; so do `on_primary` and `on_accent`). Host-defined data is available
under `ctx.data`; audio consumers can pass normalized visualizer snapshots
there without making this library depend on audio capture or analysis.
`examples/bars.lua` demonstrates the expected `ctx.data.bars` input shape.
`examples/digital-clock.lua` draws a seven-segment clock using the host's
monotonic `ctx.time` value. Both examples are installed under
`share/plainroot-canvas-lua/examples` for reference.

## Build

```sh
meson setup builddir --prefix=/usr/local \
  -Dpkg_config_path=/path/to/plainroot-render/build/meson-uninstalled
meson compile -C builddir
meson install -C builddir
```

Consumers use the installed `plainroot-canvas-lua` pkg-config module and
`<plainroot/canvas_lua/canvas.h>` C API.

## License

Copyright © 2026 Alexei Nasra. This project is licensed under the GNU Lesser General Public License, version 3 or any later version. See [LICENSE](LICENSE) and [COPYING](COPYING).
