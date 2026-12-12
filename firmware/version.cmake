# The firmware's version: the number in firmware/VERSION and the commit it was
# built from, as semantic versioning writes build metadata: 1.0.0+80132de, and
# 1.0.0+80132de.dirty when built with changes not yet committed. The number is
# for people, the commit says exactly what is inside.
#
# Include before project(): ESP-IDF takes PROJECT_VER from there.

set(_firmware_dir ${CMAKE_CURRENT_LIST_DIR})
file(STRINGS ${_firmware_dir}/VERSION _number LIMIT_COUNT 1)
string(STRIP "${_number}" _number)

execute_process(COMMAND git rev-parse --short=7 HEAD
                WORKING_DIRECTORY ${_firmware_dir}
                OUTPUT_VARIABLE _commit OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE _no_git ERROR_QUIET)
if(_no_git)
    set(PROJECT_VER "${_number}")
else()
    execute_process(COMMAND git diff --quiet HEAD
                    WORKING_DIRECTORY ${_firmware_dir}
                    RESULT_VARIABLE _dirty)
    set(PROJECT_VER "${_number}+${_commit}")
    if(_dirty)
        string(APPEND PROJECT_VER ".dirty")
    endif()
    # A commit or a change of the number configures again, so the version is never stale.
    execute_process(COMMAND git rev-parse --absolute-git-dir
                    WORKING_DIRECTORY ${_firmware_dir}
                    OUTPUT_VARIABLE _git_dir OUTPUT_STRIP_TRAILING_WHITESPACE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 ${_firmware_dir}/VERSION ${_git_dir}/HEAD ${_git_dir}/index)
endif()
