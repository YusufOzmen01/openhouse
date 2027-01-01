# Directories in place of optional files used to throw on the replay thread.
set(home "${CMAKE_CURRENT_BINARY_DIR}/replay-discovery")
file(MAKE_DIRECTORY "${home}/openvr/openvrpaths.vrpath" "${home}/steamapps/libraryfolders.vdf")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=STEAMVR_PATH
  "HOME=${home}" "XDG_CONFIG_HOME=${home}" "LH_STEAM_ROOT=${home}"
  "${LHTOOL}" session "${CAPTURE}" --steam-db - --to 0.15
  RESULT_VARIABLE result OUTPUT_VARIABLE events)
if(NOT result STREQUAL "0" OR NOT events MATCHES "LHR-002169E6 activated as tracker")
  message(FATAL_ERROR "Replay failed (${result}) or did not activate the tracker: ${events}")
endif()
