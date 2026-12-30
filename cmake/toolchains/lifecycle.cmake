# Direct consumers of a toolchain file use the same vendored helpers as presets.
get_filename_component(_softline_scripts "${CMAKE_CURRENT_LIST_DIR}/../../scripts" ABSOLUTE)
set(CPKT_LIFECYCLE_SCRIPTS_DIR "${_softline_scripts}" CACHE PATH "Lifecycle helpers")
set(_softline_resolver "${CPKT_LIFECYCLE_SCRIPTS_DIR}/cpkt-toolchains.sh")
if(NOT IS_ABSOLUTE "${CPKT_LIFECYCLE_SCRIPTS_DIR}" OR NOT EXISTS "${_softline_resolver}")
  message(FATAL_ERROR "Missing lifecycle resolver: ${_softline_resolver}")
endif()
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CPKT_LIFECYCLE_SCRIPTS_DIR)
list(REMOVE_DUPLICATES CMAKE_TRY_COMPILE_PLATFORM_VARIABLES)
