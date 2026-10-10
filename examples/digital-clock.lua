-- Animated digital clock face. ctx.time is monotonic seconds supplied by the
-- host, so this example demonstrates a stopwatch-style clock without relying
-- on a system clock API being exposed to Lua.
return {
  api_version = 1,
  render = function(ctx, canvas)
    local width = ctx.area.width
    local height = ctx.area.height
    local colors = ctx.theme.colors
    local size = math.min(width, height)
    local margin = size * 0.08
    local face_width = width - margin * 2
    local face_height = height - margin * 2

    canvas.rect(margin, margin, face_width, face_height,
                colors.surface_container_low, size * 0.08,
                colors.surface_container, math.max(1, size * 0.008))

    -- Split elapsed time into hours, minutes, and seconds. Wrapping at 24h
    -- keeps the display compact while still making it useful as a clock demo.
    local total_seconds = math.floor(ctx.time) % (24 * 60 * 60)
    local hours = math.floor(total_seconds / 3600)
    local minutes = math.floor(total_seconds / 60) % 60
    local seconds = total_seconds % 60
    local digits = string.format("%02d:%02d:%02d", hours, minutes, seconds)

    -- Draw seven-segment digits using rounded rectangles. The colon lamps
    -- blink once per second to make the live update visible.
    local digit_patterns = {
      ["0"] = {1, 1, 1, 0, 1, 1, 1},
      ["1"] = {0, 0, 1, 0, 0, 1, 0},
      ["2"] = {1, 0, 1, 1, 1, 0, 1},
      ["3"] = {1, 0, 1, 1, 0, 1, 1},
      ["4"] = {0, 1, 1, 1, 0, 1, 0},
      ["5"] = {1, 1, 0, 1, 0, 1, 1},
      ["6"] = {1, 1, 0, 1, 1, 1, 1},
      ["7"] = {1, 0, 1, 0, 0, 1, 0},
      ["8"] = {1, 1, 1, 1, 1, 1, 1},
      ["9"] = {1, 1, 1, 1, 0, 1, 1},
    }

    local separator_width = face_width * 0.035
    local digit_count = 6
    local separators_width = separator_width * 2
    local spacing = face_width * 0.018
    local digit_width = (face_width - separators_width - spacing * 6) / digit_count
    local digit_height = math.min(face_height * 0.58, digit_width * 1.55)
    local segment_thickness = math.max(2, digit_width * 0.14)
    local segment_gap = segment_thickness * 0.55
    local horizontal_width = digit_width - segment_thickness * 1.5
    local vertical_height = (digit_height - segment_thickness * 2 - segment_gap) / 2
    local content_width = digit_count * digit_width + separators_width + spacing * 6
    local x = (width - content_width) / 2
    local y = (height - digit_height) / 2
    local active = colors.primary
    local inactive = colors.surface_container
    local blink = seconds % 2 == 0

    local function segment(px, py, segment_width, segment_height, enabled)
      canvas.rect(px, py, segment_width, segment_height,
                  enabled and active or inactive, segment_thickness * 0.45)
    end

    for index = 1, #digits do
      local character = digits:sub(index, index)
      if character == ":" then
        local dot_x = x + (separator_width - segment_thickness) / 2
        local dot_size = segment_thickness
        canvas.rect(dot_x, y + digit_height * 0.32, dot_size, dot_size,
                    blink and active or inactive, dot_size * 0.35)
        canvas.rect(dot_x, y + digit_height * 0.64, dot_size, dot_size,
                    blink and active or inactive, dot_size * 0.35)
        x = x + separator_width + spacing
      else
        local pattern = digit_patterns[character]
        local left = x
        local right = x + digit_width - segment_thickness
        local top = y
        local middle = y + (digit_height - segment_thickness) / 2
        local bottom = y + digit_height - segment_thickness

        segment(left + segment_thickness * 0.75, top, horizontal_width,
                segment_thickness, pattern[1] == 1)
        segment(left, top + segment_thickness * 0.5, segment_thickness,
                vertical_height, pattern[2] == 1)
        segment(right, top + segment_thickness * 0.5, segment_thickness,
                vertical_height, pattern[3] == 1)
        segment(left + segment_thickness * 0.75, middle, horizontal_width,
                segment_thickness, pattern[4] == 1)
        segment(left, middle + segment_thickness * 0.5 + segment_gap,
                segment_thickness, vertical_height, pattern[5] == 1)
        segment(right, middle + segment_thickness * 0.5 + segment_gap,
                segment_thickness, vertical_height, pattern[6] == 1)
        segment(left + segment_thickness * 0.75, bottom, horizontal_width,
                segment_thickness, pattern[7] == 1)
        x = x + digit_width + spacing
      end
    end

  end,
}
