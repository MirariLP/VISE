#!/usr/bin/env bash
# Packages a self-contained Linux x64 VISE drop-in runner bundle tarball.
#
# Builds <out_dir>/VISE-Linux-Runner-Bundle-<version>-linux-x64.tar.gz containing:
#   - Install-VISE.sh (1-step Linux / SteamOS / PengVIn installer)
#   - README-LINUX.txt (do not import .so files as PengVIn launcher plugins)
#   - libvise_core.so
#   - plugins/libvise-luau.so (unless --no-luau)
#   - plugins/hello.so (if built and unless --no-hello)
#   - profiles/1.0.2.1.json
#   - profiles/natives.1.0.2.1.json
#   - scripts/lib/*.luau (vise_helpers.luau, math_helpers.luau, entity_meta.luau, prompt_hub.luau, ...) and scripts/lib/*.png (the UI kit's atlas)
#   - scripts/examples/*.luau (including perf_hud.luau) and scripts/examples/ui_kit_examples/*.png (the UI kit examples' pictures)
#   - sdk/vscode/* (tasks.json, vise.ini.schema.json, settings, snippets)
#   - sdk/luau/vise.d.luau
#   - plugins/locales/README.txt and plugins/locales/*.json (official VISE Menu packs)
#   - vise.ini
#   - vise-bundle.json
#   - README.md (from docs/linux-runner-guide.md)
#   - docs/compat-layer.md, docs/modder-dx.md
#   - LICENSE (plus licenses/Luau.txt if Luau source license is present)
#   - SHA256SUMS.txt
#
# Verifies ELF64 x86-64 headers via readelf/file and validates archive inventory
# and SHA-256 digests before finishing.

set -euo pipefail

usage() {
    cat <<'USAGE'
Usage:
  ./scripts/package-linux-bundle.sh [options]

Options:
  --build-dir <dir>    CMake build directory (default: build)
  --out-dir <dir>      Output directory for the .tar.gz archive (default: <build-dir>/dist)
  --version <ver>      Bundle version (default: parsed from CMakeLists.txt; leading 'v' stripped)
  --no-luau            Omit plugins/libvise-luau.so from the bundle
  --no-hello           Omit optional plugins/hello.so even if built
  -h, --help           Show this help message
USAGE
}

die() {
    printf 'Error: %s\n' "$1" >&2
    exit 1
}

warn() {
    printf 'Warning: %s\n' "$1" >&2
}

detect_cmake_version() {
    local cmake_file="$1"
    local ver=""
    if [ -f "$cmake_file" ]; then
        ver="$(sed -nE 's/^[[:space:]]*project\([[:space:]]*VISE[[:space:]]+VERSION[[:space:]]+([0-9]+(\.[0-9]+)*).*/\1/p' "$cmake_file" | head -n 1)"
    fi
    if [ -n "$ver" ]; then
        printf '%s' "$ver"
    else
        printf '0.1.0'
    fi
}

resolve_path() {
    local input="$1"
    local fallback_base="$2"
    local candidate="$input"

    case "$input" in
        /*|[A-Za-z]:/*|[A-Za-z]:\\*)
            ;;
        *)
            if [ -e "$input" ]; then
                candidate="$(pwd -P)/$input"
            elif [ -n "$fallback_base" ] && [ -e "${fallback_base}/${input}" ]; then
                candidate="${fallback_base}/${input}"
            else
                candidate="$(pwd -P)/$input"
            fi
            ;;
    esac

    if [ -d "$candidate" ]; then
        (cd -- "$candidate" && pwd -P)
    else
        local parent base abs_parent
        parent="$(dirname -- "$candidate")"
        base="$(basename -- "$candidate")"
        if [ -d "$parent" ]; then
            abs_parent="$(cd -- "$parent" && pwd -P)"
            printf '%s/%s' "${abs_parent%/}" "$base"
        else
            printf '%s' "$candidate"
        fi
    fi
}

sha256_of_file() {
    local file_path="$1"
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$file_path" | awk '{print tolower($1)}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$file_path" | awk '{print tolower($1)}'
    else
        die "Neither 'sha256sum' nor 'shasum' is available."
    fi
}

verify_sha256sums_file() {
    local sums_file="$1"
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum -c "$sums_file" >/dev/null
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 -c "$sums_file" >/dev/null
    else
        die "Neither 'sha256sum' nor 'shasum' is available."
    fi
}

verify_elf64_x86_64() {
    local file_path="$1"
    local label="$2"
    local checked=0

    [ -f "$file_path" ] || die "$label not found at '$file_path'."
    [ -s "$file_path" ] || die "$label is empty: '$file_path'."

    if command -v readelf >/dev/null 2>&1; then
        local hdr
        hdr="$(readelf -h "$file_path" 2>&1)" || die "readelf failed on $label ('$file_path'): $hdr"
        printf '%s\n' "$hdr" | grep -Eq 'Class:[[:space:]]+ELF64' \
            || die "$label is not an ELF64 binary ('$file_path')."
        printf '%s\n' "$hdr" | grep -Eq "Data:[[:space:]]+2's complement, little endian" \
            || die "$label is not little-endian ELF64 ('$file_path')."
        printf '%s\n' "$hdr" | grep -Eq 'Type:[[:space:]]+DYN[[:space:]]*\(' \
            || die "$label is not an ELF shared object (DYN) ('$file_path')."
        printf '%s\n' "$hdr" | grep -Eq 'Machine:[[:space:]]+Advanced Micro Devices X86-64' \
            || die "$label is not x86-64 ('$file_path')."
        checked=1
    fi

    if command -v file >/dev/null 2>&1; then
        local finfo
        finfo="$(file -Lb "$file_path" 2>&1)" || die "file(1) failed on $label ('$file_path'): $finfo"
        printf '%s\n' "$finfo" | grep -Eq 'ELF 64-bit LSB (shared object|pie executable), x86-64' \
            || die "$label failed ELF64 x86-64 verification: $finfo"
        checked=1
    fi

    if [ "$checked" -eq 0 ]; then
        die "Neither 'readelf' nor 'file' is available to verify ELF64 x86-64 headers on $label."
    fi
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd -P)"

BUILD_DIR="build"
OUT_DIR=""
VERSION=""
INCLUDE_LUAU=1
INCLUDE_HELLO=1

while [ "$#" -gt 0 ]; do
    case "$1" in
        --build-dir)
            [ "$#" -ge 2 ] || die "Missing value for --build-dir"
            BUILD_DIR="$2"
            shift 2
            ;;
        --build-dir=*)
            BUILD_DIR="${1#*=}"
            shift
            ;;
        --out-dir)
            [ "$#" -ge 2 ] || die "Missing value for --out-dir"
            OUT_DIR="$2"
            shift 2
            ;;
        --out-dir=*)
            OUT_DIR="${1#*=}"
            shift
            ;;
        --version)
            [ "$#" -ge 2 ] || die "Missing value for --version"
            VERSION="$2"
            shift 2
            ;;
        --version=*)
            VERSION="${1#*=}"
            shift
            ;;
        --no-luau)
            INCLUDE_LUAU=0
            shift
            ;;
        --no-hello)
            INCLUDE_HELLO=0
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "Unknown argument: $1 (use --help for usage)"
            ;;
    esac
done

if [ -z "$VERSION" ]; then
    VERSION="$(detect_cmake_version "${REPO_ROOT}/CMakeLists.txt")"
fi
if [[ "$VERSION" =~ ^v[0-9] ]]; then
    VERSION="${VERSION#v}"
fi
if [[ ! "$VERSION" =~ ^[0-9A-Za-z][0-9A-Za-z._-]{0,63}$ ]]; then
    die "Invalid --version '$VERSION': expected 1-64 characters from [0-9A-Za-z._-]."
fi

[ -n "$BUILD_DIR" ] || die "Invalid --build-dir: path must not be empty."
if [ -n "${SOURCE_DATE_EPOCH:-}" ] && [[ ! "$SOURCE_DATE_EPOCH" =~ ^[0-9]+$ ]]; then
    die "Invalid SOURCE_DATE_EPOCH '${SOURCE_DATE_EPOCH}': expected a non-negative integer."
fi

BUILD_ROOT="$(resolve_path "$BUILD_DIR" "$REPO_ROOT")"
if [ -z "$OUT_DIR" ]; then
    OUT_ROOT="${BUILD_ROOT}/dist"
else
    OUT_ROOT="$(resolve_path "$OUT_DIR" "")"
fi

CORE_SO="${BUILD_ROOT}/adapters/linux_preload/libvise_core.so"
LUAU_SO="${BUILD_ROOT}/plugins/luau/libvise-luau.so"
PROFILE_JSON="${REPO_ROOT}/profiles/1.0.2.1.json"
NATIVES_JSON="${REPO_ROOT}/profiles/natives.1.0.2.1.json"
LIB_DIR="${REPO_ROOT}/scripts/lib"
HELPERS_LUAU="${LIB_DIR}/vise_helpers.luau"
MATH_HELPERS_LUAU="${LIB_DIR}/math_helpers.luau"
ENTITY_META_LUAU="${LIB_DIR}/entity_meta.luau"
PROMPT_HUB_LUAU="${LIB_DIR}/prompt_hub.luau"
EXAMPLES_DIR="${REPO_ROOT}/scripts/examples"
PERF_HUD_LUAU="${EXAMPLES_DIR}/perf_hud.luau"
VSCODE_DIR="${REPO_ROOT}/sdk/vscode"
LUAU_TYPES_FILE="${REPO_ROOT}/sdk/luau/vise.d.luau"
GUIDE_MD="${REPO_ROOT}/docs/linux-runner-guide.md"
COMPAT_LAYER_MD="${REPO_ROOT}/docs/compat-layer.md"
MODDER_DX_MD="${REPO_ROOT}/docs/modder-dx.md"
LICENSE_FILE="${REPO_ROOT}/LICENSE"
VALIDATOR_PY="${REPO_ROOT}/scripts/validate-luau-scripts.py"
ABI_PATCHES="${REPO_ROOT}/docs/ragetools-pr-patches.json"
MANAGE_PY="${REPO_ROOT}/scripts/vise-manage.py"
MANAGE_SH="${REPO_ROOT}/scripts/vise-manage.sh"
MANAGE_PS1="${REPO_ROOT}/scripts/vise-manage.ps1"
INSTALL_SH="${REPO_ROOT}/scripts/Install-VISE.sh"

# plugins/hello-asi/CMakeLists.txt builds hello.asi on all platforms (PREFIX "", OUTPUT_NAME "hello", SUFFIX ".asi"),
# producing an ELF64 x86-64 shared object on Linux; also check .so variants in case the target suffix changes.
HELLO_SO=""
if [ "$INCLUDE_HELLO" -eq 1 ]; then
    for candidate in \
        "${BUILD_ROOT}/plugins/hello-asi/hello.so" \
        "${BUILD_ROOT}/plugins/hello-asi/libhello.so" \
        "${BUILD_ROOT}/plugins/hello-asi/hello.asi"
    do
        if [ -f "$candidate" ]; then
            HELLO_SO="$candidate"
            break
        fi
    done
    if [ -z "$HELLO_SO" ]; then
        warn "hello-asi plugin not found under '${BUILD_ROOT}/plugins/hello-asi'; omitting plugins/hello.so."
    fi
fi

LUAU_LICENSE=""
if [ "$INCLUDE_LUAU" -eq 1 ]; then
    for candidate in \
        "${BUILD_ROOT}/_deps/vise_luau-src/LICENSE.txt" \
        "${BUILD_ROOT}/_deps/vise_luau-src/LICENSE"
    do
        if [ -f "$candidate" ]; then
            LUAU_LICENSE="$candidate"
            break
        fi
    done
fi

# Collect shared Luau library modules, example scripts, and VS Code Modder Kit deterministically.
LIB_FILES=()
if [ -d "$LIB_DIR" ]; then
    while IFS= read -r lib_file; do
        [ -n "$lib_file" ] && LIB_FILES+=("$lib_file")
    # make-ui-kit-atlas.py --swf output is made from the player's own game: never shipped.
    done < <(find "$LIB_DIR" -maxdepth 1 -type f \( -name '*.luau' -o -name '*.png' \) \
        ! -name 'ui_kit_font_game.luau' ! -name 'ui_kit_atlas_game.png' | LC_ALL=C sort)
fi

EXAMPLE_FILES=()
if [ -d "$EXAMPLES_DIR" ]; then
    while IFS= read -r example_file; do
        [ -n "$example_file" ] && EXAMPLE_FILES+=("$example_file")
    done < <(find "$EXAMPLES_DIR" -maxdepth 1 -type f -name '*.luau' | LC_ALL=C sort)
fi

# Pictures the UI kit examples show; they sit beside the examples, as the examples expect.
EXAMPLE_PICTURE_FILES=()
if [ -d "$EXAMPLES_DIR/ui_kit_examples" ]; then
    while IFS= read -r picture_file; do
        [ -n "$picture_file" ] && EXAMPLE_PICTURE_FILES+=("$picture_file")
    done < <(find "$EXAMPLES_DIR/ui_kit_examples" -maxdepth 1 -type f -name '*.png' | LC_ALL=C sort)
fi

VSCODE_FILES=()
if [ -d "$VSCODE_DIR" ]; then
    while IFS= read -r vscode_file; do
        [ -n "$vscode_file" ] && VSCODE_FILES+=("$vscode_file")
    done < <(find "$VSCODE_DIR" -maxdepth 1 -type f | LC_ALL=C sort)
fi

# Pre-flight check for required inputs.
MISSING=()
[ -f "$CORE_SO" ] || MISSING+=("libvise_core.so (expected at '${CORE_SO}')")
if [ "$INCLUDE_LUAU" -eq 1 ] && [ ! -f "$LUAU_SO" ]; then
    MISSING+=("plugins/libvise-luau.so (expected at '${LUAU_SO}')")
fi
[ -f "$PROFILE_JSON" ] || MISSING+=("profiles/1.0.2.1.json (expected at '${PROFILE_JSON}')")
[ -f "$NATIVES_JSON" ] || MISSING+=("profiles/natives.1.0.2.1.json (expected at '${NATIVES_JSON}')")
[ -f "$HELPERS_LUAU" ] || MISSING+=("scripts/lib/vise_helpers.luau (expected at '${HELPERS_LUAU}')")
[ -f "$MATH_HELPERS_LUAU" ] || MISSING+=("scripts/lib/math_helpers.luau (expected at '${MATH_HELPERS_LUAU}')")
[ -f "$ENTITY_META_LUAU" ] || MISSING+=("scripts/lib/entity_meta.luau (expected at '${ENTITY_META_LUAU}')")
[ -f "$PROMPT_HUB_LUAU" ] || MISSING+=("scripts/lib/prompt_hub.luau (expected at '${PROMPT_HUB_LUAU}')")
[ "${#LIB_FILES[@]}" -gt 0 ] || MISSING+=("scripts/lib/*.luau (none found in '${LIB_DIR}')")
[ -f "$PERF_HUD_LUAU" ] || MISSING+=("scripts/examples/perf_hud.luau (expected at '${PERF_HUD_LUAU}')")
[ "${#EXAMPLE_FILES[@]}" -gt 0 ] || MISSING+=("scripts/examples/*.luau (none found in '${EXAMPLES_DIR}')")
[ -f "${VSCODE_DIR}/tasks.json" ] || MISSING+=("sdk/vscode/tasks.json (expected at '${VSCODE_DIR}/tasks.json')")
[ -f "${VSCODE_DIR}/vise.ini.schema.json" ] || MISSING+=("sdk/vscode/vise.ini.schema.json (expected at '${VSCODE_DIR}/vise.ini.schema.json')")
[ "${#VSCODE_FILES[@]}" -gt 0 ] || MISSING+=("sdk/vscode/* (none found in '${VSCODE_DIR}')")
[ -f "$LUAU_TYPES_FILE" ] || MISSING+=("sdk/luau/vise.d.luau (expected at '${LUAU_TYPES_FILE}')")
[ -f "$GUIDE_MD" ] || MISSING+=("README.md (expected at '${GUIDE_MD}')")
[ -f "$COMPAT_LAYER_MD" ] || MISSING+=("docs/compat-layer.md (expected at '${COMPAT_LAYER_MD}')")
[ -f "$MODDER_DX_MD" ] || MISSING+=("docs/modder-dx.md (expected at '${MODDER_DX_MD}')")
[ -f "$LICENSE_FILE" ] || MISSING+=("LICENSE (expected at '${LICENSE_FILE}')")
[ -f "$VALIDATOR_PY" ] || MISSING+=("tools/validate-luau-scripts.py")
[ -f "$ABI_PATCHES" ] || MISSING+=("tools/ragetools-pr-patches.json")
[ -f "$MANAGE_PY" ] || MISSING+=("tools/vise-manage.py (expected at '${MANAGE_PY}')")
[ -f "$MANAGE_SH" ] || MISSING+=("tools/vise-manage.sh (expected at '${MANAGE_SH}')")
[ -f "$MANAGE_PS1" ] || MISSING+=("tools/vise-manage.ps1 (expected at '${MANAGE_PS1}')")
[ -f "$INSTALL_SH" ] || MISSING+=("Install-VISE.sh (expected at '${INSTALL_SH}')")

if [ "${#MISSING[@]}" -gt 0 ]; then
    printf 'Error: Missing build or repository artifact(s) for build_dir=%s:\n' "$BUILD_ROOT" >&2
    for m in "${MISSING[@]}"; do
        printf '  - %s\n' "$m" >&2
    done
    exit 1
fi

BUNDLE_NAME="VISE-Linux-Runner-Bundle-${VERSION}-linux-x64"
ARCHIVE_PATH="${OUT_ROOT}/${BUNDLE_NAME}.tar.gz"
TEMP_ARCHIVE=""
WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/vise-linux-bundle.XXXXXX")"

cleanup() {
    if [ -n "${TEMP_ARCHIVE:-}" ] && [ -f "$TEMP_ARCHIVE" ]; then
        rm -f "$TEMP_ARCHIVE"
    fi
    if [ -n "${WORK_DIR:-}" ] && [ -d "$WORK_DIR" ]; then
        rm -rf "$WORK_DIR"
    fi
}
trap cleanup EXIT

STAGE_DIR="${WORK_DIR}/stage"
BUNDLE_ROOT="${STAGE_DIR}/${BUNDLE_NAME}"
mkdir -p \
    "${BUNDLE_ROOT}/plugins" \
    "${BUNDLE_ROOT}/profiles" \
    "${BUNDLE_ROOT}/scripts/lib" \
    "${BUNDLE_ROOT}/scripts/examples"

ELF_BINARIES=()

copy_elf() {
    local src="$1"
    local rel="$2"
    verify_elf64_x86_64 "$src" "Source binary '${rel}'"
    mkdir -p -- "$(dirname -- "${BUNDLE_ROOT}/${rel}")"
    cp -L -- "$src" "${BUNDLE_ROOT}/${rel}"
    chmod 0755 -- "${BUNDLE_ROOT}/${rel}"
    ELF_BINARIES+=("$rel")
}

copy_data() {
    local src="$1"
    local rel="$2"
    local dest="${BUNDLE_ROOT}/${rel}"
    mkdir -p -- "$(dirname -- "$dest")"
    cp -L -- "$src" "$dest"
    chmod 0644 -- "$dest"
}

BUNDLED_PLUGINS=()
copy_elf "$CORE_SO" "libvise_core.so"
if [ "$INCLUDE_LUAU" -eq 1 ]; then
    copy_elf "$LUAU_SO" "plugins/libvise-luau.so"
    BUNDLED_PLUGINS+=("plugins/libvise-luau.so")
fi
if [ -n "$HELLO_SO" ]; then
    copy_elf "$HELLO_SO" "plugins/.disabled/hello.so"
fi

copy_data "$PROFILE_JSON" "profiles/1.0.2.1.json"
copy_data "$NATIVES_JSON" "profiles/natives.1.0.2.1.json"

for lib_file in "${LIB_FILES[@]}"; do
    base_name="$(basename "$lib_file")"
    copy_data "$lib_file" "scripts/lib/${base_name}"
done

for example_file in "${EXAMPLE_FILES[@]}"; do
    base_name="$(basename "$example_file")"
    copy_data "$example_file" "scripts/examples/${base_name}"
done

# Preserve the script-relative paths used by GameUI.picture_load and GameUI.sound.
for asset in game_ui_quadrants.png game_ui_demo/icon.png game_ui_demo/wallpaper.png \
             game_ui_demo/wallpaper_blurred.png game_ui_demo/click.wav; do
    copy_data "$EXAMPLES_DIR/$asset" "scripts/examples/$asset"
done

if [ "${#EXAMPLE_PICTURE_FILES[@]}" -gt 0 ]; then
    for picture_file in "${EXAMPLE_PICTURE_FILES[@]}"; do
        base_name="$(basename "$picture_file")"
        copy_data "$picture_file" "scripts/examples/ui_kit_examples/${base_name}"
    done
fi

for vscode_file in "${VSCODE_FILES[@]}"; do
    base_name="$(basename "$vscode_file")"
    copy_data "$vscode_file" "sdk/vscode/${base_name}"
done
copy_data "$LUAU_TYPES_FILE" "sdk/luau/vise.d.luau"

# Official VISE Menu language packs. Custom JSON a user adds later is not in this list.
LOCALE_DIR="${REPO_ROOT}/plugins/vise-menu/locales"
for locale_name in de.json es.json fr.json ko-KR.json pt-BR.json ru.json tr.json vi.json zh-TW.json README.txt; do
    if [ ! -f "${LOCALE_DIR}/${locale_name}" ]; then
        die "Required menu locale pack missing: '${LOCALE_DIR}/${locale_name}'."
    fi
done
while IFS= read -r locale_file; do
    [ -n "$locale_file" ] || continue
    locale_base="$(basename -- "$locale_file")"
    case "$locale_base" in
        *.json|README.txt)
            copy_data "$locale_file" "plugins/locales/${locale_base}"
            ;;
    esac
done < <(find "$LOCALE_DIR" -maxdepth 1 -type f \( -name '*.json' -o -name 'README.txt' \) | LC_ALL=C sort)

cat <<'EOF' > "${BUNDLE_ROOT}/vise.ini"
[vise]
tick_hz = 60
log_level = info
poll_interval_ms = 25
enable_plugin_watch = false
enable_luau_watch = true
scripts_dir = scripts
EOF
chmod 0644 "${BUNDLE_ROOT}/vise.ini"

copy_data "$GUIDE_MD" "README.md"
copy_data "$COMPAT_LAYER_MD" "docs/compat-layer.md"
copy_data "$MODDER_DX_MD" "docs/modder-dx.md"
copy_data "$LICENSE_FILE" "LICENSE"
copy_data "${REPO_ROOT}/docs/licenses/vicehook.txt" "licenses/vicehook.txt"
copy_data "$VALIDATOR_PY" "tools/validate-luau-scripts.py"
copy_data "$ABI_PATCHES" "tools/ragetools-pr-patches.json"
copy_data "$MANAGE_PY" "tools/vise-manage.py"
chmod 0755 "${BUNDLE_ROOT}/tools/vise-manage.py"
copy_data "$MANAGE_SH" "tools/vise-manage.sh"
chmod 0755 "${BUNDLE_ROOT}/tools/vise-manage.sh"
copy_data "$MANAGE_PS1" "tools/vise-manage.ps1"
copy_data "$INSTALL_SH" "Install-VISE.sh"
chmod 0755 "${BUNDLE_ROOT}/Install-VISE.sh"

if [ -n "$LUAU_LICENSE" ]; then
    copy_data "$LUAU_LICENSE" "licenses/Luau.txt"
fi

# Emit machine-readable bundle manifest (UTF-8, no BOM).
BUNDLED_PLUGINS_JSON="[]"
if [ "${#BUNDLED_PLUGINS[@]}" -gt 0 ]; then
    SORTED_PLUGINS=()
    while IFS= read -r plugin_rel; do
        [ -n "$plugin_rel" ] && SORTED_PLUGINS+=("$plugin_rel")
    done < <(printf '%s\n' "${BUNDLED_PLUGINS[@]}" | LC_ALL=C sort)
    BUNDLED_PLUGINS_JSON="["
    for i in "${!SORTED_PLUGINS[@]}"; do
        if [ "$i" -gt 0 ]; then
            BUNDLED_PLUGINS_JSON+=", "
        fi
        BUNDLED_PLUGINS_JSON+="\"${SORTED_PLUGINS[$i]}\""
    done
    BUNDLED_PLUGINS_JSON+="]"
fi

cat <<EOF > "${BUNDLE_ROOT}/vise-bundle.json"
{
  "schema": "vise.bundle_manifest.v1",
  "version": "${VERSION}",
  "platform": "linux-x64",
  "target_build": "1.0.2.1",
  "abi": "1.1",
  "features": ["packages"],
  "entry_proxy": "libvise_core.so",
  "core_library": "libvise_core.so",
  "bundled_plugins": ${BUNDLED_PLUGINS_JSON},
  "preserved_user_files": ["vise.ini", "plugins/vise-menu-settings.json", "plugins/vise-mnk.ini", "plugins/locales/"]
}
EOF
chmod 0644 "${BUNDLE_ROOT}/vise-bundle.json"

# run-with-vise.sh is generated at install time so it names this machine's binary.
cat <<'EOF' > "${BUNDLE_ROOT}/README-LINUX.txt"
VISE Linux runner bundle
========================

This folder is an LD_PRELOAD runtime for native Linux runners
(PengVIn ELF, xmem, Linux Vesper).

DO NOT import libvise_core.so or plugins/libvise-luau.so as PengVIn
launcher plugins. PengVIn's plugin UI uses a different ABI and reports
"Built for an old PengVIn".

Install:
  ./Install-VISE.sh --install /path/to/pengvin
  ./Install-VISE.sh --game-dir /path/to/pengvin
  ./Install-VISE.sh --pengvin /path/to/pengvin

The installer looks in ~/pengvin, ~/PengVIn, ~/.local/share/pengvin,
~/Games/PengVIn, launcher/versions/<ver>/bin, nightly/, and PENGVIN_DIR.

Launch after install, from the runner directory:
  ./run-with-vise.sh
or:
  LD_PRELOAD="$PWD/libvise_core.so" VISE_ROOT_DIR="$PWD" ./pengvin

run-with-vise.sh is written by the installer. It sets LD_PRELOAD,
VISE_ROOT_DIR, and VISE_LINUX_TARGET_COMM so helper processes
(bwrap, sh, steam-runtime, the launcher GUI) stay dormant.

Steam launch options, when the shortcut already starts pengvin:
  LD_PRELOAD="/absolute/path/to/runner/libvise_core.so" VISE_ROOT_DIR="/absolute/path/to/runner" VISE_LINUX_TARGET_COMM="pengvin" %command%

Proton / Wine PengVIn needs the Windows bundle and WINEDLLOVERRIDES,
not this tarball.
EOF
chmod 0644 "${BUNDLE_ROOT}/README-LINUX.txt"

# Generate deterministic SHA256SUMS.txt over all staged payload files.
EXPECTED_LIST="${WORK_DIR}/expected_files.txt"
PAYLOAD_LIST="${WORK_DIR}/payload_files.txt"
(
    cd "$BUNDLE_ROOT"
    find . -type f | sed 's|^\./||' | LC_ALL=C sort > "$PAYLOAD_LIST"
    : > SHA256SUMS.txt
    while IFS= read -r rel_path; do
        [ -n "$rel_path" ] || continue
        digest="$(sha256_of_file "$rel_path")"
        if [[ ! "$digest" =~ ^[0-9a-f]{64}$ ]]; then
            die "Invalid SHA-256 digest computed for '${rel_path}': '${digest}'"
        fi
        printf '%s  %s\n' "$digest" "$rel_path" >> SHA256SUMS.txt
    done < "$PAYLOAD_LIST"
    chmod 0644 SHA256SUMS.txt
    find . -type f | sed 's|^\./||' | LC_ALL=C sort > "$EXPECTED_LIST"
)

mkdir -p -- "$OUT_ROOT"
TEMP_ARCHIVE="$(mktemp "${OUT_ROOT}/.${BUNDLE_NAME}.tar.gz.tmp.XXXXXX")"

ARCHIVE_MTIME="${SOURCE_DATE_EPOCH:-0}"
if tar --version 2>/dev/null | grep -qi 'gnu tar'; then
    tar -C "$STAGE_DIR" \
        --sort=name \
        --owner=0 \
        --group=0 \
        --numeric-owner \
        --mtime="@${ARCHIVE_MTIME}" \
        -cf - "$BUNDLE_NAME" | gzip -n > "$TEMP_ARCHIVE"
else
    tar -C "$STAGE_DIR" -cf - "$BUNDLE_NAME" | gzip -n > "$TEMP_ARCHIVE"
fi

# Validate archive SHA-256, extracted inventory, SHA256SUMS.txt, and ELF64 headers.
ARCHIVE_SHA256="$(sha256_of_file "$TEMP_ARCHIVE")"
if [[ ! "$ARCHIVE_SHA256" =~ ^[0-9a-f]{64}$ ]]; then
    die "Invalid archive SHA-256 digest: '${ARCHIVE_SHA256}'"
fi

VERIFY_DIR="${WORK_DIR}/verify"
mkdir -p "$VERIFY_DIR"
tar -xzf "$TEMP_ARCHIVE" -C "$VERIFY_DIR"

EXTRACTED_ROOT="${VERIFY_DIR}/${BUNDLE_NAME}"
[ -d "$EXTRACTED_ROOT" ] || die "Archive did not extract expected root directory '${BUNDLE_NAME}'."

ACTUAL_LIST="${WORK_DIR}/actual_files.txt"
(
    cd "$EXTRACTED_ROOT"
    find . -type f | sed 's|^\./||' | LC_ALL=C sort > "$ACTUAL_LIST"
)

if ! diff -u "$EXPECTED_LIST" "$ACTUAL_LIST" >/dev/null 2>&1; then
    diff -u "$EXPECTED_LIST" "$ACTUAL_LIST" >&2 || true
    die "Packaged Linux runner bundle inventory does not match expected files."
fi

(
    cd "$EXTRACTED_ROOT"
    verify_sha256sums_file "SHA256SUMS.txt"
)

for elf_rel in "${ELF_BINARIES[@]}"; do
    verify_elf64_x86_64 "${EXTRACTED_ROOT}/${elf_rel}" "Packaged binary '${elf_rel}'"
done

mv -f -- "$TEMP_ARCHIVE" "$ARCHIVE_PATH"
TEMP_ARCHIVE=""

FINAL_ARCHIVE_SHA256="$(sha256_of_file "$ARCHIVE_PATH")"
if [ "$FINAL_ARCHIVE_SHA256" != "$ARCHIVE_SHA256" ]; then
    die "Final archive SHA-256 mismatch after move ('${FINAL_ARCHIVE_SHA256}' != '${ARCHIVE_SHA256}')."
fi

FILE_COUNT="$(wc -l < "$ACTUAL_LIST" | tr -d '[:space:]')"
VERIFIED_ELFS=""
for elf_rel in "${ELF_BINARIES[@]}"; do
    if [ -n "$VERIFIED_ELFS" ]; then
        VERIFIED_ELFS="${VERIFIED_ELFS}, ${elf_rel}"
    else
        VERIFIED_ELFS="${elf_rel}"
    fi
done

printf 'Packaged VISE Linux runner bundle:\n'
printf '  Archive : %s\n' "$ARCHIVE_PATH"
printf '  Version : %s (IncludeLuau=%s, IncludeHello=%s)\n' \
    "$VERSION" \
    "$([ "$INCLUDE_LUAU" -eq 1 ] && printf 'true' || printf 'false')" \
    "$([ -n "$HELLO_SO" ] && printf 'true' || printf 'false')"
printf '  Files   : %s\n' "$FILE_COUNT"
printf '  ELF x64 : %s\n' "$VERIFIED_ELFS"
printf '  SHA256  : %s\n' "$FINAL_ARCHIVE_SHA256"
