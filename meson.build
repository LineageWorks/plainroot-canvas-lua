project(
  'lattice-canvas-lua',
  'cpp',
  version: '0.2.0',
  license: 'LGPL-3.0-or-later',
  license_files: ['LICENSE', 'COPYING'],
  meson_version: '>= 1.3.0',
  default_options: [
    'warning_level=3',
    'cpp_std=c++23',
    'default_library=shared',
  ],
)

lua_dep = dependency('lua', version: ['>= 5.4', '< 5.5'])
render_dep = dependency('lattice-render', version: '>= 0.3.0')

canvas_lua_library = library(
  'lattice-canvas-lua',
  'src/canvas_lua.cpp',
  'src/lua_context.cpp',
  dependencies: [lua_dep, render_dep],
  include_directories: include_directories('include'),
  cpp_args: ['-DLATTICE_CANVAS_LUA_BUILD', '-fvisibility-inlines-hidden'],
  version: meson.project_version(),
  soversion: '0',
  gnu_symbol_visibility: 'hidden',
  install: true,
)

install_headers('include/lattice/canvas_lua/canvas.h',
  subdir: 'lattice/canvas_lua')
install_data(
  'examples/bars.lua',
  'examples/digital-clock.lua',
  install_dir: get_option('datadir') / 'lattice-canvas-lua' / 'examples')

pkg = import('pkgconfig')
pkg.generate(
  canvas_lua_library,
  name: 'lattice-canvas-lua',
  description: 'Bounded Lua 2D canvas scripting for LatticeDesktop',
  version: meson.project_version(),
  subdirs: '.',
  requires: ['lattice-render >= 0.3.0'],
  requires_private: ['lua >= 5.4', 'lua < 5.5'],
)
