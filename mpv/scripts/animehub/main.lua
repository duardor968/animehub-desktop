-- What AnimeHub adds to mpv: the on-screen controls this mpv can run, Anime4K, the place each
-- episode was left at while the player is open, and the next-episode notice.

-- ModernZ and thumbfast need mpv 0.40; an older one (0.37 on Ubuntu 24.04), or one that does not
-- say its version, keeps mpv's own controls.
local directory = mp.get_script_directory()
local major, minor = mp.get_property("mpv-version", ""):match("(%d+)%.(%d+)")
if major and (tonumber(major) > 0 or tonumber(minor) >= 40) then
    mp.commandv("load-script", directory .. "/modernz")
    mp.commandv("load-script", directory .. "/thumbfast.lua")
else
    mp.set_property("osc", "yes")
end

dofile(directory .. "/anime4k.lua")

-- Going back to an episode (Re Pág) goes on where it was left, not at the minute AnimeHub opened
-- the player with; a finished one starts over. Finished is what AnimeHub marks as watched (its
-- countsAsWatched): the end, the last 10 %, or the last two minutes of more than ten.
local places = {}
local leaving = nil

local function finished(position, duration)
    return duration ~= nil and duration > 0
        and (position >= duration * 0.9 or (duration > 600 and duration - position <= 120))
end

mp.add_hook("on_load", 50, function()
    leaving = nil
    local place = places[mp.get_property("path")]
    if place then
        mp.set_property("file-local-options/start", place)
    end
end)

mp.add_hook("on_unload", 50, function()
    leaving = {
        path = mp.get_property("path"),
        position = mp.get_property_number("time-pos"),
        duration = mp.get_property_number("duration"),
    }
end)

mp.register_event("end-file", function(event)
    if not leaving or not leaving.path then
        return -- it never opened
    end
    if event.reason == "eof" or (leaving.position and finished(leaving.position, leaving.duration)) then
        places[leaving.path] = "none"
    elseif leaving.position then
        places[leaving.path] = string.format("%.3f", leaving.position)
    end
end)

-- Near the end of an episode with another one after it in the list AnimeHub gave mpv, says once
-- which one comes next and the key that skips to it. AnimeHub passes each file the label of the
-- one after it ("animehub-next"); the last one gets none. The text shown is also kept in the
-- user-data/animehub/next-notice property.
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
