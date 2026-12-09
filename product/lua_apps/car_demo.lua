-- Minimal 5 Hz Lua car-game logic running on top of the generic C scene2d runtime.
-- The C host owns 30 FPS road scrolling, 1-frame touch steering (SCENE2D_HOOK_STEER_TAG),
-- obstacle linear motion + wrap, and AABB overlap detection; Lua handles score & state.
local state = {
  car_x = 152,
  obs_x = 152,
  obs_y = 20,
  score = 0,
  hits = 0,
}

function step(now_ms, events)
  state.score = state.score + 1
  for i = 1, #events do
    local ev = events[i]
    if ev.kind == "touch" then
      state.car_x = ev.x
    elseif ev.kind == "overlap" then
      state.hits = state.hits + 1
      -- Respawn obstacle at top in a different lane after collision
      state.obs_y = 16
      state.obs_x = (state.obs_x == 152) and 96 or 152
    elseif ev.kind == "oob" and ev.entity == 2 then
      state.obs_y = 16
    end
  end
  return {
    car_x = state.car_x,
    obs_x = state.obs_x,
    obs_y = state.obs_y,
    hud = "SCR:" .. state.score .. " HIT:" .. state.hits,
    hits = state.hits,
  }
end
