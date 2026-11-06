return {
  api_version = 1,
  render = function(ctx, canvas)
    local center_x = ctx.area.width * 0.5
    local center_y = ctx.area.height * 0.5
    local angle = (ctx.time or 0) * 0.35
    local cosine = math.cos(angle)
    local sine = math.sin(angle)

    canvas.push_translation(center_x, center_y)
    canvas.push_rotation(angle)
    canvas.push_translation(-center_x, -center_y)
    canvas.rect(center_x - 42, center_y - 22, 84, 44,
                ctx.theme.colors.primary, 10)
    canvas.circle(center_x, center_y, 5, ctx.theme.colors.on_primary)
    canvas.pop_transform()
    canvas.pop_transform()
    canvas.pop_transform()

    -- The explicit matrix form is useful when a caller already has a matrix.
    canvas.push_transform(cosine, sine, -sine, cosine,
                          12, ctx.area.height - 28)
    canvas.path({
      {type = "move", x = 0, y = 0},
      {type = "line", x = 18, y = 8},
      {type = "line", x = 36, y = 0},
    }, {stroke = ctx.theme.colors.accent, stroke_width = 3})
    canvas.pop_transform()
  end,
}
