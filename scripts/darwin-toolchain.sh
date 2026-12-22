# Sourced by the package producers and extracted SDK verifier.
softline_darwin_setting() {
  sed -n "s/^$2:[^=]*=//p" "$1/CMakeCache.txt"
}

# Match the toolchain file's precedence before the producer smoke check.
softline_darwin_defaults() {
  local build=$1 host deployment
  [[ -f "$build/CMakeCache.txt" ]] || return 0
  host=$(softline_darwin_setting "$build" CPKT_OSXCROSS_HOST)
  deployment=$(softline_darwin_setting "$build" CMAKE_OSX_DEPLOYMENT_TARGET)
  if [[ -n $host ]]; then export CPKT_OSXCROSS_HOST="$host"; fi
  if [[ -n $deployment ]]; then export MACOSX_DEPLOYMENT_TARGET="$deployment"; fi
}

# SDK and wrapper names matter even when symlinks resolve to the same file.
# The parent directories may be aliases.
softline_darwin_match() {
  local name=$1 configured=$2 selected=$3
  [[ ${configured##*/} == "${selected##*/}" && ${configured%/*} -ef ${selected%/*} ]] || {
    echo "ERROR: Darwin $name mismatch: configured $configured, selected $selected" >&2
    return 1
  }
}

softline_darwin_tools() {
  local build=$1 mode=$2 compiler linker sdk wrapper tools
  if [[ -f "$build/CMakeCache.txt" ]]; then
    compiler=$(softline_darwin_setting "$build" CMAKE_C_COMPILER)
    linker=$(softline_darwin_setting "$build" CMAKE_LINKER)
    sdk=$(softline_darwin_setting "$build" CMAKE_OSX_SYSROOT)
    if [[ $mode == stage && $(softline_darwin_setting "$build" CMAKE_OSX_ARCHITECTURES) != arm64 ]]; then
      echo "ERROR: reconfigure the Darwin SDK producer for arm64 before staging: $build" >&2
      return 1
    fi
    [[ $compiler == /*/bin/*-clang && $linker == /* && $sdk == /* ]] || {
      echo "ERROR: incomplete Darwin toolchain in $build/CMakeCache.txt" >&2
      return 1
    }
    softline_darwin_defaults "$build"
    if [[ $mode == verify ]]; then
      # Reopen the producer's collection even if the caller now selects another.
      wrapper=${compiler##*/}
      export OSXCROSS_ROOT=${compiler%/bin/*} CPKT_OSXCROSS_HOST=${wrapper%-clang}
      export OSXCROSS_SDKROOT="$sdk"
    fi
  fi
  tools=$("$ROOT_DIR/scripts/cpkt-toolchains.sh" env arm64-apple-darwin) || return $?
  eval "$tools"
  if [[ -n ${compiler:-} ]]; then
    softline_darwin_match compiler "$compiler" "$CPKT_TOOLCHAIN_CC"
    softline_darwin_match linker "$linker" "$CPKT_TOOLCHAIN_LD"
    softline_darwin_match SDK "$sdk" "$CPKT_TOOLCHAIN_SYSROOT"
  fi
}
