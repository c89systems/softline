include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/softline_verified_archive.cmake")

# libmdf is only for examples and integration tests. It must never be linked
# by a Softline library target or appear in exported package metadata.
set(SOFTLINE_TEST_LIBMDF_PIN_VERSION "0.24.0")

function(softline_test_libmdf_supported output)
  if(SL_TARGET_ID MATCHES
      "^(x86_64-linux-gnu|x86_64-linux-musl|aarch64-linux-gnu|aarch64-linux-musl|armhf-linux-gnu|armhf-linux-musl|arm64-apple-darwin)$")
    set(${output} TRUE PARENT_SCOPE)
  else()
    set(${output} FALSE PARENT_SCOPE)
  endif()
endfunction()

function(softline_find_test_libmdf workspace)
  set(_softline_libmdf_name
    "libmdf-${SOFTLINE_TEST_LIBMDF_PIN_VERSION}-${SL_TARGET_ID}")
  if(SL_TARGET_ID STREQUAL "x86_64-linux-gnu")
    set(_softline_libmdf_sha "145def8e44726ea0cffd8ebd54acc7546619c089ae8670d191365f51663ad5f9")
  elseif(SL_TARGET_ID STREQUAL "x86_64-linux-musl")
    set(_softline_libmdf_sha "97ae084501f80d8fbe48154dae7a7054c8df0ac998eddcbcb97feee438eee6a5")
  elseif(SL_TARGET_ID STREQUAL "aarch64-linux-gnu")
    set(_softline_libmdf_sha "d53800e227145ebdee5e8c867b9e84cf493fdee324553a2b3a79d0971199e864")
  elseif(SL_TARGET_ID STREQUAL "aarch64-linux-musl")
    set(_softline_libmdf_sha "ff09e0d870d7e1996fed78e44b36d236560d5d54cd34e8c04090ecc45e17b6da")
  elseif(SL_TARGET_ID STREQUAL "armhf-linux-gnu")
    set(_softline_libmdf_sha "bad30c14b2dd39d7980989a6039235c7cb03a4513f174c6649b7dfa846df15e1")
  elseif(SL_TARGET_ID STREQUAL "armhf-linux-musl")
    set(_softline_libmdf_sha "6a012a66f71bfd3ff2ae36b8a2042ba5678a415b40ed8abeca3904a442d842f3")
  else()
    set(_softline_libmdf_sha "f181136c66b2352125a7ca8288716916efc059f19ca9be0c284df9181ceb6303")
  endif()

  softline_verified_archive(
    "libmdf"
    "https://github.com/c89systems/libmdf/releases/download/v${SOFTLINE_TEST_LIBMDF_PIN_VERSION}/${_softline_libmdf_name}.tar.gz"
    "${_softline_libmdf_sha}" "${_softline_libmdf_name}.tar.gz" _softline_libmdf_archive)

  set(_softline_libmdf_cache_root
    "${workspace}/.cache")
  set(_softline_libmdf_extract
    "${_softline_libmdf_cache_root}/deps-build/${SL_TARGET_ID}/libmdf")
  set(_softline_libmdf_root
    "${_softline_libmdf_cache_root}/deps/${SL_TARGET_ID}/libmdf/install")
  set(_softline_libmdf_contract
    "${_softline_libmdf_cache_root}/dependency-contracts/${SL_TARGET_ID}/libmdf.txt")
  set(_softline_libmdf_contract_value
    "version=${SOFTLINE_TEST_LIBMDF_PIN_VERSION}\narchive_sha256=${_softline_libmdf_sha}\n")
  set(libmdf_DIR "${_softline_libmdf_root}/lib/cmake/libmdf")
  foreach(path "${_softline_libmdf_extract}" "${_softline_libmdf_root}" "${_softline_libmdf_contract}")
    softline_check_generated_path("${workspace}" "${path}")
  endforeach()
  set(_softline_libmdf_stale FALSE)
  if(NOT EXISTS "${_softline_libmdf_contract}")
    set(_softline_libmdf_stale TRUE)
  else()
    file(READ "${_softline_libmdf_contract}" _softline_libmdf_existing_contract)
    if(NOT _softline_libmdf_existing_contract STREQUAL _softline_libmdf_contract_value)
      set(_softline_libmdf_stale TRUE)
    endif()
  endif()
  if(NOT EXISTS "${libmdf_DIR}/libmdfConfigVersion.cmake" OR
     NOT EXISTS "${libmdf_DIR}/libmdfConfig.cmake")
    set(_softline_libmdf_stale TRUE)
  endif()
  if(_softline_libmdf_stale)
    file(REMOVE_RECURSE "${_softline_libmdf_extract}" "${_softline_libmdf_root}")
    file(MAKE_DIRECTORY "${_softline_libmdf_extract}" "${_softline_libmdf_root}")
    file(ARCHIVE_EXTRACT INPUT "${_softline_libmdf_archive}"
      DESTINATION "${_softline_libmdf_extract}")
    set(_softline_libmdf_archive_root
      "${_softline_libmdf_extract}/${_softline_libmdf_name}")
    if(NOT EXISTS "${_softline_libmdf_archive_root}/lib/cmake/libmdf/libmdfConfigVersion.cmake" OR
       NOT EXISTS "${_softline_libmdf_archive_root}/lib/cmake/libmdf/libmdfConfig.cmake")
      message(FATAL_ERROR
        "libmdf SDK archive is missing CMake package metadata: ${_softline_libmdf_archive_root}")
    endif()
    file(COPY "${_softline_libmdf_archive_root}/" DESTINATION "${_softline_libmdf_root}")
    # Release archives normalize timestamps. Mark replaced SDK inputs as new
    # so existing consumers rebuild against the new headers and libraries.
    file(GLOB_RECURSE _softline_libmdf_inputs LIST_DIRECTORIES FALSE
      "${_softline_libmdf_root}/include/*" "${_softline_libmdf_root}/lib/*")
    file(TOUCH ${_softline_libmdf_inputs})
    get_filename_component(_softline_libmdf_contract_dir
      "${_softline_libmdf_contract}" DIRECTORY)
    file(MAKE_DIRECTORY "${_softline_libmdf_contract_dir}")
    file(WRITE "${_softline_libmdf_contract}" "${_softline_libmdf_contract_value}")
  endif()
  # libmdf accepts API baselines within its minor release line.
  find_package(libmdf 0.24.0 CONFIG REQUIRED
    PATHS "${_softline_libmdf_root}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
  set(SOFTLINE_TEST_LIBMDF_RUNTIME_ROOT "${_softline_libmdf_root}" PARENT_SCOPE)
endfunction()
