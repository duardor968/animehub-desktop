-- Runs ModernZ as released, in Spanish. It looks for its translations only in mpv's settings
-- folder, which for the bundled mpv is AnimeHub's data folder, where AnimeHub writes nothing mpv
-- reads: while it loads, that one path leads to the translations shipped here.
local directory = mp.get_script_directory()
local command_native = mp.command_native

mp.command_native = function(command, ...)
    if type(command) == "table" and command[2] == "~~/script-opts/modernz-locale.json" then
        return directory .. "/modernz-locale.json"
    end
    return command_native(command, ...)
end
dofile(directory .. "/modernz.lua")
mp.command_native = command_native
