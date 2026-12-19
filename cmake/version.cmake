# Writes OUT (version.h) with the git version of SRC: "v0.1.0-3-g83be890" (+ "-dirty" when files are
# changed) and the commit date. Run at every build; the file is rewritten only when the text changes.
execute_process(COMMAND git -c safe.directory=* describe --tags --always --dirty
                WORKING_DIRECTORY "${SRC}" OUTPUT_VARIABLE V OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git -c safe.directory=* log -1 --format=%cs
                WORKING_DIRECTORY "${SRC}" OUTPUT_VARIABLE D OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT V)
  set(V "unknown")
endif()
if(NOT D)
  set(D "unknown date")
endif()
set(TEXT "#define BRIG_VERSION \"${V}\"\n#define BRIG_VERSION_DATE \"${D}\"\n")
if(EXISTS "${OUT}")
  file(READ "${OUT}" OLD)
endif()
if(NOT "${OLD}" STREQUAL "${TEXT}")
  file(WRITE "${OUT}" "${TEXT}")
endif()
