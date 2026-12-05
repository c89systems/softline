include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/softline_verified_archive.cmake")

# Cache released demo SDKs independently of the Softline SDK and its consumers.
function(softline_demo_cbor_sdk repository stem version package digest output)
  set(name "${stem}-${version}-${SL_TARGET_ID}")
  softline_verified_archive(
    "${repository} TCP demo SDK"
    "https://github.com/c89systems/${repository}/releases/download/v${version}/${name}.tar.gz"
    "${digest}" "${name}.tar.gz" archive)

  set(directory "${PROJECT_SOURCE_DIR}/.cache/deps/${SL_TARGET_ID}/tcp-demo/${stem}-${digest}")
  set(config "${directory}/${name}/lib/cmake/${package}")
  softline_check_generated_path("${PROJECT_SOURCE_DIR}" "${directory}")
  if(NOT EXISTS "${directory}/.ready" OR NOT EXISTS "${config}/${package}Config.cmake")
    file(REMOVE_RECURSE "${directory}")
    file(MAKE_DIRECTORY "${directory}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${directory}")
    if(NOT EXISTS "${config}/${package}Config.cmake")
      message(FATAL_ERROR "${name}: SDK archive is missing its ${package} CMake config")
    endif()
    file(TOUCH "${directory}/.ready")
  endif()
  set(${output} "${directory}/${name}" PARENT_SCOPE)
endfunction()

function(softline_find_demo_cbor)
  set(SL_CBOR_SDK_PREFIXES "" CACHE STRING "Override the TCP demo C89Cbor, lonejson and cpkt SDK prefixes")
  set(prefixes ${SL_CBOR_SDK_PREFIXES})
  if(NOT prefixes AND NOT C89Cbor_DIR AND "$ENV{C89Cbor_DIR}" STREQUAL "")
    # Each row pins the published libcbor 0.3.0, lonejson 0.52.0 and cpkt 0.8.0
    # archives for one target, in that order.
    set(digests_x86_64-linux-gnu
      af4a6f847242798b38267e26b3e884be21282168ec87f5f8f86af27661c36013
      027df3144203d42a9a46636d8979742d4c5dc48885a40545df5c3c8f874bf74e
      7a9f2c1de42beec5fb324ac9c8b5a8005c17fb98003d9625eb5ad5ad228ba941)
    set(digests_x86_64-linux-musl
      f9cc7eda0245956255753acb138302cbc1a861fc47a05c851e552d9f9bf1ac47
      677dc4cd1ce94f44e96b6137ebf4191f979193d754e374da8e3bb1d0869efeab
      9f768f99fa1933adfa0ae5fa8d8f13d1b0c9136047adc72e36a1970d7932772e)
    set(digests_aarch64-linux-gnu
      c3570f71c4df615ffdc800b1a0b74227b2bf7fb7ffdc094b0e3da141688992d3
      30bf2990cc8c605c789aa18dc51d3b47b73d5dc8b95307d0dbe815eac5b578fd
      fd34aaefe2642f548990c7c53d2463e8104004d8e55e38bc2ba63399b28fee43)
    set(digests_aarch64-linux-musl
      9e527b86c1376b1d90f7c57392f91f7abd4ff5e81a7721a3e000db12c61525b9
      f6f8f158f813e701b09f655307f6322bffafbe297ea5a1c3f0650aeb52c6cb45
      533e75c266416a721bad6dd50126d25575c776e663b8d32686f491fdff80451b)
    set(digests_armhf-linux-gnu
      1211ac507879cb1e0663cdfb49f28f2aed9e226950de959dc28867f9d97c8544
      9fe955a3bcb11d168047df88281fb1e9f9c45bb3967618fc1703408ec8a12135
      4066a6fba75cc48baead943431be0b6fb55a290a48ed8b1405f9e068de5e10d0)
    set(digests_armhf-linux-musl
      b4e906620bddde027d758de9d0a77ae0b7d86d11cc5ae12aeb0473c4259ae0d9
      b9a9d13d4f734cf3f54d22ce283f7a3830fc5767129c605d8139bcf66a3c9108
      f0412151082a3e99f141dd19f0a8040ba1c507695f6df270e72aa4b62e2c58c5)
    set(digests_arm64-apple-darwin
      bd026f2504c367cc3d29829f593897343b210a0674d92fc13b9d5ab564c15cbd
      0a480ec6c4703e37f6371725e481f925d2841f5d2316d166a6c50e223032ed9e
      25e912cf05614810de3c4d8afbde0bad9dd9033a87443256aef6073f1a432b62)
    set(digests ${digests_${SL_TARGET_ID}})
    if(digests)
      list(POP_FRONT digests cbor_digest json_digest cpkt_digest)
      softline_demo_cbor_sdk(libcbor libcbor "0.3.0" C89Cbor "${cbor_digest}" cbor)
      softline_demo_cbor_sdk(lonejson liblonejson "0.52.0" lonejson "${json_digest}" json)
      softline_demo_cbor_sdk(cpkt cpkt "0.8.0" CpktCore "${cpkt_digest}" cpkt)
      set(prefixes "${cbor}" "${json}" "${cpkt}")
      set(C89Cbor_DIR "${cbor}/lib/cmake/C89Cbor")
      set(lonejson_DIR "${json}/lib/cmake/lonejson")
      set(CpktCore_DIR "${cpkt}/lib/cmake/CpktCore")
    endif()
  endif()
  list(PREPEND CMAKE_PREFIX_PATH ${prefixes})
  list(PREPEND CMAKE_FIND_ROOT_PATH ${prefixes})
  find_package(C89Cbor 0.2.0 CONFIG REQUIRED)
endfunction()
