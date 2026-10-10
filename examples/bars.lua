-- Host data shape: data.bars = { 0.0, ... 1.0 }, one level per bar.
return {
  api_version = 1,
  render = function(ctx, canvas)
    local width = ctx.area.width
    local height = ctx.area.height
    local bars = ctx.data.bars or {}
    local count = #bars
    if count == 0 then
      return
    end

    local gap = math.max(2, width * 0.008)
    local bar_width = math.max(1, (width - gap * (count - 1)) / count)
    local color = ctx.theme.colors.primary
    for index, level in ipairs(bars) do
      local bounded = math.max(0, math.min(1, level))
      local bar_height = math.max(2, bounded * height * 0.82)
      local x = (index - 1) * (bar_width + gap)
      canvas.rect(x, height - bar_height, bar_width, bar_height, color,
                  math.min(bar_width * 0.5, 5))
    end
  end,
}
