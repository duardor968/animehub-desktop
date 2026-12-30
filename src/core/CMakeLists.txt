add_library(animehub-monocypher STATIC
  ../../third_party/monocypher/monocypher.c
  ../../third_party/monocypher/monocypher-ed25519.c
)
set_target_properties(animehub-monocypher PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(animehub-monocypher PUBLIC
  "${PROJECT_SOURCE_DIR}/third_party/monocypher"
)
if(MSVC)
  target_compile_options(animehub-monocypher PRIVATE /W0)
else()
  target_compile_options(animehub-monocypher PRIVATE -w)
endif()

add_library(animehub-zstd-dec STATIC
  ../../third_party/zstd/zstddeclib.c
)
set_target_properties(animehub-zstd-dec PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(animehub-zstd-dec PUBLIC
  "${PROJECT_SOURCE_DIR}/third_party/zstd"
)
if(MSVC)
  target_compile_options(animehub-zstd-dec PRIVATE /W0)
else()
  target_compile_options(animehub-zstd-dec PRIVATE -w)
endif()

qt_add_library(animehub-core STATIC
  api/api_client.cpp
  api/api_client.h
  api/api_json.cpp
  api/api_json.h
  api/api_types.cpp
  api/api_types.h
  api/response_cache.cpp
  api/response_cache.h
  backup/backup_archive.cpp
  backup/backup_archive.h
  backup/backup_service.cpp
  backup/backup_service.h
  backup/file_search.cpp
  backup/file_search.h
  backup/library_copy.cpp
  backup/library_copy.h
  backup/portable.cpp
  backup/portable.h
  backup/recover.cpp
  backup/recover.h
  backup/restore.cpp
  backup/restore.h
  backup/settings_copy.cpp
  backup/settings_copy.h
  downloads/aria2.cpp
  downloads/aria2.h
  downloads/transfer_engine.h
  downloads/download_scheduler.cpp
  downloads/download_scheduler.h
  downloads/jdownloader.cpp
  downloads/jdownloader.h
  downloads/keep_ahead.cpp
  downloads/keep_ahead.h
  downloads/held_sizes.cpp
  downloads/held_sizes.h
  downloads/known_disks.cpp
  downloads/known_disks.h
  downloads/leftovers.cpp
  downloads/leftovers.h
  downloads/download_manager_jd.cpp
  downloads/download_manager.cpp
  downloads/download_manager.h
  downloads/download_repository.cpp
  downloads/download_repository.h
  downloads/download_types.h
  downloads/mega.cpp
  downloads/mega.h
  downloads/myjdownloader.cpp
  downloads/myjdownloader.h
  downloads/pixeldrain.cpp
  downloads/pixeldrain.h
  integrations/anilist_client.cpp
  integrations/anilist_client.h
  integrations/anilist_match.cpp
  integrations/anilist_match.h
  integrations/anilist_plan.cpp
  integrations/anilist_plan.h
  integrations/anilist_repository.cpp
  integrations/anilist_repository.h
  integrations/anilist_service.cpp
  integrations/anilist_service.h
  integrations/anilist_sign_in.cpp
  integrations/anilist_sign_in.h
  library/change_log.cpp
  library/change_log.h
  library/history.cpp
  library/disk_requests.cpp
  library/disk_requests.h
  library/history.h
  library/library_service.cpp
  library/library_service.h
  library/library_before.cpp
  library/library_repository.cpp
  library/library_repository.h
  library/library_types.cpp
  library/library_types.h
  library/next_season.cpp
  library/next_season.h
  library/storage_cleaner.cpp
  library/storage_cleaner.h
  library/up_next.cpp
  library/up_next.h
  library/waiting_undos.cpp
  library/waiting_undos.h
  library/whereabouts.h
  library/work_change.cpp
  library/work_folders.cpp
  library/work_folders.h
  network/proxy_config.cpp
  network/proxy_config.h
  playback/mpv_session.cpp
  playback/mpv_session.h
  playback/playback_session.cpp
  playback/playback_session.h
  playback/player.cpp
  playback/player.h
  playback/playlist.cpp
  playback/playlist.h
  playback/playlist_tracker.cpp
  playback/playlist_tracker.h
  playback/vlc_session.cpp
  playback/vlc_session.h
  platform/aes.h
  platform/autostart.h
  platform/link_scheme.h
  platform/credentials.h
  platform/file_lock.h
  platform/file_use.h
  platform/graphics_adapter.h
  platform/installed_apps.cpp
  platform/installed_apps.h
  platform/notifier.h
  platform/player_window.h
  platform/process_job.h
  platform/system_proxy.h
  platform/trash.h
  platform/volume.h
  remote/remote_service.cpp
  remote/remote_service.h
  storage/database.cpp
  storage/database.h
  update/ahpack.cpp
  update/ahpack.h
  update/release_notes.cpp
  update/release_notes.h
  update/update_http.cpp
  update/update_http.h
  update/update_keys.h
  update/update_manifest.cpp
  update/update_manifest.h
  update/update_service.cpp
  update/update_service.h
  update/update_types.h
  update/zsync_delta.cpp
  update/zsync_delta.h
  util/file_names.cpp
  util/file_names.h
  util/in_pool.h
  util/title_order.cpp
  util/title_order.h
)

if(WIN32)
  target_sources(animehub-core PRIVATE
    platform/aes_win.cpp platform/autostart_win.cpp platform/credentials_win.cpp
    platform/file_lock_win.cpp platform/file_use_win.cpp
    platform/graphics_adapter_win.cpp platform/native_path_win.h
    platform/installed_apps_win.cpp platform/message_window.h platform/message_window_win.cpp
    platform/notifier_win.cpp platform/notifier_win.h platform/player_window_win.cpp
    playback/mpc_session.cpp playback/mpc_session.h
    platform/link_scheme_win.cpp
    platform/process_job_win.cpp platform/system_proxy_win.cpp platform/trash_win.cpp
    platform/volume_win.cpp)
  target_link_libraries(animehub-core PRIVATE bcrypt advapi32 dxgi ole32 oleaut32 rstrtmgr
    runtimeobject shell32 shlwapi user32 winhttp wtsapi32)
elseif(LINUX)
  # AES from OpenSSL's libcrypto and secrets in the desktop's keyring (Secret Service).
  find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBSECRET REQUIRED IMPORTED_TARGET libsecret-1)
  target_sources(animehub-core PRIVATE
    platform/aes_linux.cpp platform/autostart_linux.cpp platform/credentials_linux.cpp
    platform/link_scheme_linux.cpp
    platform/file_lock_linux.cpp platform/file_use_linux.cpp
    platform/graphics_adapter_linux.cpp
    platform/installed_apps_linux.cpp platform/notifier_linux.cpp
    platform/player_window_linux.cpp
    platform/process_job_linux.cpp platform/system_proxy_linux.cpp platform/trash_linux.cpp
    platform/volume_linux.cpp
    playback/mpris_session.cpp playback/mpris_session.h)
  target_link_libraries(animehub-core PRIVATE OpenSSL::Crypto PkgConfig::LIBSECRET Qt6::DBus)
  # The desktop entry, icon and autostart entry share this name.
  target_compile_definitions(animehub-core PUBLIC ANIMEHUB_APP_ID="io.github.duardor968.AnimeHub")
else()
  message(FATAL_ERROR "AnimeHub Desktop has no platform backend for ${CMAKE_SYSTEM_NAME}.")
endif()

target_include_directories(animehub-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(animehub-core
  PUBLIC
    Qt6::Core
    Qt6::Network
    Qt6::Sql
  PRIVATE
    animehub-monocypher
    animehub-zstd-dec
)
target_compile_definitions(animehub-core PUBLIC
  ANIMEHUB_VERSION="${PROJECT_VERSION}"
)
animehub_configure_target(animehub-core)
