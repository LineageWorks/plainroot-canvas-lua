return {
  api_version = 1,
  render = function(ctx, canvas)
    local colors = ctx.theme.colors
    local width = ctx.area.width
    local height = ctx.area.height
    local center_x = width * 0.5
    local center_y = height * 0.5
    local radius = math.min(width, height) * 0.28

    canvas.push_layer(width * 0.03, 0, 0.92)
    canvas.polygon({
      {width * 0.18, height * 0.24},
      {width * 0.46, height * 0.24},
      {width * 0.32, height * 0.48},
    }, colors.primary)
    canvas.arc(center_x, center_y, radius, 0.72, 0.58,
               colors.primary, math.max(1, radius * 0.12))
    canvas.pop_layer()
  end,
}
