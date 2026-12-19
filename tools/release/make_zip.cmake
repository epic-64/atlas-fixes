# Run by the release_zip target. Puts only the files named here into the zip, so nothing from
# the game folder (settings, logs, keys) can end up in it.
set(stage "${OUT}/${NAME}")
file(REMOVE_RECURSE "${stage}")
file(MAKE_DIRECTORY "${stage}")
file(COPY_FILE "${DLL}" "${stage}/version.dll")
configure_file("${SOURCE}/tools/release/INSTALL.txt.in" "${stage}/INSTALL.txt" @ONLY NEWLINE_STYLE WIN32)

if(EXISTS "${SOURCE}/LICENSE")
    file(COPY_FILE "${SOURCE}/LICENSE" "${stage}/LICENSE.txt")
else()
    message(WARNING "No LICENSE in the repo: the zip has none for atlas-fixes itself.")
endif()

set(notices "atlas-fixes contains the following software.\n")
foreach(part "MinHook|${MINHOOK}" "Dear ImGui|${IMGUI}" "Lucide icons|${LUCIDE}" "JSON for Modern C++|${JSON}")
    string(REPLACE "|" ";" part "${part}")
    list(GET part 0 title)
    list(GET part 1 path)
    file(READ "${path}" text)
    string(APPEND notices "\n\n======== ${title} ========\n\n${text}")
endforeach()
file(WRITE "${stage}/THIRD-PARTY-LICENSES.txt" "${notices}")

set(zip "${OUT}/${NAME}.zip")
file(REMOVE "${zip}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${zip}" --format=zip "${NAME}"
    WORKING_DIRECTORY "${OUT}" COMMAND_ERROR_IS_FATAL ANY)
file(SHA256 "${zip}" hash)
file(WRITE "${zip}.sha256" "${hash}  ${NAME}.zip\n")
message(STATUS "${zip}")
message(STATUS "SHA-256 ${hash}")
