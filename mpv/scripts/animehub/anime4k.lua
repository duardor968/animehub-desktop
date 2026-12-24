-- «Mejora de imagen (Anime4K)» in AnimeHub's settings, passed as "animehub-anime4k": the shaders
-- of Anime4K's mode A, the files and the order its instructions give mpv for each kind of GPU.
local presets = {
    fast = { -- "Mode A (Fast)", for lower-end GPUs
        "Clamp_Highlights", "Restore_CNN_M", "Upscale_CNN_x2_M",
        "AutoDownscalePre_x2", "AutoDownscalePre_x4", "Upscale_CNN_x2_S",
    },
    quality = { -- "Mode A (HQ)", for higher-end GPUs
        "Clamp_Highlights", "Restore_CNN_VL", "Upscale_CNN_x2_VL",
        "AutoDownscalePre_x2", "AutoDownscalePre_x4", "Upscale_CNN_x2_M",
    },
}
local preset = presets[mp.get_opt("animehub-anime4k")]
if not preset then
    return
end

-- A list, not the option's text: that one splits at ";" on Windows and ":" elsewhere, and
-- AnimeHub's folder may have either.
local without = mp.get_property_native("glsl-shaders", {})
local with = mp.get_property_native("glsl-shaders", {})
for _, name in ipairs(preset) do
    with[#with + 1] = mp.get_script_directory() .. "/anime4k/Anime4K_" .. name .. ".glsl"
end

-- In full screen they run unless the video is shown smaller than it is: mode A improves a 1080p
-- episode on a 1080p screen too, by Anime4K's instructions. In a window, only while it is shown
-- larger, by what Anime4K's own upscalers ask for (on each side).
local least_in_window = 1.2
local video, window
local applied = false

local function update()
    -- Between two episodes, or before the window is there, it stays as it was.
    if not (video and window and video.dw and video.dh) or window.w <= 0 or window.h <= 0 then
        return
    end
    -- As areas: a video on its side has them the other way round.
    local shown = (window.w - window.ml - window.mr) * (window.h - window.mt - window.mb)
    local least = mp.get_property_bool("fullscreen") and 1 or least_in_window
    local wanted = shown >= video.dw * video.dh * least * least
    if wanted ~= applied then
        applied = wanted
        mp.set_property_native("glsl-shaders", wanted and with or without)
    end
end

mp.observe_property("video-out-params", "native", function(_, value)
    video = value
    update()
end)
mp.observe_property("osd-dimensions", "native", function(_, value)
    window = value
    update()
end)
-- A window as large as the screen goes to full screen without changing its size.
mp.observe_property("fullscreen", "bool", update)
