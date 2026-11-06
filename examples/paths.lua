return {
  api_version = 1,
  render = function(ctx, canvas)
    local colors = ctx.theme.colors
    local width = ctx.area.width
    local height = ctx.area.height

    canvas.path({
      {type = "move", x = width * 0.12, y = height * 0.26},
      {type = "line", x = width * 0.76, y = height * 0.26},
      {type = "quadratic", cx = width * 0.88, cy = height * 0.50,
       x = width * 0.76, y = height * 0.74},
      {type = "cubic", c1x = width * 0.58, c1y = height * 0.92,
       c2x = width * 0.28, c2y = height * 0.86,
       x = width * 0.12, y = height * 0.74},
      {type = "close"},
    }, {
      fill = colors.primary,
      stroke = colors.on_surface,
      stroke_width = math.max(1, math.min(width, height) * 0.025),
      fill_rule = "nonzero",
      join = "round",
      cap = "round",
    })

    canvas.path({
      {type = "move", x = width * 0.40, y = height * 0.38},
      {type = "line", x = width * 0.58, y = height * 0.38},
      {type = "line", x = width * 0.58, y = height * 0.62},
      {type = "line", x = width * 0.40, y = height * 0.62},
      {type = "close"},
      {type = "move", x = width * 0.45, y = height * 0.43},
      {type = "line", x = width * 0.53, y = height * 0.43},
      {type = "line", x = width * 0.53, y = height * 0.57},
      {type = "line", x = width * 0.45, y = height * 0.57},
      {type = "close"},
    }, {
      fill = colors.surface_container_low,
      fill_rule = "evenodd",
    })
  end,
}
