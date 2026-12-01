#include <plainroot/canvas_lua/canvas.h>
#include <plainroot/render/text.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef PLAINROOT_CANVAS_LUA_SOURCE_DIR
#error "PLAINROOT_CANVAS_LUA_SOURCE_DIR must point to the source tree"
#endif

namespace {

int failures = 0;

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,             \
                   #condition);                                                \
      ++failures;                                                              \
    }                                                                          \
  } while (false)

struct ViewDeleter {
  void operator()(plainroot_canvas_lua_view *value) const {
    plainroot_canvas_lua_view_destroy(value);
  }
};
using View = std::unique_ptr<plainroot_canvas_lua_view, ViewDeleter>;

struct CommandListDeleter {
  void operator()(plainroot_render_command_list_v2 *value) const {
    plainroot_render_command_list_v2_destroy(value);
  }
};
using CommandList =
    std::unique_ptr<plainroot_render_command_list_v2, CommandListDeleter>;

struct TextContextDeleter {
  void operator()(plainroot_render_text_context *value) const {
    plainroot_render_text_context_destroy(value);
  }
};
using TextContext =
    std::unique_ptr<plainroot_render_text_context, TextContextDeleter>;

struct TextLayoutDeleter {
  void operator()(plainroot_render_text_layout *value) const {
    plainroot_render_text_layout_destroy(value);
  }
};
using TextLayout =
    std::unique_ptr<plainroot_render_text_layout, TextLayoutDeleter>;

struct TempDirectory {
  std::filesystem::path path;

  TempDirectory() {
    std::string pattern = "/tmp/plainroot-canvas-lua-test-XXXXXX";
    std::vector<char> writable(pattern.begin(), pattern.end());
    writable.push_back('\0');
    char *result = ::mkdtemp(writable.data());
    if (result != nullptr)
      path = result;
  }

  ~TempDirectory() {
    if (!path.empty()) {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  }
};

std::filesystem::path source_file(std::string_view name) {
  return std::filesystem::path(PLAINROOT_CANVAS_LUA_SOURCE_DIR) / name;
}

bool write_script(const std::filesystem::path &path, std::string_view script) {
  std::ofstream output(path, std::ios::binary);
  output.write(script.data(), static_cast<std::streamsize>(script.size()));
  return output.good();
}

View create_view(const plainroot_canvas_lua_options_v1 *options = nullptr) {
  plainroot_canvas_lua_options_v1 defaults{};
  if (options == nullptr) {
    CHECK(plainroot_canvas_lua_options_default_v1(&defaults) ==
          PLAINROOT_CANVAS_LUA_RESULT_OK);
    options = &defaults;
  }
  return View(plainroot_canvas_lua_view_create_v1(options));
}

CommandList create_commands() {
  return CommandList(plainroot_render_command_list_v2_create());
}

std::vector<char> load_test_font() {
  std::array<std::string, 3> paths{
      std::getenv("PLAINROOT_RENDER_TEST_FONT") == nullptr
          ? ""
          : std::getenv("PLAINROOT_RENDER_TEST_FONT"),
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf"};
  for (const auto &path : paths) {
    if (path.empty())
      continue;
    std::ifstream input(path, std::ios::binary);
    if (!input)
      continue;
    std::vector<char> bytes{std::istreambuf_iterator<char>(input),
                            std::istreambuf_iterator<char>()};
    if (!bytes.empty())
      return bytes;
  }
  return {};
}

TextLayout create_test_layout(plainroot_render_text_context *context) {
  constexpr char text[] = "Canvas";
  plainroot_render_text_layout_options_v1 options{};
  options.struct_size = sizeof(options);
  options.utf8 = text;
  options.utf8_length = sizeof(text) - 1;
  options.font_size = 16.0F;
  options.direction = PLAINROOT_RENDER_TEXT_LTR;
  options.language = "en";
  return TextLayout(plainroot_render_text_layout_create_v1(context, &options));
}

plainroot_canvas_lua_context_v1 make_context(float width = 160.0F,
                                             float height = 100.0F) {
  plainroot_canvas_lua_context_v1 context{};
  context.struct_size = sizeof(context);
  context.area.struct_size = sizeof(context.area);
  context.area.x = 11.0F;
  context.area.y = 13.0F;
  context.area.width = width;
  context.area.height = height;
  context.area.scale = 1.0F;
  context.theme.struct_size = sizeof(context.theme);
  for (uint32_t index = 0; index < PLAINROOT_CANVAS_LUA_THEME_COLOR_COUNT;
       ++index) {
    context.theme.colors[index][0] = 0.1F * static_cast<float>(index + 1);
    context.theme.colors[index][1] = 0.25F;
    context.theme.colors[index][2] = 0.5F;
    context.theme.colors[index][3] = 1.0F;
  }
  context.time_seconds = 3661.0;
  context.delta_seconds = 1.0 / 60.0;
  context.frame_index = 12;
  return context;
}

plainroot_canvas_lua_result_v1 load(plainroot_canvas_lua_view *view,
                                    const std::filesystem::path &path,
                                    char *error, size_t error_size) {
  return plainroot_canvas_lua_view_load_v1(view, path.c_str(), error,
                                           error_size);
}

plainroot_canvas_lua_result_v1
render(plainroot_canvas_lua_view *view,
       const plainroot_canvas_lua_context_v1 &context,
       plainroot_render_command_list_v2 *commands, char *error,
       size_t error_size) {
  return plainroot_canvas_lua_view_render_v1(view, &context, commands, error,
                                             error_size);
}

plainroot_render_command_v2
get_command(const plainroot_render_command_list_v2 *commands, size_t index) {
  plainroot_render_command_v2 command{};
  command.struct_size = sizeof(command);
  const int found =
      plainroot_render_command_list_v2_get(commands, index, &command);
  CHECK(found != 0);
  return command;
}

void test_public_api_and_errors(const TempDirectory &temp) {
  CHECK(plainroot_canvas_lua_abi_version() == PLAINROOT_CANVAS_LUA_ABI_VERSION);
  CHECK(plainroot_canvas_lua_options_default_v1(nullptr) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);

  plainroot_canvas_lua_options_v1 options{};
  CHECK(plainroot_canvas_lua_options_default_v1(&options) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(options.struct_size == sizeof(options));
  CHECK(options.max_memory_bytes != 0);
  CHECK(options.max_instructions_per_call != 0);
  CHECK(options.max_commands_per_call != 0);

  auto too_many_commands = options;
  too_many_commands.max_commands_per_call = 65'537;
  CHECK(plainroot_canvas_lua_view_create_v1(&too_many_commands) == nullptr);

  auto view = create_view(&options);
  CHECK(view != nullptr);
  uint32_t bar_count = 0;
  CHECK(plainroot_canvas_lua_view_get_bar_count_v1(view.get(), &bar_count) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);
  CHECK(plainroot_canvas_lua_view_get_bar_count_v1(nullptr, &bar_count) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);

  char error[256]{};
  CHECK(load(view.get(), temp.path / "missing.lua", error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(error[0] != '\0');

  const auto malformed = temp.path / "malformed.lua";
  CHECK(write_script(malformed,
                     "return { api_version = 9, render = function() end }"));
  error[0] = '\0';
  CHECK(load(view.get(), malformed, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(error[0] != '\0');

  auto invalid_context = make_context();
  invalid_context.area.width = 0.0F;
  auto commands = create_commands();
  CHECK(commands != nullptr);
  CHECK(render(view.get(), invalid_context, commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 0);

  CHECK(render(nullptr, make_context(), commands.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);
  CHECK(render(view.get(), make_context(), nullptr, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);
}

void test_packaged_examples(const TempDirectory &temp) {
  std::array<plainroot_canvas_lua_value_v1, 2> levels{};
  for (auto &level : levels) {
    level.struct_size = sizeof(level);
    level.type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER;
  }
  levels[0].number_value = 0.5;
  levels[1].number_value = 1.0;
  plainroot_canvas_lua_value_v1 bars{};
  bars.struct_size = sizeof(bars);
  bars.type = PLAINROOT_CANVAS_LUA_VALUE_ARRAY;
  bars.name = "bars";
  bars.name_length = 4;
  bars.children = levels.data();
  bars.child_count = static_cast<uint32_t>(levels.size());

  auto view = create_view();
  CHECK(view != nullptr);
  char error[256]{};
  CHECK(load(view.get(), source_file("examples/bars.lua"), error,
             sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  uint32_t bar_count = 99;
  CHECK(plainroot_canvas_lua_view_get_bar_count_v1(view.get(), &bar_count) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(bar_count == 0);

  auto context = make_context(100.0F, 50.0F);
  context.area.x = 10.0F;
  context.area.y = 20.0F;
  context.data = &bars;
  context.data_count = 1;
  auto bars_commands = create_commands();
  CHECK(render(view.get(), context, bars_commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(error[0] == '\0');
  CHECK(plainroot_render_command_list_v2_count(bars_commands.get()) == 2);
  const auto first_bar = get_command(bars_commands.get(), 0);
  CHECK(first_bar.base.type == PLAINROOT_RENDER_COMMAND_RECTANGLE);
  CHECK(std::abs(first_bar.base.x - 10.0F) < 0.001F);
  CHECK(std::abs(first_bar.base.y - 49.5F) < 0.001F);
  CHECK(first_bar.base.has_clip == 1);
  CHECK(first_bar.base.clip_x == 10.0F);
  CHECK(first_bar.base.clip_y == 20.0F);
  CHECK(first_bar.base.clip_width == 100.0F);
  CHECK(first_bar.base.clip_height == 50.0F);
  CHECK(std::abs(first_bar.base.color[0] - context.theme.colors[5][0]) <
        0.001F);

  CHECK(load(view.get(), source_file("examples/digital-clock.lua"), error,
             sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  context.data = nullptr;
  context.data_count = 0;
  auto clock_first = create_commands();
  auto clock_second = create_commands();
  CHECK(render(view.get(), context, clock_first.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(render(view.get(), context, clock_second.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  const size_t clock_count =
      plainroot_render_command_list_v2_count(clock_first.get());
  CHECK(clock_count > 10);
  CHECK(clock_count ==
        plainroot_render_command_list_v2_count(clock_second.get()));
  for (size_t index = 0; index < clock_count; ++index) {
    const auto left = get_command(clock_first.get(), index);
    const auto right = get_command(clock_second.get(), index);
    CHECK(plainroot_render_command_v2_equal(&left, &right) != 0);
    CHECK(left.base.has_clip == 1);
    CHECK(left.base.clip_x == context.area.x);
    CHECK(left.base.clip_y == context.area.y);
  }
  CHECK(clock_count > 0);
  const auto clock_face = get_command(clock_first.get(), 0);
  CHECK(clock_face.base.type == PLAINROOT_RENDER_COMMAND_RECTANGLE);
  CHECK(clock_face.base.corner_radius > 0.0F);

  CHECK(load(view.get(), source_file("examples/layers-and-shapes.lua"), error,
             sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto drawing_commands = create_commands();
  const auto drawing_result =
      render(view.get(), context, drawing_commands.get(), error, sizeof(error));
  if (drawing_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "packaged drawing example failed: %s\n", error);
  CHECK(drawing_result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  if (drawing_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    return;
  CHECK(plainroot_render_command_list_v2_validate(drawing_commands.get()) != 0);
  bool saw_arc = false;
  bool saw_polygon = false;
  for (size_t index = 0;
       index < plainroot_render_command_list_v2_count(drawing_commands.get());
       ++index) {
    const auto command = get_command(drawing_commands.get(), index);
    saw_arc |= command.base.type == PLAINROOT_RENDER_COMMAND_ARC;
    saw_polygon |= command.base.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON;
  }
  CHECK(saw_arc);
  CHECK(saw_polygon);

  CHECK(load(view.get(), source_file("examples/paths.lua"), error,
             sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto path_commands = create_commands();
  const auto path_result =
      render(view.get(), context, path_commands.get(), error, sizeof(error));
  if (path_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "packaged paths example failed: %s\n", error);
  CHECK(path_result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  bool saw_path_fill = false;
  bool saw_path_stroke = false;
  for (size_t index = 0;
       index < plainroot_render_command_list_v2_count(path_commands.get());
       ++index) {
    const auto command = get_command(path_commands.get(), index);
    saw_path_fill |= command.base.type == PLAINROOT_RENDER_COMMAND_PATH_FILL;
    saw_path_stroke |= command.base.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE;
  }
  CHECK(saw_path_fill);
  CHECK(saw_path_stroke);

  CHECK(load(view.get(), source_file("examples/transforms.lua"), error,
             sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto transform_commands = create_commands();
  const auto transform_result = render(view.get(), context,
                                       transform_commands.get(), error,
                                       sizeof(error));
  if (transform_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "packaged transforms example failed: %s\n", error);
  CHECK(transform_result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  bool saw_transform_push = false;
  bool saw_transform_pop = false;
  for (size_t index = 0;
       index < plainroot_render_command_list_v2_count(transform_commands.get());
       ++index) {
    const auto command = get_command(transform_commands.get(), index);
    saw_transform_push |=
        command.base.type == PLAINROOT_RENDER_COMMAND_PUSH_TRANSFORM;
    saw_transform_pop |=
        command.base.type == PLAINROOT_RENDER_COMMAND_POP_TRANSFORM;
  }
  CHECK(saw_transform_push);
  CHECK(saw_transform_pop);

  (void)temp;
}

void test_drawing_surface_and_payload_lifetime(const TempDirectory &temp) {
  const auto script = temp.path / "shapes.lua";
  CHECK(write_script(script, R"lua(
local red = {1, 0, 0, 1}
local blue = {0, 0, 1, 1}
local gradient = {
  type = "linear",
  points = {{0, 0}, {1, 1}},
  stops = {{0, red}, {1, blue}},
}
return {
  api_version = 1,
  bar_count = 7,
  render = function(ctx, canvas)
    canvas.rect(1, 2, 30, 20, gradient, 4, blue, 2)
    canvas.circle(50, 30, 12, red, blue, 2)
    canvas.ellipse(80, 30, 14, 8, red)
    canvas.line(0, 60, 20, 60, red, 3)
    canvas.curve(1, 70, 10, 60, 20, 80, 30, 70, blue, 3)
    canvas.polyline({
      {2, 90, 1, 0, 0, 1},
      {20, 85, 0, 1, 0, 1},
      {40, 90, 0, 0, 1, 1},
    }, 2)
  end,
}
)lua"));

  auto view = create_view();
  CHECK(view != nullptr);
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  uint32_t requested_bars = 0;
  CHECK(plainroot_canvas_lua_view_get_bar_count_v1(
            view.get(), &requested_bars) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(requested_bars == 7);

  auto commands = create_commands();
  const auto render_result =
      render(view.get(), make_context(), commands.get(), error, sizeof(error));
  if (render_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "drawing surface render failed: %s\n", error);
  CHECK(render_result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  if (render_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    return;
  CHECK(plainroot_render_command_list_v2_validate(commands.get()) != 0);
  const size_t count = plainroot_render_command_list_v2_count(commands.get());
  CHECK(count > 10);
  bool saw_gradient_rectangle = false;
  bool saw_ellipse = false;
  bool saw_polyline = false;
  size_t polyline_index = 0;
  for (size_t index = 0; index < count; ++index) {
    const auto command = get_command(commands.get(), index);
    CHECK(command.base.has_clip == 1);
    CHECK(command.base.clip_x == 11.0F);
    CHECK(command.base.clip_y == 13.0F);
    CHECK(command.base.clip_width == 160.0F);
    CHECK(command.base.clip_height == 100.0F);
    if (command.base.type == PLAINROOT_RENDER_COMMAND_GRADIENT_RECTANGLE) {
      saw_gradient_rectangle = true;
      CHECK(command.base.spectrum_count == 10);
    }
    if (command.base.type == PLAINROOT_RENDER_COMMAND_ELLIPSE)
      saw_ellipse = true;
    if (command.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE) {
      saw_polyline = true;
      polyline_index = index;
      CHECK(command.base.spectrum_count == 18);
      CHECK(command.base.spectrum != nullptr);
      CHECK(command.base.bar_count == 3);
      CHECK(command.base.spectrum[0] == 2.0);
      CHECK(command.base.spectrum[1] == 90.0);
      CHECK(command.base.spectrum[6] == 20.0);
    }
  }
  CHECK(saw_gradient_rectangle);
  CHECK(saw_ellipse);
  CHECK(saw_polyline);

  // Render-command payloads are owned by the destination list, not by Lua's
  // staging list or the view that produced them.
  view.reset();
  if (saw_polyline) {
    const auto copied_polyline = get_command(commands.get(), polyline_index);
    CHECK(copied_polyline.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE);
    CHECK(copied_polyline.base.spectrum_count == 18);
    CHECK(copied_polyline.base.spectrum[12] == 40.0);
  }
}

void test_smooth_polyline(const TempDirectory &temp) {
  const auto script = temp.path / "smooth-polyline.lua";
  CHECK(write_script(script, R"lua(
return {api_version=1, render=function(ctx, canvas)
  local points = {0, 100, 40, 100, 80, 0}
  local subdivisions = ctx.area.width > 100 and 2 or 2048
  canvas.smooth_polyline(points, 3, {0.25, 0.5, 1, 1}, subdivisions)
end}
)lua"));
  auto view = create_view();
  CHECK(view != nullptr);
  if (!view) return;
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);

  auto commands = create_commands();
  CHECK(render(view.get(), make_context(), commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 1);
  const auto command = get_command(commands.get(), 0);
  CHECK(command.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE);
  CHECK(command.base.corner_radius == 3.0F);
  CHECK(command.base.has_clip == 1);
  CHECK(command.base.clip_x == 11.0F);
  CHECK(command.base.clip_y == 13.0F);
  CHECK(command.base.bar_count == 5);
  CHECK(command.base.spectrum_count == 30);
  if (command.base.spectrum_count == 30) {
    const auto* points = command.base.spectrum;
    CHECK(points[0] == 0.0 && points[1] == 100.0);
    CHECK(points[6] == 17.5 && points[7] == 100.0);
    CHECK(points[12] == 40.0 && points[13] == 100.0);
    CHECK(points[18] == 62.5 && points[19] == 50.0);
    CHECK(points[24] == 80.0 && points[25] == 0.0);
    for (size_t offset = 0; offset < command.base.spectrum_count; offset += 6)
      CHECK(points[offset + 2] == 0.25 && points[offset + 3] == 0.5 &&
            points[offset + 4] == 1.0 && points[offset + 5] == 1.0);
  }

  plainroot_render_command_list_v2_clear(commands.get());
  CHECK(render(view.get(), make_context(100.0F), commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(std::string_view(error).find("4096") != std::string_view::npos);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 0);
}

void test_smooth_plot(const TempDirectory &temp) {
  const auto script = temp.path / "smooth-plot.lua";
  CHECK(write_script(script, R"lua(
return {api_version=1, render=function(ctx, canvas)
  canvas.smooth_plot({2, 0.2, 0, -0.2, -2}, 3, {1, 0, 1, 1}, 2, 3, 50, 40)
end}
)lua"));
  auto view = create_view();
  CHECK(view != nullptr);
  if (!view) return;
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto commands = create_commands();
  CHECK(render(view.get(), make_context(), commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 1);
  const auto command = get_command(commands.get(), 0);
  CHECK(command.base.type == PLAINROOT_RENDER_COMMAND_POLYLINE);
  CHECK(command.base.spectrum_count == 30);
  if (command.base.spectrum_count == 30) {
    const auto* points = command.base.spectrum;
    CHECK(points[0] == 0.0 && points[1] == 10.0);
    CHECK(points[12] == 80.0 && points[13] == 50.0);
    CHECK(points[24] == 160.0 && points[25] == 90.0);
  }

  plainroot_render_command_list_v2_clear(commands.get());
  CHECK(render(view.get(), make_context(160.0F, 80.0F), commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 0);
}

void test_phase4_existing_render_commands(const TempDirectory &temp) {
  const auto script = temp.path / "extended-shapes.lua";
  CHECK(write_script(script, R"lua(
local red = {1, 0, 0, 1}
local blue = {0, 0, 1, 1}
return {api_version=1, render=function(ctx, canvas)
  canvas.arc(40, 40, 12, 0.75, 0.25, red, 4)
  canvas.polygon({{20, 20}, {40, 20}, {30, 40}}, blue)
  canvas.push_layer(3, 4, 0.5, {x=4, y=5, width=20, height=20})
  canvas.rect(2, 2, 8, 8, red)
  canvas.push_layer(-2, 1, 0.25)
  canvas.rect(12, 12, 8, 8, blue)
  canvas.pop_layer()
  canvas.pop_layer()
end}
)lua"));

  auto view = create_view();
  CHECK(view != nullptr);
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto commands = create_commands();
  const auto context = make_context();
  const auto result =
      render(view.get(), context, commands.get(), error, sizeof(error));
  if (result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "extended drawing render failed: %s\n", error);
  CHECK(result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  if (result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    return;
  CHECK(plainroot_render_command_list_v2_validate(commands.get()) != 0);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 8);

  const auto arc = get_command(commands.get(), 0);
  CHECK(arc.base.type == PLAINROOT_RENDER_COMMAND_ARC);
  CHECK(arc.base.x == 39.0F);
  CHECK(arc.base.y == 41.0F);
  CHECK(arc.base.corner_radius == 4.0F);
  CHECK(arc.uv[0] == 0.75F);
  CHECK(arc.uv[1] == 0.25F);
  CHECK(arc.base.has_clip == 1);
  CHECK(arc.base.clip_x == context.area.x);

  const auto polygon = get_command(commands.get(), 1);
  CHECK(polygon.base.type == PLAINROOT_RENDER_COMMAND_CONVEX_POLYGON);
  CHECK(polygon.base.bar_count == 3);
  CHECK(polygon.base.spectrum_count == 6);
  CHECK(polygon.base.spectrum[0] == context.area.x + 20.0);
  CHECK(polygon.base.spectrum[1] == context.area.y + 20.0);
  const auto pushed = get_command(commands.get(), 2);
  CHECK(pushed.base.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER);
  CHECK(pushed.base.x == 3.0F);
  CHECK(pushed.base.y == 4.0F);
  CHECK(pushed.base.color[3] == 0.5F);
  CHECK(pushed.base.clip_x == context.area.x + 4.0F);
  CHECK(pushed.base.clip_y == context.area.y + 5.0F);
  CHECK(pushed.base.clip_width == 20.0F);
  const auto nested = get_command(commands.get(), 4);
  CHECK(nested.base.type == PLAINROOT_RENDER_COMMAND_PUSH_LAYER);
  CHECK(nested.base.clip_x == context.area.x);
  CHECK(nested.base.clip_y == context.area.y);
  CHECK(get_command(commands.get(), 6).base.type ==
        PLAINROOT_RENDER_COMMAND_POP_LAYER);
  CHECK(get_command(commands.get(), 7).base.type ==
        PLAINROOT_RENDER_COMMAND_POP_LAYER);

  // Polygon payload storage belongs to the output command list.
  view.reset();
  CHECK(get_command(commands.get(), 1).base.spectrum[4] ==
        context.area.x + 30.0);

  const auto expect_render_error = [&](std::string_view name,
                                       std::string_view source) {
    const auto invalid = temp.path / std::string(name);
    CHECK(write_script(invalid, source));
    auto invalid_view = create_view();
    CHECK(load(invalid_view.get(), invalid, error, sizeof(error)) ==
          PLAINROOT_CANVAS_LUA_RESULT_OK);
    auto empty = create_commands();
    const auto result = render(invalid_view.get(), make_context(), empty.get(),
                               error, sizeof(error));
    CHECK(result == PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR ||
          result == PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
    CHECK(plainroot_render_command_list_v2_count(empty.get()) == 0);
  };

  expect_render_error("concave-polygon.lua", R"lua(
return {api_version=1, render=function(ctx,c)
  c.polygon({{0,0},{40,0},{15,10},{40,40},{0,40}}, {1,1,1,1})
end}
)lua");
  expect_render_error("unbalanced-layer.lua", R"lua(
return {api_version=1, render=function(ctx,c) c.push_layer(0,0,1) end}
)lua");
  expect_render_error("layer-underflow.lua", R"lua(
return {api_version=1, render=function(ctx,c) c.pop_layer() end}
)lua");
  expect_render_error("layer-overflow.lua", R"lua(
return {api_version=1, render=function(ctx,c)
  for i=1,17 do c.push_layer(0,0,1) end
end}
)lua");
  expect_render_error("outside-layer-clip.lua", R"lua(
return {api_version=1, render=function(ctx,c)
  c.push_layer(0,0,1,{x=150,y=0,width=20,height=10})
end}
)lua");

  plainroot_canvas_lua_options_v1 bounded_options{};
  CHECK(plainroot_canvas_lua_options_default_v1(&bounded_options) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  bounded_options.max_commands_per_call = 2;
  auto bounded_view = create_view(&bounded_options);
  const auto command_limit = temp.path / "layer-command-limit.lua";
  CHECK(write_script(command_limit, R"lua(
return {api_version=1, render=function(ctx,c)
  c.push_layer(0,0,1)
  c.pop_layer()
  c.arc(20,20,8,0,0.5,{1,1,1,1},2)
end}
)lua"));
  CHECK(load(bounded_view.get(), command_limit, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto bounded_commands = create_commands();
  CHECK(render(bounded_view.get(), make_context(), bounded_commands.get(),
               error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(plainroot_render_command_list_v2_count(bounded_commands.get()) == 0);
}

void test_general_paths(const TempDirectory& temp) {
  const auto script = temp.path / "paths.lua";
  CHECK(write_script(script, R"lua(
local red = {1, 0, 0, 1}
local blue = {0, 0, 1, 1}
return {api_version=1, render=function(ctx, canvas)
  canvas.path({
    {type="move", x=2, y=2},
    {type="line", x=60, y=2},
    {type="quadratic", cx=68, cy=14, x=60, y=28},
    {type="cubic", c1x=44, c1y=44, c2x=14, c2y=38, x=2, y=28},
    {type="close"},
  }, {
    fill=red,
    stroke=blue,
    stroke_width=2,
    fill_rule="evenodd",
    join="round",
    cap="round",
  })
end}
)lua"));
  auto view = create_view();
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto commands = create_commands();
  const auto context = make_context();
  const auto result = render(view.get(), context, commands.get(), error,
                             sizeof(error));
  if (result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "path render failed: %s\n", error);
  CHECK(result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 2);
  if (plainroot_render_command_list_v2_count(commands.get()) == 2) {
    const auto fill = get_command(commands.get(), 0);
    const auto stroke = get_command(commands.get(), 1);
    CHECK(fill.base.type == PLAINROOT_RENDER_COMMAND_PATH_FILL);
    CHECK(fill.base.bar_count == 5 && fill.base.spectrum_count == 35);
    CHECK(fill.base.bar_channel == PLAINROOT_RENDER_PATH_FILL_EVEN_ODD);
    CHECK(fill.base.x == context.area.x && fill.base.y == context.area.y);
    CHECK(fill.base.spectrum[1] == 2.0);
    CHECK(stroke.base.type == PLAINROOT_RENDER_COMMAND_PATH_STROKE);
    CHECK(stroke.base.corner_radius == 2.0F);
    CHECK(stroke.base.bar_channel == PLAINROOT_RENDER_PATH_JOIN_ROUND);
    CHECK(stroke.base.bar_gap ==
          static_cast<float>(PLAINROOT_RENDER_PATH_CAP_ROUND));
    CHECK(stroke.uv[0] == 4.0F);
    view.reset();
    CHECK(get_command(commands.get(), 0).base.spectrum[1] == 2.0);
  }

  const auto invalid_script = temp.path / "invalid-path.lua";
  CHECK(write_script(invalid_script, R"lua(
return {api_version=1, render=function(ctx, canvas)
  canvas.path({{type="move",x=1,y=1},{type="line",x=2,y=2}},
              {fill={1,0,0,1}, fill_rule="not-a-rule"})
end}
)lua"));
  auto invalid_view = create_view();
  CHECK(load(invalid_view.get(), invalid_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto empty = create_commands();
  CHECK(render(invalid_view.get(), make_context(), empty.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(plainroot_render_command_list_v2_count(empty.get()) == 0);

  const auto metatable_script = temp.path / "path-metatable.lua";
  CHECK(write_script(metatable_script, R"lua(
return {api_version=1, render=function(ctx, canvas)
  local segment = setmetatable({}, {
    __index=function() error("path field lookup ran a metamethod") end,
  })
  canvas.path({segment, {type="line", x=2, y=2}},
              {fill={1,0,0,1}})
end}
)lua"));
  auto metatable_view = create_view();
  CHECK(load(metatable_view.get(), metatable_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto metatable_commands = create_commands();
  CHECK(render(metatable_view.get(), make_context(), metatable_commands.get(),
               error, sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(std::string_view(error).find("metamethod") == std::string_view::npos);
  CHECK(plainroot_render_command_list_v2_count(metatable_commands.get()) == 0);

  plainroot_canvas_lua_options_v1 one_command{};
  CHECK(plainroot_canvas_lua_options_default_v1(&one_command) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  one_command.max_commands_per_call = 1;
  auto limited_view = create_view(&one_command);
  CHECK(load(limited_view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto limited_commands = create_commands();
  CHECK(render(limited_view.get(), make_context(), limited_commands.get(),
               error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(plainroot_render_command_list_v2_count(limited_commands.get()) == 0);
}

void test_host_text_and_image_resources(const TempDirectory &temp) {
  const auto font_bytes = load_test_font();
  CHECK(!font_bytes.empty());
  if (font_bytes.empty())
    return;
  plainroot_render_text_context_options_v1 text_options{};
  text_options.struct_size = sizeof(text_options);
  text_options.font_data = font_bytes.data();
  text_options.font_data_size = font_bytes.size();
  TextContext text_context(
      plainroot_render_text_context_create_v1(&text_options));
  CHECK(text_context != nullptr);
  if (text_context == nullptr)
    return;
  auto layout = create_test_layout(text_context.get());
  CHECK(layout != nullptr);
  if (layout == nullptr)
    return;

  const auto script = temp.path / "host-resources.lua";
  CHECK(write_script(script, R"lua(
return {api_version=1, render=function(ctx, c)
  assert(ctx.text_layouts.title)
  assert(ctx.images.logo)
  c.text("title", 5, 18, {1, 0.5, 0.25, 1})
  c.image("logo", 40, 10, 12, 9)
  c.image("logo", 60, 10, 12, 9, {0.5, 1, 0.75, 1},
          0.25, 0.25, 0.75, 0.75)
  c.image("logo", 80, 10, 12, 9, 0, 0, 0.5, 0.5)
end}
)lua"));
  auto view = create_view();
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);

  static constexpr char title_name[] = "title";
  static constexpr char logo_name[] = "logo";
  plainroot_canvas_lua_text_layout_resource_v1 text_resource{
      sizeof(plainroot_canvas_lua_text_layout_resource_v1), title_name,
      sizeof(title_name) - 1, layout.get()};
  plainroot_canvas_lua_image_resource_v1 image_resource{
      sizeof(plainroot_canvas_lua_image_resource_v1), logo_name,
      sizeof(logo_name) - 1, 91};
  auto context = make_context();
  context.struct_size = offsetof(plainroot_canvas_lua_context_v1, image_count) +
                        sizeof(context.image_count);
  context.text_layouts = &text_resource;
  context.text_layout_count = 1;
  context.images = &image_resource;
  context.image_count = 1;
  auto commands = create_commands();
  const auto resource_result =
      render(view.get(), context, commands.get(), error, sizeof(error));
  if (resource_result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "host resource render failed (%u): %s\n",
                 static_cast<unsigned>(resource_result), error);
  CHECK(resource_result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 4);
  CHECK(plainroot_render_command_list_v2_validate(commands.get()) != 0);
  if (plainroot_render_command_list_v2_count(commands.get()) == 4) {
    const auto text = get_command(commands.get(), 0);
    CHECK(text.base.type == PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT);
    CHECK(text.base.x == context.area.x + 5.0F);
    CHECK(text.base.y == context.area.y + 18.0F);
    CHECK(text.base.color[0] == 1.0F && text.base.color[1] == 0.5F);
    CHECK(text.layout == layout.get());
    CHECK(text.base.has_clip == 1 && text.base.clip_x == context.area.x);

    const auto full_image = get_command(commands.get(), 1);
    CHECK(full_image.base.type == PLAINROOT_RENDER_COMMAND_IMAGE);
    CHECK(full_image.image_id == image_resource.image_id);
    CHECK(full_image.base.x == context.area.x + 40.0F);
    CHECK(full_image.base.y == context.area.y + 10.0F);
    CHECK(full_image.base.width == 12.0F && full_image.base.height == 9.0F);
    CHECK(full_image.base.color[0] == 1.0F &&
          full_image.base.color[3] == 1.0F);
    CHECK(full_image.uv[0] == 0.0F && full_image.uv[1] == 0.0F &&
          full_image.uv[2] == 1.0F && full_image.uv[3] == 1.0F);
    CHECK(full_image.base.has_clip == 1 &&
          full_image.base.clip_width == context.area.width);

    const auto tinted_crop = get_command(commands.get(), 2);
    CHECK(tinted_crop.image_id == image_resource.image_id);
    CHECK(tinted_crop.base.color[0] == 0.5F &&
          tinted_crop.base.color[1] == 1.0F);
    CHECK(tinted_crop.uv[0] == 0.25F && tinted_crop.uv[1] == 0.25F &&
          tinted_crop.uv[2] == 0.75F && tinted_crop.uv[3] == 0.75F);
    const auto crop_only = get_command(commands.get(), 3);
    CHECK(crop_only.base.color[0] == 1.0F &&
          crop_only.base.color[3] == 1.0F);
    CHECK(crop_only.uv[0] == 0.0F && crop_only.uv[1] == 0.0F &&
          crop_only.uv[2] == 0.5F && crop_only.uv[3] == 0.5F);

    // The returned list retains immutable layouts beyond the provider-owned
    // reference's lifetime.
    layout.reset();
    plainroot_render_text_metrics_v1 metrics{};
    metrics.struct_size = sizeof(metrics);
    CHECK(plainroot_render_text_layout_metrics_v1(text.layout, &metrics) != 0);
    CHECK(metrics.advance_x > 0.0F);
  }

  const auto invalid_resource_script = temp.path / "unknown-resource.lua";
  CHECK(write_script(invalid_resource_script, R"lua(
return {api_version=1, render=function(ctx, c)
  c.image("missing", 0, 0, 4, 4)
end}
)lua"));
  CHECK(load(view.get(), invalid_resource_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto empty = create_commands();
  CHECK(render(view.get(), context, empty.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(plainroot_render_command_list_v2_count(empty.get()) == 0);

  // The original v1 prefix remains valid and exposes empty resource maps.
  CHECK(write_script(invalid_resource_script, R"lua(
return {api_version=1, render=function(ctx, c)
  assert(next(ctx.text_layouts) == nil)
  assert(next(ctx.images) == nil)
  c.rect(1, 2, 3, 4, {1, 0, 0, 1})
end}
)lua"));
  CHECK(load(view.get(), invalid_resource_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  context.struct_size = PLAINROOT_CANVAS_LUA_CONTEXT_V1_BASE_SIZE;
  empty = create_commands();
  CHECK(render(view.get(), context, empty.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(empty.get()) == 1);

  context.struct_size = sizeof(context);
  image_resource.name = "bad/name";
  empty = create_commands();
  CHECK(render(view.get(), context, empty.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);
  image_resource.name = logo_name;
  image_resource.image_id = 0;
  CHECK(render(view.get(), context, empty.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_INVALID_ARGUMENT);
}

void test_transform_scopes(const TempDirectory& temp) {
  const auto script = temp.path / "transforms.lua";
  CHECK(write_script(script, R"lua(
return {api_version=1, render=function(ctx, c)
  c.push_translation(12, 8)
  c.push_scale(2, 3)
  c.rect(1, 2, 10, 12, {1, 0, 0, 1})
  c.pop_transform()
  c.push_rotation(math.pi / 2)
  c.rect(20, 30, 8, 6, {0, 1, 0, 1})
  c.pop_transform()
  c.pop_transform()
end}
)lua"));
  auto view = create_view();
  char error[256]{};
  CHECK(load(view.get(), script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto commands = create_commands();
  const auto context = make_context();
  const auto result = render(view.get(), context, commands.get(), error,
                             sizeof(error));
  if (result != PLAINROOT_CANVAS_LUA_RESULT_OK)
    std::fprintf(stderr, "transform render failed: %s\n", error);
  CHECK(result == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 8);
  if (plainroot_render_command_list_v2_count(commands.get()) == 8) {
    const auto translation = get_command(commands.get(), 0);
    const auto scale = get_command(commands.get(), 1);
    const auto first_shape = get_command(commands.get(), 2);
    const auto pop_scale = get_command(commands.get(), 3);
    const auto rotation = get_command(commands.get(), 4);
    const auto second_shape = get_command(commands.get(), 5);
    const auto pop_rotation = get_command(commands.get(), 6);
    const auto pop_translation = get_command(commands.get(), 7);
    CHECK(translation.base.type == PLAINROOT_RENDER_COMMAND_PUSH_TRANSFORM);
    CHECK(translation.base.x == 12.0F && translation.base.y == 8.0F);
    CHECK(scale.base.type == PLAINROOT_RENDER_COMMAND_PUSH_TRANSFORM);
    CHECK(scale.uv[0] == 2.0F && scale.uv[3] == 3.0F);
    CHECK(first_shape.base.type == PLAINROOT_RENDER_COMMAND_RECTANGLE);
    CHECK(first_shape.base.x == context.area.x + 1.0F);
    CHECK(first_shape.base.y == context.area.y + 2.0F);
    CHECK(pop_scale.base.type == PLAINROOT_RENDER_COMMAND_POP_TRANSFORM);
    CHECK(rotation.base.type == PLAINROOT_RENDER_COMMAND_PUSH_TRANSFORM);
    CHECK(std::abs(rotation.uv[0]) < 1.0e-6F);
    CHECK(std::abs(rotation.uv[1] - 1.0F) < 1.0e-6F);
    CHECK(std::abs(rotation.uv[2] + 1.0F) < 1.0e-6F);
    CHECK(std::abs(rotation.uv[3]) < 1.0e-6F);
    CHECK(second_shape.base.type == PLAINROOT_RENDER_COMMAND_RECTANGLE);
    CHECK(pop_rotation.base.type == PLAINROOT_RENDER_COMMAND_POP_TRANSFORM);
    CHECK(pop_translation.base.type == PLAINROOT_RENDER_COMMAND_POP_TRANSFORM);
  }

  const auto expect_failure = [&](const char* name, const char* source) {
    const auto invalid_script = temp.path / name;
    CHECK(write_script(invalid_script, source));
    auto invalid_view = create_view();
    CHECK(load(invalid_view.get(), invalid_script, error, sizeof(error)) ==
          PLAINROOT_CANVAS_LUA_RESULT_OK);
    auto empty = create_commands();
    const auto invalid_result = render(invalid_view.get(), make_context(),
                                       empty.get(), error, sizeof(error));
    CHECK(invalid_result == PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
    CHECK(plainroot_render_command_list_v2_count(empty.get()) == 0);
  };
  expect_failure("transform-unbalanced.lua", R"lua(
return {api_version=1, render=function(ctx,c) c.push_scale(2,2) end}
)lua");
  expect_failure("transform-kind-mismatch.lua", R"lua(
return {api_version=1, render=function(ctx,c)
  c.push_transform(1,0,0,1,0,0)
  c.push_layer(0,0,1)
  c.pop_transform()
end}
)lua");
  expect_failure("transform-overflow.lua", R"lua(
return {api_version=1, render=function(ctx,c)
  c.push_scale(1024,1)
  c.push_scale(1024,1)
end}
)lua");
  expect_failure("transform-depth.lua", R"lua(
return {api_version=1, render=function(ctx,c)
  for i=1,17 do c.push_translation(0,0) end
end}
)lua");
}

void test_reload_transaction_and_limits(const TempDirectory &temp) {
  const auto first_script = temp.path / "first.lua";
  const auto replacement_script = temp.path / "replacement.lua";
  const auto invalid_replacement = temp.path / "invalid-replacement.lua";
  CHECK(write_script(first_script,
                     "return {api_version=1, render=function(ctx,c) "
                     "c.rect(1, 2, 10, 10, {1,0,0,1}) end}"));
  CHECK(write_script(replacement_script,
                     "return {api_version=1, render=function(ctx,c) "
                     "c.rect(21, 2, 10, 10, {0,1,0,1}) end}"));
  CHECK(write_script(invalid_replacement,
                     "return {api_version=2, render=function(ctx,c) end}"));

  auto view = create_view();
  CHECK(view != nullptr);
  char error[256]{};
  CHECK(load(view.get(), first_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(load(view.get(), replacement_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(load(view.get(), invalid_replacement, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_SCRIPT_ERROR);
  CHECK(error[0] != '\0');
  auto commands = create_commands();
  CHECK(render(view.get(), make_context(), commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 1);
  CHECK(get_command(commands.get(), 0).base.x == 32.0F);

  plainroot_canvas_lua_options_v1 bounded_options{};
  CHECK(plainroot_canvas_lua_options_default_v1(&bounded_options) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  bounded_options.max_commands_per_call = 2;
  auto bounded_view = create_view(&bounded_options);
  CHECK(bounded_view != nullptr);
  const auto command_overflow = temp.path / "command-overflow.lua";
  CHECK(write_script(command_overflow, R"lua(
return {api_version=1, render=function(ctx,c)
  for i=1,3 do c.rect(i, 1, 1, 1, {1,1,1,1}) end
end}
)lua"));
  CHECK(load(bounded_view.get(), command_overflow, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto empty_commands = create_commands();
  CHECK(render(bounded_view.get(), make_context(), empty_commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(std::string_view(error).find("limit") != std::string_view::npos);
  CHECK(plainroot_render_command_list_v2_count(empty_commands.get()) == 0);

  plainroot_canvas_lua_options_v1 instruction_options{};
  CHECK(plainroot_canvas_lua_options_default_v1(&instruction_options) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  instruction_options.max_instructions_per_call = 1000;
  auto instruction_view = create_view(&instruction_options);
  CHECK(instruction_view != nullptr);
  const auto infinite_loop = temp.path / "instruction-limit.lua";
  CHECK(write_script(infinite_loop, R"lua(
return {api_version=1, render=function(ctx,c) while true do end end}
)lua"));
  CHECK(load(instruction_view.get(), infinite_loop, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto instruction_commands = create_commands();
  CHECK(render(instruction_view.get(), make_context(),
               instruction_commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(std::string_view(error).find("instruction limit") !=
        std::string_view::npos);
  CHECK(plainroot_render_command_list_v2_count(instruction_commands.get()) ==
        0);

  plainroot_canvas_lua_options_v1 memory_options{};
  CHECK(plainroot_canvas_lua_options_default_v1(&memory_options) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  memory_options.max_memory_bytes = 64U * 1024U;
  auto memory_view = create_view(&memory_options);
  CHECK(memory_view != nullptr);
  const auto memory_limit = temp.path / "memory-limit.lua";
  CHECK(write_script(memory_limit, R"lua(
local allocation = string.rep("x", 1024 * 1024)
return {api_version=1, render=function(ctx,c) end, allocation=allocation}
)lua"));
  CHECK(load(memory_view.get(), memory_limit, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(std::string_view(error).find("memory") != std::string_view::npos);

  CHECK(load(memory_view.get(), replacement_script, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  auto large_context = make_context();
  std::string large_value(128 * 1024, 'x');
  plainroot_canvas_lua_value_v1 value{};
  value.struct_size = sizeof(value);
  value.type = PLAINROOT_CANVAS_LUA_VALUE_STRING;
  value.name = "label";
  value.name_length = 5;
  value.string_value = large_value.data();
  value.string_length = large_value.size();
  large_context.data = &value;
  large_context.data_count = 1;
  CHECK(render(memory_view.get(), large_context, empty_commands.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(plainroot_render_command_list_v2_count(empty_commands.get()) == 0);
  CHECK(render(memory_view.get(), make_context(), empty_commands.get(), error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_OK);
  const auto oversized_source = temp.path / "oversized.lua";
  CHECK(write_script(oversized_source, std::string(1024U * 1024U + 1U, ' ')));
  CHECK(load(view.get(), oversized_source, error, sizeof(error)) ==
        PLAINROOT_CANVAS_LUA_RESULT_LIMIT_EXCEEDED);
  CHECK(std::string_view(error).find("source limit") != std::string_view::npos);
  // A failed source replacement leaves the previously active replacement
  // available for another frame.
  plainroot_render_command_list_v2_clear(commands.get());
  CHECK(render(view.get(), make_context(), commands.get(), error,
               sizeof(error)) == PLAINROOT_CANVAS_LUA_RESULT_OK);
  CHECK(plainroot_render_command_list_v2_count(commands.get()) == 1);
  CHECK(get_command(commands.get(), 0).base.x == 32.0F);
}

} // namespace

int main() {
  TempDirectory temp;
  if (temp.path.empty()) {
    std::fprintf(stderr, "unable to create temporary directory\n");
    return EXIT_FAILURE;
  }
  test_public_api_and_errors(temp);
  test_packaged_examples(temp);
  test_drawing_surface_and_payload_lifetime(temp);
  test_smooth_polyline(temp);
  test_smooth_plot(temp);
  test_phase4_existing_render_commands(temp);
  test_general_paths(temp);
  test_host_text_and_image_resources(temp);
  test_transform_scopes(temp);
  test_reload_transaction_and_limits(temp);
  if (failures != 0) {
    std::fprintf(stderr, "%d canvas contract check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::puts("Canvas Lua public API contract checks passed");
  return EXIT_SUCCESS;
}
