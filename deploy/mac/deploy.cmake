# SPDX-FileCopyrightText: (C) 2024 Chris Rizzitello <sithlord48@gmail.com>
# SPDX-License-Identifier: MIT

# HACK This is set when the files is included so its the real path
# calling CMAKE_CURRENT_LIST_DIR after include would return the wrong scope var
set(MY_DIR ${CMAKE_CURRENT_LIST_DIR})
set(OSX_BUNDLE ${BUILD_OSX_BUNDLE})

set(OS_STRING "macos-${BUILD_ARCHITECTURE}")

if (OSX_BUNDLE)
  set(_codesign_identity "-")
  set(_codesign_options)
  if (APPLE_CODESIGN_DEV AND NOT APPLE_CODESIGN_DEV STREQUAL "-")
    set(_codesign_identity "${APPLE_CODESIGN_DEV}")
    set(_codesign_options "-hardened-runtime -timestamp")
  endif()
  string(CONFIGURE [[
    set(_app_bundle "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/@CMAKE_PROJECT_PROPER_NAME@.app")
    execute_process(
      COMMAND "@DEPLOYQT@" "${_app_bundle}"
        "-executable=${_app_bundle}/Contents/MacOS/@CMAKE_PROJECT_NAME@-core"
        "-codesign=@_codesign_identity@" @_codesign_options@
      COMMAND_ERROR_IS_FATAL ANY
    )
  ]] _deploy_code @ONLY)
  install(CODE "${_deploy_code}")
  set(CPACK_PACKAGE_ICON "${MY_DIR}/dmg-volume.icns")
  set(CPACK_DMG_BACKGROUND_IMAGE "${MY_DIR}/dmg-background.tiff")
  set(CPACK_DMG_DS_STORE_SETUP_SCRIPT "${MY_DIR}/generate_ds_store.applescript")
  set(CPACK_DMG_VOLUME_NAME "${CMAKE_PROJECT_PROPER_NAME}")
  set(CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE ON)
  set(CPACK_GENERATOR "DragNDrop")
endif()
