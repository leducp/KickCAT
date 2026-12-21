#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

source "$SCRIPT_DIR/lib/log.sh"

# Usage
if [ $# -lt 2 ]; then
    echo "Usage: $0 <board-name> <nuttx-src-path> [build-name]"
    echo "Boards supported: xmc4800-relax, arduino-due, freedom-k64f"
    exit 1
fi

BOARD="$1"
nuttx_src="$(realpath "$2")"
BUILD_NAME="${3:-${BOARD}}"

kickcat_src="$(realpath "$SCRIPT_DIR/..")"
build_dir="${kickcat_src}/build_${BUILD_NAME}"

# Board-to-path + config mapping
case "$BOARD" in

"xmc4800-relax")
    BOARD_PATH="arm/xmc4/xmc4800-relax"
    DEFCONFIG_SRC="${kickcat_src}/examples/slave/xmc4800/xmc4800-relax/nuttx/board/defconfig"
    CONFIG_NAME="kickcat"
    ;;

"arduino-due")
    BOARD_PATH="arm/sam34/arduino-due"
    DEFCONFIG_SRC="${kickcat_src}/examples/slave/lan9252/arduino-due/nuttx/board/defconfig"
    CONFIG_NAME="kickcat"
    ;;

"freedom-k64f")
    BOARD_PATH="arm/kinetis/freedom-k64f"
    DEFCONFIG_SRC="${kickcat_src}/examples/slave/lan9252/freedom-k64f/nuttx/board/defconfig"
    CONFIG_NAME="kickcat"
    ;;

*)
    error "Unknown board: $BOARD"
    exit 1
    ;;
esac

info "Board:        $BOARD"
info "Config Name:  $CONFIG_NAME"
info "Defconfig:    $DEFCONFIG_SRC"
info "NuttX src:    $nuttx_src"
info "Build dir:    $build_dir"

mkdir -p "$build_dir"

step "Configuring NuttX"
make -C "$nuttx_src" distclean || true

# Board patches are reverted after the export so the NuttX tree, and the CI cache of it, stays pristine.
# The ceiling stops git from using an enclosing repository, where it silently skips the patched paths.
applied_patches=()
nuttx_git() {
    GIT_CEILING_DIRECTORIES="$(dirname "$nuttx_src")" git -C "$nuttx_src" "$@"
}
revert_patches() {
    local i
    for (( i=${#applied_patches[@]}-1; i>=0; i-- )); do
        nuttx_git apply --reverse "${applied_patches[i]}"
        info "NuttX patch reverted: $(basename "${applied_patches[i]}")"
    done
    applied_patches=()
}
trap revert_patches EXIT

patch_dir="$(dirname "$(dirname "$DEFCONFIG_SRC")")/patches"
shopt -s nullglob
for patch in "$patch_dir"/*.patch; do
    if nuttx_git apply --reverse --check "$patch" 2>/dev/null; then
        info "NuttX patch already applied: $(basename "$patch")"
    else
        nuttx_git apply "$patch"
        applied_patches+=("$patch")
        success "NuttX patch applied: $(basename "$patch")"
    fi
done
shopt -u nullglob

NUTTX_CONFIG_PATH="$nuttx_src/boards/${BOARD_PATH}/configs/${CONFIG_NAME}"
mkdir -p "$NUTTX_CONFIG_PATH"
cp "$DEFCONFIG_SRC" "$NUTTX_CONFIG_PATH/defconfig"

"$nuttx_src/tools/configure.sh" -l -E "${BOARD}:${CONFIG_NAME}"
success "NuttX configured."

step "Exporting NuttX"
make -C "$nuttx_src" export -j$(nproc)

rm -rf "${build_dir}/nuttx-export"
mkdir -p "${build_dir}/nuttx-export"

tar xf "$nuttx_src"/nuttx-export-*.tar.gz \
    --strip-components=1 \
    -C "${build_dir}/nuttx-export"
success "NuttX exported."
revert_patches

step "Building KickCAT slave for $BOARD"
cmake \
    -B "${build_dir}" \
    -S "${kickcat_src}" \
    -DCMAKE_TOOLCHAIN_FILE="${build_dir}/nuttx-export/scripts/toolchain.cmake" \
    -DBOARD_NAME="${BOARD}"

cmake --build "${build_dir}" -- -j$(nproc)

echo ""
printf "${GREEN}${BOLD}Done!${RESET} Output: ${build_dir}\n"
echo ""
