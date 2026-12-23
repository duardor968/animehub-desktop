-- AnimeHub's next-episode notice. Near the end of an episode with another one after it in the
-- list AnimeHub gave mpv, says once which one comes next and the key that skips to it. AnimeHub
-- passes each file the label of the one after it ("animehub-next"); the last one gets none.
-- The text shown is also kept in the user-data/animehub/next-notice property.

local lead_seconds = 75
local shown = false

local function publish(text)
    mp.set_property_native("user-data/animehub/next-notice", text)
end

mp.register_event("file-loaded", function()
    shown = false
    publish("")
end)

mp.observe_property("time-pos", "number", function(_, position)
    if shown or position == nil then
        return
    end
    local next_label = mp.get_opt("animehub-next")
    local duration = mp.get_property_number("duration")
    if next_label == nil or next_label == "" or duration == nil or duration <= 0 then
        return
    end
    -- In the last minute and a quarter, and never in the first half of a short file.
    if duration - position > lead_seconds or position < duration / 2 then
        return
    end
    -- Only while the list still has a file after this one.
    if mp.get_property_number("playlist-pos", -1) + 1 >= mp.get_property_number("playlist-count", 0) then
        return
    end
    shown = true
    local text = "Siguiente: " .. next_label .. " · Av Pág"
    mp.osd_message(text, 5)
    publish(text)
end)
