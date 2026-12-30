find_package(Qt6 6.12 REQUIRED COMPONENTS Test)

qt_add_library(animehub-test-support STATIC
  support/closed_folder.h
  support/download_test_support.h
  support/fake_anilist.cpp
  support/fake_anilist.h
  support/fake_api.h
  support/fake_transfer_engine.cpp
  support/fake_transfer_engine.h
  support/folder_link.h
  support/http_test_server.cpp
  support/http_test_server.h
  support/library_dump.h
  support/library_test_support.h
  support/real_disks.h
  support/sized_videos.h
)
target_include_directories(animehub-test-support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(animehub-test-support PUBLIC animehub-core Qt6::Core Qt6::Network Qt6::Test)
animehub_configure_target(animehub-test-support)

# Offscreen tests find the system fonts through fontconfig on Linux; Windows points Qt at them.
set(ANIMEHUB_TEST_ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
if(WIN32)
  list(APPEND ANIMEHUB_TEST_ENVIRONMENT "QT_QPA_FONTDIR=C:/Windows/Fonts")
endif()

# One executable per suite keeps failures and timings readable in ctest.
function(animehub_add_test name)
  qt_add_executable(${name} ${ARGN} support/noninteractive_guard.cpp)
  target_link_libraries(${name} PRIVATE animehub-core animehub-test-support Qt6::Test)
  target_compile_definitions(${name} PRIVATE
    ANIMEHUB_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
  )
  animehub_configure_target(${name})
  # qt_standard_project_setup makes every executable a GUI one, and QtTest's plain log does not
  # reach a pipe: console tests with TAP output let ctest show why one failed.
  set_target_properties(${name} PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME ${name} COMMAND ${name} -o -,tap)
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "${ANIMEHUB_TEST_ENVIRONMENT}")
endfunction()

animehub_add_test(api-json-test api_json_test.cpp)
animehub_add_test(autostart-test autostart_test.cpp)
animehub_add_test(in-pool-test in_pool_test.cpp)
animehub_add_test(disk-requests-test disk_requests_test.cpp)
animehub_add_test(api-client-test api_client_test.cpp)
animehub_add_test(library-repository-test library_repository_test.cpp)
animehub_add_test(library-changes-test library_changes_test.cpp)
animehub_add_test(library-news-test library_news_test.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp)
target_include_directories(library-news-test PRIVATE ../src)
target_link_libraries(library-news-test PRIVATE Qt6::Qml Qt6::Gui)
animehub_add_test(work-folders-test work_folders_test.cpp)
animehub_add_test(link-scheme-test link_scheme_test.cpp)
animehub_add_test(backup-test backup_test.cpp)
target_compile_definitions(backup-test PRIVATE
  ANIMEHUB_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
animehub_add_test(mega-test mega_test.cpp)
animehub_add_test(myjd-test myjd_test.cpp)
animehub_add_test(jdownloader-test jdownloader_test.cpp)
animehub_add_test(playlist-tracker-test playlist_tracker_test.cpp)
animehub_add_test(player-sessions-test player_sessions_test.cpp)
animehub_add_test(installed-apps-test installed_apps_test.cpp)
# With players of this computer, only when ANIMEHUB_TEST_PLAYERS names them.
animehub_add_test(real-players-test real_players_test.cpp)
if(WIN32)
  target_link_libraries(player-sessions-test PRIVATE user32)
  target_link_libraries(installed-apps-test PRIVATE advapi32)
elseif(LINUX)
  target_link_libraries(player-sessions-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(remote-service-test remote_service_test.cpp)
animehub_add_test(remote-api-integration-test remote_api_integration_test.cpp)
animehub_add_test(anilist-match-test anilist_match_test.cpp)
animehub_add_test(anilist-plan-test anilist_plan_test.cpp)
animehub_add_test(anilist-service-test anilist_service_test.cpp)
animehub_add_test(update-manifest-test update_manifest_test.cpp)
target_link_libraries(update-manifest-test PRIVATE animehub-monocypher)
animehub_add_test(release-notes-test release_notes_test.cpp)
animehub_add_test(proxy-config-test proxy_config_test.cpp)
animehub_add_test(download-scheduler-test download_scheduler_test.cpp)
animehub_add_test(download-manager-queue-test download_manager_queue_test.cpp)
animehub_add_test(held-sizes-test held_sizes_test.cpp)
animehub_add_test(keep-ahead-test keep_ahead_test.cpp)
animehub_add_test(known-disks-test known_disks_test.cpp)
animehub_add_test(leftovers-test leftovers_test.cpp)
animehub_add_test(download-manager-providers-test download_manager_providers_test.cpp)
animehub_add_test(download-manager-jd-test download_manager_jd_test.cpp)
animehub_add_test(download-manager-jd-launch-test download_manager_jd_launch_test.cpp)
animehub_add_test(ahpack-test ahpack_test.cpp)
target_link_libraries(ahpack-test PRIVATE animehub-monocypher)
target_compile_definitions(ahpack-test PRIVATE
  ANIMEHUB_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
animehub_add_test(update-service-test update_service_test.cpp)
target_link_libraries(update-service-test PRIVATE animehub-monocypher)
target_compile_definitions(update-service-test PRIVATE
  ANIMEHUB_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
)
if(WIN32)
  add_dependencies(update-service-test animehub-updater)
  target_compile_definitions(update-service-test PRIVATE
    ANIMEHUB_UPDATER_EXECUTABLE="$<TARGET_FILE:animehub-updater>"
  )
endif()
animehub_add_test(library-model-test library_model_test.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp)
target_include_directories(library-model-test PRIVATE ../src)
target_link_libraries(library-model-test PRIVATE Qt6::Qml Qt6::Gui)
animehub_add_test(catalog-view-test catalog_view_test.cpp ../src/app/catalog_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp)
target_include_directories(catalog-view-test PRIVATE ../src)
target_link_libraries(catalog-view-test PRIVATE Qt6::Qml Qt6::Gui)
animehub_add_test(display-test display_test.cpp ../src/app/display.cpp ../src/app/schedule.cpp)
target_include_directories(display-test PRIVATE ../src)
animehub_add_test(input-modality-test input_modality_test.cpp ../src/app/input_modality.cpp)
target_include_directories(input-modality-test PRIVATE ../src)
target_link_libraries(input-modality-test PRIVATE Qt6::Quick)
set_tests_properties(input-modality-test PROPERTIES ENVIRONMENT
  "${ANIMEHUB_TEST_ENVIRONMENT}"
)
animehub_add_test(focus-path-test focus_path_test.cpp ../src/app/focus_path.cpp ../src/app/input_modality.cpp)
target_include_directories(focus-path-test PRIVATE ../src)
target_link_libraries(focus-path-test PRIVATE Qt6::Quick)
set_tests_properties(focus-path-test PROPERTIES ENVIRONMENT
  "${ANIMEHUB_TEST_ENVIRONMENT}"
)
animehub_add_test(window-rest-test window_rest_test.cpp ../src/app/window_rest.cpp ../src/app/shell.cpp)
target_include_directories(window-rest-test PRIVATE ../src)
target_link_libraries(window-rest-test PRIVATE Qt6::QuickPrivate)
if(WIN32)
  target_link_libraries(window-rest-test PRIVATE d3d11 dwmapi)
  animehub_add_test(window-rest-d3d11-test window_rest_d3d11_test.cpp ../src/app/window_rest.cpp ../src/app/shell.cpp)
  target_include_directories(window-rest-d3d11-test PRIVATE ../src)
  target_link_libraries(window-rest-d3d11-test PRIVATE Qt6::QuickPrivate d3d11 dwmapi)
elseif(LINUX)
  target_link_libraries(window-rest-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(app-controller-test app_controller_test.cpp
  ../src/app/app_controller.cpp ../src/app/anilist_view.cpp ../src/app/anime_view.cpp
  ../src/app/app_settings.cpp ../src/app/backup_view.cpp ../src/app/card_model.cpp
  ../src/app/catalog_view.cpp ../src/app/display.cpp ../src/app/download_series_model.cpp
  ../src/app/download_requests.cpp ../src/app/downloads_view.cpp ../src/app/episode_model.cpp
  ../src/app/history_view.cpp ../src/app/jdownloader_view.cpp ../src/app/later_view.cpp
  ../src/app/library_model.cpp ../src/app/library_turn.cpp ../src/app/notice_actions.cpp
  ../src/app/notice_posters.cpp ../src/app/notices.cpp ../src/app/proxy_view.cpp
  ../src/app/remote_view.cpp ../src/app/schedule.cpp ../src/app/search_view.cpp
  ../src/app/shell.cpp ../src/app/speed_history.cpp ../src/app/stats_view.cpp
  ../src/app/storage_view.cpp
  ../src/app/title_search.cpp ../src/app/tray_notifier.cpp ../src/app/up_next_view.cpp
  ../src/app/update_view.cpp)
target_include_directories(app-controller-test PRIVATE ../src ../src/app)
target_compile_definitions(app-controller-test PRIVATE
  ANIMEHUB_HOMEPAGE_URL="${PROJECT_HOMEPAGE_URL}"
  ANIMEHUB_ANILIST_CLIENT_ID=""
)
target_link_libraries(app-controller-test PRIVATE animehub-monocypher Qt6::Gui Qt6::Qml Qt6::Widgets)
if(WIN32)
  target_link_libraries(app-controller-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(app-controller-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(ambient-palette-test ambient_palette_test.cpp ../src/app/ambient_palette.cpp)
target_include_directories(ambient-palette-test PRIVATE ../src)
# Qt Quick: a real Image loads the posters the colours share.
target_link_libraries(ambient-palette-test PRIVATE Qt6::Gui Qt6::Qml Qt6::Quick)
animehub_add_test(app-settings-test app_settings_test.cpp ../src/app/app_settings.cpp)
target_include_directories(app-settings-test PRIVATE ../src)
target_link_libraries(app-settings-test PRIVATE Qt6::Qml)
animehub_add_test(library-turn-test library_turn_test.cpp ../src/app/library_turn.cpp)
target_include_directories(library-turn-test PRIVATE ../src ../src/app)
target_link_libraries(library-turn-test PRIVATE Qt6::Widgets)
animehub_add_test(backup-view-test backup_view_test.cpp ../src/app/backup_view.cpp ../src/app/app_settings.cpp ../src/app/display.cpp)
target_include_directories(backup-view-test PRIVATE ../src)
target_link_libraries(backup-view-test PRIVATE Qt6::Qml)
animehub_add_test(rescue-test rescue_test.cpp ../src/app/rescue.cpp ../src/app/backup_view.cpp ../src/app/app_settings.cpp ../src/app/display.cpp)
target_include_directories(rescue-test PRIVATE ../src)
target_link_libraries(rescue-test PRIVATE Qt6::Qml Qt6::Widgets)
animehub_add_test(update-view-test update_view_test.cpp ../src/app/update_view.cpp ../src/app/app_settings.cpp ../src/app/display.cpp)
target_include_directories(update-view-test PRIVATE ../src)
target_link_libraries(update-view-test PRIVATE animehub-monocypher Qt6::Qml)
animehub_add_test(notices-test notices_test.cpp ../src/app/notices.cpp ../src/app/notice_posters.cpp ../src/app/tray_notifier.cpp ../src/app/display.cpp)
target_include_directories(notices-test PRIVATE ../src)
target_link_libraries(notices-test PRIVATE Qt6::Widgets)
animehub_add_test(notice-actions-test notice_actions_test.cpp ../src/app/notice_actions.cpp ../src/app/download_requests.cpp ../src/app/notices.cpp ../src/app/display.cpp)
target_link_libraries(notice-actions-test PRIVATE Qt6::Qml Qt6::Gui)
target_include_directories(notice-actions-test PRIVATE ../src)
animehub_add_test(proxy-view-test proxy_view_test.cpp ../src/app/proxy_view.cpp ../src/app/app_settings.cpp)
target_include_directories(proxy-view-test PRIVATE ../src)
target_link_libraries(proxy-view-test PRIVATE Qt6::Qml)
animehub_add_test(anilist-view-test anilist_view_test.cpp ../src/app/anilist_view.cpp ../src/app/app_settings.cpp ../src/app/display.cpp)
target_include_directories(anilist-view-test PRIVATE ../src)
target_link_libraries(anilist-view-test PRIVATE Qt6::Qml)
animehub_add_test(downloads-view-test downloads_view_test.cpp ../src/app/downloads_view.cpp ../src/app/speed_history.cpp ../src/app/download_requests.cpp ../src/app/download_series_model.cpp ../src/app/display.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(downloads-view-test PRIVATE ../src)
target_link_libraries(downloads-view-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(downloads-view-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(downloads-view-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(speed-curve-test speed_curve_test.cpp ../src/app/speed_curve.cpp ../src/app/speed_history.cpp ../src/app/display.cpp)
target_include_directories(speed-curve-test PRIVATE ../src)
target_link_libraries(speed-curve-test PRIVATE Qt6::Qml Qt6::Quick)
animehub_add_test(disk-away-test disk_away_test.cpp ../src/app/anime_view.cpp ../src/app/backup_view.cpp ../src/app/downloads_view.cpp ../src/app/speed_history.cpp ../src/app/download_series_model.cpp ../src/app/storage_view.cpp ../src/app/history_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/episode_model.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(disk-away-test PRIVATE ../src)
target_link_libraries(disk-away-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(disk-away-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(disk-away-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(history-test history_test.cpp)
animehub_add_test(record-view-test record_view_test.cpp ../src/app/history_view.cpp ../src/app/stats_view.cpp ../src/app/display.cpp)
target_include_directories(record-view-test PRIVATE ../src)
target_link_libraries(record-view-test PRIVATE Qt6::Qml Qt6::Gui)
animehub_add_test(anime-view-test anime_view_test.cpp ../src/app/anime_view.cpp ../src/app/history_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/episode_model.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(anime-view-test PRIVATE ../src)
target_link_libraries(anime-view-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(anime-view-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(anime-view-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(incremental-updates-test incremental_updates_test.cpp ../src/app/anime_view.cpp ../src/app/history_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/episode_model.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(incremental-updates-test PRIVATE ../src)
target_link_libraries(incremental-updates-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(incremental-updates-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(incremental-updates-test PRIVATE Qt6::DBus)
endif()

animehub_add_test(next-season-test next_season_test.cpp)
animehub_add_test(up-next-test up_next_test.cpp)
animehub_add_test(download-requests-test download_requests_test.cpp ../src/app/download_requests.cpp ../src/app/anime_view.cpp ../src/app/history_view.cpp ../src/app/library_model.cpp ../src/app/up_next_view.cpp ../src/app/title_search.cpp ../src/app/episode_model.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(download-requests-test PRIVATE ../src)
target_link_libraries(download-requests-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(download-requests-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(download-requests-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(later-view-test later_view_test.cpp ../src/app/later_view.cpp ../src/app/download_requests.cpp ../src/app/download_series_model.cpp ../src/app/display.cpp ../src/app/app_settings.cpp)
target_include_directories(later-view-test PRIVATE ../src)
target_link_libraries(later-view-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(later-view-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(later-view-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(downloads-selection-test downloads_selection_test.cpp ../src/app/downloads_selection.cpp ../src/app/downloads_view.cpp ../src/app/later_view.cpp ../src/app/speed_history.cpp ../src/app/download_requests.cpp ../src/app/download_series_model.cpp ../src/app/display.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(downloads-selection-test PRIVATE ../src)
target_link_libraries(downloads-selection-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(downloads-selection-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(downloads-selection-test PRIVATE Qt6::DBus)
endif()
animehub_add_test(up-next-view-test up_next_view_test.cpp ../src/app/up_next_view.cpp ../src/app/download_requests.cpp ../src/app/display.cpp)
target_include_directories(up-next-view-test PRIVATE ../src)
target_link_libraries(up-next-view-test PRIVATE Qt6::Qml Qt6::Gui)
animehub_add_test(storage-cleaner-test storage_cleaner_test.cpp)
animehub_add_test(storage-view-test storage_view_test.cpp ../src/app/storage_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp)
target_include_directories(storage-view-test PRIVATE ../src)
target_link_libraries(storage-view-test PRIVATE Qt6::Qml Qt6::Gui)
animehub_add_test(search-view-test search_view_test.cpp ../src/app/search_view.cpp ../src/app/catalog_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp)
target_include_directories(search-view-test PRIVATE ../src)
target_link_libraries(search-view-test PRIVATE Qt6::Qml Qt6::Gui)

animehub_add_test(watch-next-test watch_next_test.cpp ../src/app/anime_view.cpp ../src/app/history_view.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp ../src/app/episode_model.cpp ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp ../src/app/shell.cpp ../src/app/app_settings.cpp)
target_include_directories(watch-next-test PRIVATE ../src)
target_link_libraries(watch-next-test PRIVATE Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(watch-next-test PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(watch-next-test PRIVATE Qt6::DBus)
endif()

# Not a test: run by hand on a copy of a library to measure a background refresh (see its header).
qt_add_executable(library-refresh-probe library_refresh_probe.cpp ../src/app/library_model.cpp ../src/app/download_requests.cpp ../src/app/title_search.cpp
  ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp
  ../src/app/downloads_view.cpp ../src/app/speed_history.cpp ../src/app/download_series_model.cpp ../src/app/shell.cpp
  ../src/app/app_settings.cpp)
target_include_directories(library-refresh-probe PRIVATE ../src)
target_link_libraries(library-refresh-probe PRIVATE animehub-core animehub-test-support Qt6::Test
  Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(library-refresh-probe PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(library-refresh-probe PRIVATE Qt6::DBus)
endif()
animehub_configure_target(library-refresh-probe)
set_target_properties(library-refresh-probe PROPERTIES WIN32_EXECUTABLE FALSE)

# Not a test: run by hand to count what a library asks the API in a day (see its header).
qt_add_executable(library-day-probe library_day_probe.cpp)
target_link_libraries(library-day-probe PRIVATE animehub-core animehub-test-support Qt6::Test)
animehub_configure_target(library-day-probe)
set_target_properties(library-day-probe PROPERTIES WIN32_EXECUTABLE FALSE)

# The controls and QML components on their own, as Qt Quick Test cases.
find_package(Qt6 6.12 REQUIRED COMPONENTS QuickTest)
qt_add_executable(qml-components-test qml_components_test.cpp support/noninteractive_guard.cpp)
target_link_libraries(qml-components-test PRIVATE Qt6::Qml Qt6::Quick Qt6::QuickTest animehub-controls animehub-controlsplugin)
target_compile_definitions(qml-components-test PRIVATE
  QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml"
)
animehub_configure_target(qml-components-test)
set_target_properties(qml-components-test PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME qml-components-test COMMAND qml-components-test -o -,tap)
set_tests_properties(qml-components-test PROPERTIES ENVIRONMENT
  "${ANIMEHUB_TEST_ENVIRONMENT}"
)
qt_add_executable(controls-test controls_test.cpp support/noninteractive_guard.cpp)
target_link_libraries(controls-test PRIVATE Qt6::Qml Qt6::QuickTest Qt6::QuickControls2 animehub-controls animehub-controlsplugin)
target_compile_definitions(controls-test PRIVATE
  QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/controls"
)
animehub_configure_target(controls-test)
set_target_properties(controls-test PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME controls-test COMMAND controls-test -o -,tap)
set_tests_properties(controls-test PROPERTIES ENVIRONMENT
  "${ANIMEHUB_TEST_ENVIRONMENT}"
)
# The real engines: the bundled ones on Windows, the system's on Linux.
if(WIN32 AND ANIMEHUB_BUNDLE_ENGINES)
  set(ANIMEHUB_TEST_ARIA2 "${PROJECT_BINARY_DIR}/engines/aria2/aria2c.exe")
  set(ANIMEHUB_TEST_MPV "${PROJECT_BINARY_DIR}/engines/mpv/mpv.exe")
elseif(LINUX)
  find_program(ANIMEHUB_TEST_ARIA2 aria2c REQUIRED)
  find_program(ANIMEHUB_TEST_MPV mpv REQUIRED)
endif()
if(ANIMEHUB_TEST_ARIA2)
  animehub_add_test(aria2-test aria2_test.cpp)
  animehub_add_test(download-manager-test download_manager_test.cpp)
  animehub_add_test(player-test player_test.cpp)
  foreach(test IN ITEMS aria2-test download-manager-test player-test)
    target_compile_definitions(${test} PRIVATE
      ANIMEHUB_ARIA2_EXECUTABLE="${ANIMEHUB_TEST_ARIA2}"
      ANIMEHUB_MPV_EXECUTABLE="${ANIMEHUB_TEST_MPV}"
    )
  endforeach()
  # With AnimeHub's mpv profile as the build stages it.
  add_dependencies(player-test animehub-mpv-profile)
  target_compile_definitions(player-test PRIVATE
    ANIMEHUB_MPV_PROFILE="${PROJECT_BINARY_DIR}/engines/mpv-profile"
  )
  # Schedule the longest suites first when ctest runs in parallel.
  set_tests_properties(player-test PROPERTIES COST 60)
  set_tests_properties(download-manager-test PROPERTIES COST 50)
  set_tests_properties(aria2-test PROPERTIES COST 40)
endif()
set_tests_properties(download-manager-jd-launch-test PROPERTIES COST 80)
set_tests_properties(download-manager-jd-test PROPERTIES COST 70)
set_tests_properties(backup-test PROPERTIES COST 45)
set_tests_properties(remote-service-test PROPERTIES COST 30)
set_tests_properties(api-client-test anime-view-test qml-components-test PROPERTIES COST 20)

if(LINUX)
  animehub_add_test(platform-linux-test platform_linux_test.cpp)
  animehub_add_test(notifier-test notifier_linux_test.cpp)
  target_link_libraries(notifier-test PRIVATE Qt6::DBus)
elseif(WIN32)
  animehub_add_test(notifier-test notifier_win_test.cpp)
  target_compile_definitions(notifier-test PRIVATE
    ANIMEHUB_INSTALLER_SCRIPT="${PROJECT_SOURCE_DIR}/installer/AnimeHub.iss"
  )
  target_link_libraries(notifier-test PRIVATE advapi32 ole32 oleaut32 runtimeobject)
  animehub_add_test(trash-test trash_win_test.cpp)
  # They make disks, and Windows attends to one at a time.
  set_tests_properties(trash-test known-disks-test disk-away-test PROPERTIES RESOURCE_LOCK disks)
endif()

# Not a test: run by hand to measure a queue of 1,000 episodes (see its header).
qt_add_executable(download-queue-probe download_queue_probe.cpp ../src/app/library_model.cpp ../src/app/title_search.cpp
  ../src/app/card_model.cpp ../src/app/display.cpp ../src/app/schedule.cpp
  ../src/app/downloads_view.cpp ../src/app/speed_history.cpp ../src/app/download_series_model.cpp ../src/app/shell.cpp
  ../src/app/anime_view.cpp ../src/app/history_view.cpp ../src/app/episode_model.cpp
  ../src/app/app_settings.cpp ../src/app/download_requests.cpp)
target_include_directories(download-queue-probe PRIVATE ../src)
target_compile_definitions(download-queue-probe PRIVATE
  ANIMEHUB_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
)
target_link_libraries(download-queue-probe PRIVATE animehub-core animehub-test-support Qt6::Test
  Qt6::Qml Qt6::Gui)
if(WIN32)
  target_link_libraries(download-queue-probe PRIVATE dwmapi)
elseif(LINUX)
  target_link_libraries(download-queue-probe PRIVATE Qt6::DBus)
endif()
animehub_configure_target(download-queue-probe)
set_target_properties(download-queue-probe PROPERTIES WIN32_EXECUTABLE FALSE)
