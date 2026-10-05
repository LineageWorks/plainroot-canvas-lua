# lattice-canvas-lua

`lattice-canvas-lua` hosts Lua 5.4 view scripts and records their drawing into
`lattice-render` command lists. The host supplies the logical render area,
scale, semantic theme colors, time, and an arbitrary read-only data tree. The
library does not access audio, UI, Wayland, or Vulkan APIs directly.

Scripts return a table with `api_version = 1` and a `render(ctx, canvas)`
function. The first canvas API includes filled and rounded rectangles:

```lua
return {
  api_version = 1,
  render = function(ctx, canvas)
    local accent = ctx.theme.colors.accent
    canvas.rect(8, 8, ctx.area.width - 16, 24, accent, 6)
  end,
}
```

Lua states have configurable memory, instruction, and emitted-command limits,
with hard library ceilings of 64 MiB, 10 million instructions per call, and
65,536 commands per call. Scripts are capped at 1 MiB. File, process, package,
debug, and random APIs are not exposed. A changed file can be loaded at a frame
boundary, and a failed replacement leaves the last working script active.

Coordinates are local to the supplied area, use logical units, start at the
top-left, and increase downward. `ctx.theme.colors` exposes RGBA arrays for the semantic roles
`canvas`, `surface`, `surface_variant`, `text_primary`, `text_secondary`,
`accent`, `on_accent`, `focus`, and `danger`. Host-defined data is available
under `ctx.data`; audio consumers can pass normalized visualizer snapshots
there without making this library depend on audio capture or analysis.
`examples/bars.lua` demonstrates the expected `ctx.data.bars` input shape and
is installed under `share/lattice-canvas-lua/examples` for reference.

## Build

```sh
meson setup builddir --prefix=/usr/local \
  -Dpkg_config_path=/path/to/lattice-render/build/meson-uninstalled
meson compile -C builddir
meson install -C builddir
```

Consumers use the installed `lattice-canvas-lua` pkg-config module and
`<lattice/canvas_lua/canvas.h>` C API.

## License

Copyright © 2026 Alexei Nasra. This project is licensed under the GNU Lesser General Public License, version 3 or any later version. See [LICENSE](LICENSE) and [COPYING](COPYING).
