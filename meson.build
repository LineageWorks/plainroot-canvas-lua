project(
  'plainroot-canvas-lua',
  'cpp',
  version: '0.3.0',
  license: 'LGPL-3.0-or-later',
  license_files: ['LICENSE', 'COPYING'],
  meson_version: '>= 1.3.0',
  default_options: [
    'warning_level=3',
    'cpp_std=c++23',
    'default_library=shared',
  ],
)

lua_dep = dependency(
  'lua5.5', 'lua55', 'lua-5.5', 'lua', 'lua5.4', 'lua54', 'lua-5.4',
  version: ['>= 5.4', '< 5.6'],
  method: 'pkg-config',
)
render_dep = dependency('plainroot-render', version: '>= 0.8.0')
core_dep = dependency('plainroot-core', version: '>= 0.3.0')

canvas_lua_library = library(
  'plainroot-canvas-lua',
  'src/canvas_lua.cpp',
  'src/path_lua.cpp',
  'src/lua_context.cpp',
  dependencies: [lua_dep, render_dep, core_dep],
  include_directories: include_directories('include'),
  cpp_args: ['-DPLAINROOT_CANVAS_LUA_BUILD', '-fvisibility-inlines-hidden'],
  version: meson.project_version(),
  soversion: '0',
  gnu_symbol_visibility: 'hidden',
  install: true,
)

install_headers('include/plainroot/canvas_lua/canvas.h',
  subdir: 'plainroot/canvas_lua')
install_data(
  'examples/bars.lua',
  'examples/digital-clock.lua',
  'examples/layers-and-shapes.lua',
  'examples/paths.lua',
  'examples/transforms.lua',
  install_dir: get_option('datadir') / 'plainroot-canvas-lua' / 'examples')

canvas_lua_contract_tests = executable(
  'plainroot-canvas-lua-contract-tests',
  'tests/contract_tests.cpp',
  dependencies: [render_dep],
  link_with: canvas_lua_library,
  include_directories: include_directories('include'),
  cpp_args: ['-DPLAINROOT_CANVAS_LUA_SOURCE_DIR="' + meson.current_source_dir() + '"'],
  build_by_default: get_option('build_tests'),
)
test('canvas-lua-contract', canvas_lua_contract_tests, timeout: 60)

pkg = import('pkgconfig')
pkg.generate(
  canvas_lua_library,
  name: 'plainroot-canvas-lua',
  description: 'Bounded Lua 2D canvas scripting for PlainrootDE',
  version: meson.project_version(),
  subdirs: '.',
  requires: ['plainroot-render >= 0.8.0', 'plainroot-core >= 0.3.0'],
  requires_private: [lua_dep],
)
