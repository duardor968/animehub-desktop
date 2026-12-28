# Downloads a file pinned by URL and SHA-256 into ANIMEHUB_ENGINE_CACHE, so presets and fresh
# configures reuse it offline; a mismatch fails the configure step.

set(ANIMEHUB_ENGINE_CACHE "${PROJECT_SOURCE_DIR}/out/engine-cache" CACHE PATH
  "Where pinned engine archives are cached")

function(animehub_fetch_pinned file_name url sha256 out_path)
  set(path "${ANIMEHUB_ENGINE_CACHE}/${file_name}")
  if(EXISTS "${path}")
    file(SHA256 "${path}" actual)
    if(NOT actual STREQUAL sha256)
      message(STATUS "Discarding ${file_name}: its SHA-256 does not match the pin")
      file(REMOVE "${path}")
    endif()
  endif()
  if(NOT EXISTS "${path}")
    # A server that fails once answers a moment later: one cut must not fail the whole build.
    # (With EXPECTED_HASH, a failed download stops the configure step before STATUS is read.)
    foreach(wait IN ITEMS 3 10 20 0)
      message(STATUS "Downloading ${url}")
      file(DOWNLOAD "${url}" "${path}.partial" TLS_VERIFY ON STATUS status)
      list(GET status 0 code)
      if(code EQUAL 0)
        file(SHA256 "${path}.partial" actual)
        if(actual STREQUAL sha256)
          break()
        endif()
        set(status "its SHA-256 does not match the pin")
      endif()
      file(REMOVE "${path}.partial")
      if(wait EQUAL 0)
        message(FATAL_ERROR "Could not download ${url}: ${status}")
      endif()
      message(STATUS "Again in ${wait} s: ${status}")
      execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${wait})
    endforeach()
    file(RENAME "${path}.partial" "${path}")
  endif()
  set(${out_path} "${path}" PARENT_SCOPE)
endfunction()

# AnimeHub's mpv profile (mpv/ in the sources) with what it runs from others: the ModernZ
# on-screen controller, its translations and icon font, and thumbfast's seek-bar thumbnails, as
# released for mpv 0.40 and later (scripts/animehub loads them only there), and their licenses
# (the font's icons are Microsoft's Fluent System Icons and Google's Material Symbols). Of
# Anime4K's release, only the shaders scripts/animehub/anime4k.lua loads.
set(ANIMEHUB_MODERNZ_VERSION "0.3.3")
set(ANIMEHUB_MODERNZ_COMMIT "1e405f02459328d9f51c24945892010f14d9c825") # tag v0.3.3
set(ANIMEHUB_MODERNZ_RELEASE
  "https://github.com/Samillion/ModernZ/releases/download/v${ANIMEHUB_MODERNZ_VERSION}")
set(ANIMEHUB_THUMBFAST_COMMIT "330d25ff55c749046051370a2afe5cd045e8f9fe") # 2026-12-13
set(ANIMEHUB_FLUENT_ICONS_COMMIT "acc9fdaa5aa29883ff9acf9b5c944c18d2eb7331")
set(ANIMEHUB_MATERIAL_ICONS_COMMIT "10ecc14790612ca8fd164e3f4ffe9c16fc50d5b7")
set(ANIMEHUB_ANIME4K_VERSION "4.0.1")
set(ANIMEHUB_ANIME4K_COMMIT "4029bf701ecaa15f163cdc49cffe5501c1acf410") # tag v4.0.1
set(ANIMEHUB_ANIME4K_URL
  "https://github.com/bloc97/Anime4K/releases/download/v${ANIMEHUB_ANIME4K_VERSION}/Anime4K_v4.0.zip")
set(ANIMEHUB_ANIME4K_SHA256 "139cd282086457c5adc79caf7b75b8b825091d71c9b54958c18745fea62d7ed7")
set(ANIMEHUB_ANIME4K_SHADERS
  Clamp_Highlights Restore_CNN_M Restore_CNN_VL Upscale_CNN_x2_S Upscale_CNN_x2_M
  Upscale_CNN_x2_VL AutoDownscalePre_x2 AutoDownscalePre_x4)
set(ANIMEHUB_RAW "https://raw.githubusercontent.com")
# <cached name>|<url>|<sha256>|<path in the profile>
set(ANIMEHUB_MPV_PROFILE_PINS
  "modernz-${ANIMEHUB_MODERNZ_VERSION}.lua|${ANIMEHUB_MODERNZ_RELEASE}/modernz.lua|c36aef0152d3fdb0c769cefe7074648b457ed50ea4ddcc402b778bec23ca32c8|scripts/animehub/modernz/modernz.lua"
  "modernz-locale-${ANIMEHUB_MODERNZ_COMMIT}.json|${ANIMEHUB_RAW}/Samillion/ModernZ/${ANIMEHUB_MODERNZ_COMMIT}/extras/locale/modernz-locale.json|5d3064227d77d4c952a44a814ffd0736e3cb3d7e8cf07b22dcb8cd4750588cb2|scripts/animehub/modernz/modernz-locale.json"
  "modernz-icons-${ANIMEHUB_MODERNZ_VERSION}.ttf|${ANIMEHUB_MODERNZ_RELEASE}/modernz-icons.ttf|5033b84d569502538968c6f23b0859bda790eed85c10e419b0759537ec60a016|fonts/modernz-icons.ttf"
  "modernz-${ANIMEHUB_MODERNZ_COMMIT}-LICENSE|${ANIMEHUB_RAW}/Samillion/ModernZ/${ANIMEHUB_MODERNZ_COMMIT}/LICENSE|20c17d8b8c48a600800dfd14f95d5cb9ff47066a9641ddeab48dc54aec96e331|licenses/ModernZ/LICENSE.txt"
  "thumbfast-${ANIMEHUB_THUMBFAST_COMMIT}.lua|${ANIMEHUB_RAW}/po5/thumbfast/${ANIMEHUB_THUMBFAST_COMMIT}/thumbfast.lua|ff7ce48f324044af84d3e351bdba3b26507260d0057368e532175db142b99d99|scripts/animehub/thumbfast.lua"
  "thumbfast-${ANIMEHUB_THUMBFAST_COMMIT}-LICENSE|${ANIMEHUB_RAW}/po5/thumbfast/${ANIMEHUB_THUMBFAST_COMMIT}/LICENSE|3f3d9e0024b1921b067d6f7f88deb4a60cbe7a78e76c64e3f1d7fc3b779b9d04|licenses/thumbfast/LICENSE.txt"
  "fluentui-system-icons-${ANIMEHUB_FLUENT_ICONS_COMMIT}-LICENSE|${ANIMEHUB_RAW}/microsoft/fluentui-system-icons/${ANIMEHUB_FLUENT_ICONS_COMMIT}/LICENSE|69bc45dc42b9acb96a69823adbc6ae538374e3c0bde169b855b32c48eaaef52f|licenses/FluentSystemIcons/LICENSE.txt"
  "material-design-icons-${ANIMEHUB_MATERIAL_ICONS_COMMIT}-LICENSE|${ANIMEHUB_RAW}/google/material-design-icons/${ANIMEHUB_MATERIAL_ICONS_COMMIT}/LICENSE|58d1e17ffe5109a7ae296caafcadfdbe6a7d176f0bc4ab01e12a689b0499d8bd|licenses/MaterialSymbols/LICENSE.txt"
  "anime4k-${ANIMEHUB_ANIME4K_COMMIT}-LICENSE|${ANIMEHUB_RAW}/bloc97/Anime4K/${ANIMEHUB_ANIME4K_COMMIT}/LICENSE|5bad448b737378e3d0c977ad0d0521fa37ad279a7e76ea9a31d9257eeb6953f5|licenses/Anime4K/LICENSE.txt"
)

# Stages the profile in `destination` (<build>/engines/mpv-profile: next to the executable,
# where the app reads it, and what the packages ship) for the target animehub-mpv-profile.
function(animehub_stage_mpv_profile destination)
  file(MAKE_DIRECTORY "${ANIMEHUB_ENGINE_CACHE}")
  set(sources)
  set(outputs)
  foreach(entry IN LISTS ANIMEHUB_MPV_PROFILE_PINS)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 name)
    list(GET parts 1 url)
    list(GET parts 2 sha)
    list(GET parts 3 path)
    animehub_fetch_pinned("${name}" "${url}" "${sha}" fetched)
    list(APPEND sources "${fetched}")
    list(APPEND outputs "${destination}/${path}")
  endforeach()
  animehub_fetch_pinned("anime4k-${ANIMEHUB_ANIME4K_VERSION}.zip" "${ANIMEHUB_ANIME4K_URL}"
    "${ANIMEHUB_ANIME4K_SHA256}" anime4k_zip)
  # The version in the folder's name makes a new pin stage again: the files keep the zip's dates.
  set(anime4k "${CMAKE_CURRENT_BINARY_DIR}/anime4k-${ANIMEHUB_ANIME4K_VERSION}")
  list(TRANSFORM ANIMEHUB_ANIME4K_SHADERS PREPEND "Anime4K_" OUTPUT_VARIABLE shaders)
  list(TRANSFORM shaders APPEND ".glsl")
  file(ARCHIVE_EXTRACT INPUT "${anime4k_zip}" DESTINATION "${anime4k}" PATTERNS ${shaders})
  foreach(shader IN LISTS shaders)
    if(NOT EXISTS "${anime4k}/${shader}")
      message(FATAL_ERROR "Unexpected layout in ${ANIMEHUB_ANIME4K_URL}: ${shader} missing")
    endif()
    list(APPEND sources "${anime4k}/${shader}")
    list(APPEND outputs "${destination}/scripts/animehub/anime4k/${shader}")
  endforeach()
  foreach(path IN ITEMS mpv.conf input.conf scripts/animehub/main.lua scripts/animehub/anime4k.lua
      scripts/animehub/modernz/main.lua)
    list(APPEND sources "${PROJECT_SOURCE_DIR}/mpv/${path}")
    list(APPEND outputs "${destination}/${path}")
  endforeach()
  # Whole each time: a file the profile no longer has must not stay, as mpv loads what it finds.
  set(commands COMMAND "${CMAKE_COMMAND}" -E rm -rf "${destination}")
  foreach(source output IN ZIP_LISTS sources outputs)
    get_filename_component(folder "${output}" DIRECTORY)
    list(APPEND commands
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${folder}"
      COMMAND "${CMAKE_COMMAND}" -E copy "${source}" "${output}")
  endforeach()
  add_custom_command(OUTPUT ${outputs}
    ${commands}
    DEPENDS ${sources}
    COMMENT "Staging AnimeHub's mpv profile"
    VERBATIM)
  add_custom_target(animehub-mpv-profile ALL DEPENDS ${outputs})
endfunction()
