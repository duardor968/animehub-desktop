cmake_minimum_required(VERSION 4.0)

project(
  AnimeHubDesktop
  VERSION 1.0.0
  DESCRIPTION "Native AnimeHub desktop application"
  HOMEPAGE_URL "https://github.com/duardor968/animehub-desktop"
  LANGUAGES C CXX
)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ANIMEHUB_ENABLE_CLANG_TIDY "Run clang-tidy while compiling" OFF)
# The public identifier of AnimeHub on AniList (not a secret). Without it, AniList does not exist in
# the app.
set(ANIMEHUB_ANILIST_CLIENT_ID "" CACHE STRING
  "Client ID from anilist.co/settings/developer, redirecting to animehub://anilist")
option(ANIMEHUB_BUNDLE_ENGINES "Download and verify aria2 and mpv next to the executable" ON)

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Network Sql Qml Quick QuickControls2 Widgets)
if(LINUX)
  # Desktop notifications and "show in folder" go over the session bus.
  find_package(Qt6 6.12 REQUIRED COMPONENTS DBus)
endif()

# MSVC exposes the evolving C++26 mode as /std:c++latest. CMake does not
# map CXX26 to that flag yet, so keep the requested standard exact and provide
# the missing compiler mapping locally.
if(MSVC)
  set(CMAKE_CXX26_STANDARD_COMPILE_OPTION "/std:c++latest")
  set(CMAKE_CXX26_EXTENSION_COMPILE_OPTION "/std:c++latest")
  set(CMAKE_CXX_STANDARD_LATEST 26)
  list(APPEND CMAKE_CXX_COMPILE_FEATURES cxx_std_26)
endif()

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
qt_standard_project_setup(REQUIRES 6.12)

if(ANIMEHUB_ENABLE_CLANG_TIDY)
  find_program(CLANG_TIDY_EXECUTABLE NAMES clang-tidy REQUIRED)
  if(MSVC)
    set(ANIMEHUB_CLANG_TIDY_COMMAND
      "${CLANG_TIDY_EXECUTABLE};--extra-arg-before=/std:c++latest;--extra-arg-before=/Zc:__cplusplus"
    )
  else()
    set(ANIMEHUB_CLANG_TIDY_COMMAND "${CLANG_TIDY_EXECUTABLE}")
  endif()
endif()

function(animehub_configure_target target)
  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4 /permissive- /Zc:__cplusplus /utf-8 /external:anglebrackets /external:W0
      /wd4702) # unreachable code: reported inside Qt's templates
  else()
    # GCC also reports the members a designated initializer leaves to their defaults, which is
    # how this code builds its value types; MSVC and Clang do not.
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic
      $<$<CXX_COMPILER_ID:GNU>:-Wno-missing-field-initializers>)
  endif()
  target_compile_definitions(${target} PRIVATE
    QT_NO_CAST_FROM_ASCII
    QT_NO_URL_CAST_FROM_STRING
    QT_NO_NARROWING_CONVERSIONS_IN_CONNECT
  )
  if(ANIMEHUB_ENABLE_CLANG_TIDY)
    set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${ANIMEHUB_CLANG_TIDY_COMMAND}")
  endif()
endfunction()

add_subdirectory(src/core)

if(WIN32)
  add_subdirectory(src/updater)
endif()

if(ANIMEHUB_BUNDLE_ENGINES AND WIN32)
  include(cmake/Engines.cmake)
  animehub_stage_engines("${PROJECT_BINARY_DIR}/engines")
endif()
# AnimeHub's mpv profile, for the bundled mpv and for the system's on Linux.
include(cmake/Pinned.cmake)
animehub_stage_mpv_profile("${PROJECT_BINARY_DIR}/engines/mpv-profile")

add_subdirectory(qml/controls)

qt_add_executable(animehub-desktop WIN32
  src/app/ambient_palette.cpp
  src/app/ambient_palette.h
  src/app/anilist_view.cpp
  src/app/anilist_view.h
  src/app/anime_view.cpp
  src/app/anime_view.h
  src/app/app_controller.cpp
  src/app/app_controller.h
  src/app/app_settings.cpp
  src/app/app_settings.h
  src/app/backup_view.cpp
  src/app/backup_view.h
  src/app/rescue.cpp
  src/app/rescue.h
  src/app/card_model.cpp
  src/app/card_model.h
  src/app/catalog_view.cpp
  src/app/catalog_view.h
  src/app/connection_pace.h
  src/app/display.cpp
  src/app/display.h
  src/app/download_requests.cpp
  src/app/download_requests.h
  src/app/download_series_model.cpp
  src/app/download_series_model.h
  src/app/downloads_selection.cpp
  src/app/downloads_selection.h
  src/app/downloads_view.cpp
  src/app/downloads_view.h
  src/app/episode_model.cpp
  src/app/episode_model.h
  src/app/focus_path.cpp
  src/app/focus_path.h
  src/app/glyph_provider.cpp
  src/app/glyph_provider.h
  src/app/history_view.cpp
  src/app/history_view.h
  src/app/input_modality.cpp
  src/app/input_modality.h
  src/app/jdownloader_view.cpp
  src/app/jdownloader_view.h
  src/app/later_view.cpp
  src/app/later_view.h
  src/app/library_model.cpp
  src/app/library_model.h
  src/app/library_turn.cpp
  src/app/library_turn.h
  src/app/proxy_view.cpp
  src/app/proxy_view.h
  src/app/remote_view.cpp
  src/app/remote_view.h
  src/app/main.cpp
  src/app/notice_actions.cpp
  src/app/notice_actions.h
  src/app/notice_posters.cpp
  src/app/notice_posters.h
  src/app/notices.cpp
  src/app/notices.h
  src/app/notify_snapshot.h
  src/app/row_reconcile.h
  src/app/schedule.cpp
  src/app/schedule.h
  src/app/search_view.cpp
  src/app/search_view.h
  src/app/shell.cpp
  src/app/shell.h
  src/app/speed_curve.cpp
  src/app/speed_curve.h
  src/app/speed_history.cpp
  src/app/speed_history.h
  src/app/stats_view.cpp
  src/app/stats_view.h
  src/app/storage_view.cpp
  src/app/storage_view.h
  src/app/title_search.cpp
  src/app/title_search.h
  src/app/tray_notifier.cpp
  src/app/tray_notifier.h
  src/app/up_next_view.cpp
  src/app/up_next_view.h
  src/app/update_view.cpp
  src/app/update_view.h
  src/app/window_rest.cpp
  src/app/window_rest.h
)
if(WIN32)
  configure_file(src/app/animehub.rc.in "${CMAKE_CURRENT_BINARY_DIR}/animehub.rc" @ONLY)
  target_sources(animehub-desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/animehub.rc")
endif()

set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(animehub-desktop
  URI AnimeHub
  VERSION 1.0
  QML_FILES
    qml/Main.qml
    qml/Theme.qml
    qml/CloseDialog.qml
    qml/SettingsDialog.qml
    qml/UpdateRestartDialog.qml
    qml/anime/AboutPanel.qml
    qml/anime/AnimeActions.qml
    qml/anime/AnimeHero.qml
    qml/anime/AnimePage.qml
    qml/anime/EpisodeMenu.qml
    qml/anime/EpisodeRow.qml
    qml/anime/EpisodeStep.qml
    qml/anime/EpisodesHeading.qml
    qml/anime/HistoryDialog.qml
    qml/anime/NoteDialog.qml
    qml/anime/PageBox.qml
    qml/anime/Pager.qml
    qml/anime/PositionDialog.qml
    qml/anime/RangeDialog.qml
    qml/anime/ScoreStars.qml
    qml/anime/SelectionBar.qml
    qml/anime/SeriesSettings.qml
    qml/anime/Synopsis.qml
    qml/anime/UpNextCard.qml
    qml/catalog/CatalogCard.qml
    qml/catalog/CatalogPage.qml
    qml/catalog/WorkMenu.qml
    qml/components/ActionMenu.qml
    qml/components/BackLink.qml
    qml/components/Backdrop.qml
    qml/components/Bone.qml
    qml/components/Card.qml
    qml/components/CardBones.qml
    qml/components/ChosenBar.qml
    qml/components/ConfirmDialog.qml
    qml/components/DialogFoot.qml
    qml/components/EdgeProgress.qml
    qml/components/EmptyState.qml
    qml/components/EpisodeCard.qml
    qml/components/FileDrag.qml
    qml/components/FranchiseStack.qml
    qml/components/Glide.qml
    qml/components/Glyph.qml
    qml/components/LazyPage.qml
    qml/components/Late.qml
    qml/components/LibraryRibbon.qml
    qml/components/LinkText.qml
    qml/components/MenuEntry.qml
    qml/components/MenuField.qml
    qml/components/ModalDialog.qml
    qml/components/NewBadge.qml
    qml/components/Notice.qml
    qml/components/NoticeAction.qml
    qml/components/OfflineNotice.qml
    qml/components/PageHeading.qml
    qml/components/Picture.qml
    qml/components/PictureFrame.qml
    qml/components/PinnedBar.qml
    qml/components/PlayDisc.qml
    qml/components/PosterCard.qml
    qml/components/RisingBar.qml
    qml/components/SelectionMark.qml
    qml/components/SheetShadow.qml
    qml/components/Shelf.qml
    qml/components/StateChip.qml
    qml/components/TabsScrim.qml
    qml/components/Toast.qml
    qml/components/ViewSwitch.qml
    qml/components/WideTile.qml
    qml/downloads/ChosenSeries.qml
    qml/downloads/DownloadBar.qml
    qml/downloads/DownloadOffer.qml
    qml/downloads/DownloadsHeader.qml
    qml/downloads/DownloadsPage.qml
    qml/downloads/EpisodeLine.qml
    qml/downloads/EpisodeList.qml
    qml/downloads/HourField.qml
    qml/downloads/JDownloaderSetup.qml
    qml/downloads/LaterMenu.qml
    qml/downloads/LaterStart.qml
    qml/downloads/LaterTools.qml
    qml/downloads/LeadSeries.qml
    qml/downloads/LimitPopup.qml
    qml/downloads/PendingRow.qml
    qml/downloads/ProblemButton.qml
    qml/downloads/SchedulePopup.qml
    qml/downloads/SectionHeading.qml
    qml/downloads/SeriesMenu.qml
    qml/downloads/SeriesRow.qml
    qml/downloads/SeriesSection.qml
    qml/downloads/SpeedFigures.qml
    qml/downloads/SpeedHorizon.qml
    qml/downloads/StateLine.qml
    qml/downloads/TaskMenu.qml
    qml/downloads/TransportButton.qml
    qml/history/Figure.qml
    qml/history/GenreBars.qml
    qml/history/HistoryDiary.qml
    qml/history/HistoryPage.qml
    qml/history/HistoryRow.qml
    qml/history/StatisticsPane.qml
    qml/history/TimeBars.qml
    qml/history/YearFact.qml
    qml/history/YearImageDialog.qml
    qml/history/YearPane.qml
    qml/library/CreateFranchiseDialog.qml
    qml/library/FeaturedCard.qml
    qml/library/FirstSteps.qml
    qml/library/FoldTransitions.qml
    qml/library/FranchiseMenu.qml
    qml/library/FranchisePage.qml
    qml/library/GridPlace.qml
    qml/library/HomeDiscovery.qml
    qml/library/LibraryGrid.qml
    qml/library/LibraryHome.qml
    qml/library/LibraryList.qml
    qml/library/LibraryPage.qml
    qml/library/LibraryPosters.qml
    qml/library/LibraryRemovalDialog.qml
    qml/library/LibraryTable.qml
    qml/library/PlaylistMenu.qml
    qml/library/PlaylistPage.qml
    qml/library/PlaylistRow.qml
    qml/library/PlaylistShelf.qml
    qml/library/SelectionActions.qml
    qml/library/UpcomingAgenda.qml
    qml/schedule/DayTabs.qml
    qml/schedule/NowMark.qml
    qml/schedule/SchedulePage.qml
    qml/schedule/SchedulePosterCard.qml
    qml/schedule/ScheduleRow.qml
    qml/search/SearchPanel.qml
    qml/search/SearchRow.qml
    qml/settings/AboutPage.qml
    qml/settings/AniListPage.qml
    qml/settings/AppearanceSettingsPage.qml
    qml/settings/BackupSection.qml
    qml/settings/ChangelogDialog.qml
    qml/settings/CleanupDialog.qml
    qml/settings/DiskBar.qml
    qml/settings/DownloadsSettingsPage.qml
    qml/settings/EpisodeSearchDialog.qml
    qml/settings/FranchisePosterChoice.qml
    qml/settings/GeneralSettingsPage.qml
    qml/settings/LibrarySettingsPage.qml
    qml/settings/LinkedDevicesPage.qml
    qml/settings/MatchesDialog.qml
    qml/settings/NativeSpeedLimit.qml
    qml/settings/NetworkSettingsPage.qml
    qml/settings/PlaybackSettingsPage.qml
    qml/settings/RestoreDialog.qml
    qml/settings/SampleChoice.qml
    qml/settings/SettingChoice.qml
    qml/settings/SettingField.qml
    qml/settings/SettingRow.qml
    qml/settings/SettingSwitch.qml
    qml/settings/SettingsPage.qml
    qml/settings/StoragePage.qml
    qml/settings/ThemeChoice.qml
    qml/settings/UpdateFoot.qml
    qml/settings/UpdateSection.qml
    qml/settings/WorkLine.qml
    qml/settings/WorkList.qml
    qml/settings/Working.qml
    qml/settings/WorksDialog.qml
  RESOURCES
    assets/animehub.png
    qml/components/shaders/backdrop.frag.qsb
    qml/components/shaders/picture.frag.qsb
    qml/components/shaders/shadow.frag.qsb
    qml/downloads/shaders/speed.frag.qsb
    qml/downloads/shaders/speed.vert.qsb
)

# Offline-first release notes, from docs/novedades and the `v*` git tags, into `:/AnimeHub/releases.json`.
file(GLOB ANIMEHUB_RELEASE_NOTES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/docs/novedades/*.md")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ANIMEHUB_RELEASE_NOTES})
find_package(Python3 COMPONENTS Interpreter QUIET)
set(ANIMEHUB_RELEASE_NOTES_JSON "${CMAKE_CURRENT_BINARY_DIR}/generated/releases.json")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(Python3_Interpreter_FOUND)
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate-release-notes.py"
      --repo "${CMAKE_CURRENT_SOURCE_DIR}"
      --output "${ANIMEHUB_RELEASE_NOTES_JSON}"
      --current-version "${PROJECT_VERSION}"
    RESULT_VARIABLE ANIMEHUB_RELEASE_NOTES_RC
  )
  if(NOT ANIMEHUB_RELEASE_NOTES_RC EQUAL 0 AND NOT EXISTS "${ANIMEHUB_RELEASE_NOTES_JSON}")
    file(WRITE "${ANIMEHUB_RELEASE_NOTES_JSON}" "{\"releases\": []}\n")
  endif()
else()
  if(NOT EXISTS "${ANIMEHUB_RELEASE_NOTES_JSON}")
    file(WRITE "${ANIMEHUB_RELEASE_NOTES_JSON}" "{\"releases\": []}\n")
  endif()
endif()
qt_add_resources(animehub-desktop release_notes
  PREFIX "/AnimeHub"
  BASE "${CMAKE_CURRENT_BINARY_DIR}/generated"
  FILES "${ANIMEHUB_RELEASE_NOTES_JSON}"
)

target_include_directories(animehub-desktop PRIVATE src/app)
add_dependencies(animehub-desktop animehub-mpv-profile)
if(WIN32)
  target_link_libraries(animehub-desktop PRIVATE d3d11 dwmapi)
elseif(LINUX)
  include(cmake/IconFont.cmake)
  animehub_add_icon_font(animehub-desktop)
  target_link_libraries(animehub-desktop PRIVATE Qt6::DBus)
endif()
# Only for src/app/window_rest.cpp, which finds the texts already drawn, and for
# src/app/smoke_driver.h, which draws a window that is never on the screen.
find_package(Qt6 6.12 REQUIRED COMPONENTS QuickPrivate)
target_link_libraries(animehub-desktop PRIVATE Qt6::QuickPrivate)
target_link_libraries(animehub-desktop
  PRIVATE
    animehub-core
    animehub-controls
    animehub-controlsplugin
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Widgets
)
animehub_configure_target(animehub-desktop)
target_compile_definitions(animehub-desktop PRIVATE
  ANIMEHUB_HOMEPAGE_URL="${PROJECT_HOMEPAGE_URL}"
  ANIMEHUB_ANILIST_CLIENT_ID="${ANIMEHUB_ANILIST_CLIENT_ID}"
)
if(DEFINED ANIMEHUB_ARIA2_VERSION)
  target_compile_definitions(animehub-desktop PRIVATE
    ANIMEHUB_ARIA2_VERSION="${ANIMEHUB_ARIA2_VERSION}"
  )
endif()
if(DEFINED ANIMEHUB_MPV_VERSION)
  target_compile_definitions(animehub-desktop PRIVATE
    ANIMEHUB_MPV_VERSION="${ANIMEHUB_MPV_VERSION}"
  )
endif()
if(WIN32)
  set_target_properties(animehub-desktop PROPERTIES OUTPUT_NAME "AnimeHub")
else()
  # Lowercase, as Linux programs are; "AnimeHub" is also the QML module's build folder.
  set_target_properties(animehub-desktop PROPERTIES OUTPUT_NAME "animehub")
endif()

if(WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Release")
  include(cmake/Deploy.cmake)
  animehub_deploy_runtime(animehub-desktop)
endif()

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
