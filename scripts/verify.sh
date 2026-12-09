#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
cd "${ROOT_DIR}"

CHANGED_ONLY=0
if [[ "${1:-}" == "--changed" || "${VERIFY_CHANGED_ONLY:-0}" == "1" ]]; then
    CHANGED_ONLY=1
fi

log_step() {
    printf '\n==> %s\n' "$1"
}

log_skip() {
    printf '[SKIP] %s\n' "$1"
}

die() {
    printf '[FAIL] %s\n' "$1" >&2
    exit 1
}

require_tool() {
    command -v "$1" >/dev/null 2>&1 || die "Required tool not found on PATH: $1"
}

resolve_preset_binary_dir() {
    local preset="$1"
    local fallback="$2"
    python3 - "${ROOT_DIR}" "${preset}" "${fallback}" <<'PY'
import json, os, sys

root, target, fallback = sys.argv[1], sys.argv[2], sys.argv[3]
presets_path = os.path.join(root, "CMakePresets.json")
if not os.path.isfile(presets_path):
    print(os.path.join(root, fallback))
    sys.exit(0)

with open(presets_path, "r", encoding="utf-8") as fh:
    data = json.load(fh)

by_name = {p["name"]: p for p in data.get("configurePresets", []) if "name" in p}

def get_bdir(name, seen=None):
    if seen is None:
        seen = set()
    if name in seen or name not in by_name:
        return None
    seen.add(name)
    preset = by_name[name]
    if "binaryDir" in preset:
        return preset["binaryDir"]
    inherits = preset.get("inherits", [])
    if isinstance(inherits, str):
        inherits = [inherits]
    for parent in inherits:
        val = get_bdir(parent, seen)
        if val:
            return val
    return None

raw = get_bdir(target) or fallback
resolved = raw.replace("${sourceDir}", root).replace("${presetName}", target)
if not os.path.isabs(resolved):
    resolved = os.path.join(root, resolved)
print(os.path.normpath(resolved))
PY
}

find_artifact() {
    local search_dir="$1"
    local name="$2"
    local extra_flag="${3:-}"
    if [[ ! -d "${search_dir}" ]]; then
        return 0
    fi
    if [[ -n "${extra_flag}" ]]; then
        find "${search_dir}" -maxdepth 4 -type f "${extra_flag}" -name "${name}" | head -n 1
    else
        find "${search_dir}" -maxdepth 4 -type f -name "${name}" | head -n 1
    fi
}

require_tool cmake
require_tool nm
require_tool clang-format
require_tool clang-tidy
require_tool ldd
require_tool python3

[[ -f "${ROOT_DIR}/CMakePresets.json" ]] || die "CMakePresets.json not found in ${ROOT_DIR}"

DEV_BUILD_DIR="$(resolve_preset_binary_dir dev build)"
ASAN_BUILD_DIR="$(resolve_preset_binary_dir asan build-asan)"
RELEASE_BUILD_DIR="$(resolve_preset_binary_dir release build-release)"

log_step "Configure & build preset: dev (${DEV_BUILD_DIR})"
cmake --preset dev
cmake --build --preset dev

log_step "Configure & build preset: asan (${ASAN_BUILD_DIR})"
cmake --preset asan
cmake --build --preset asan

log_step "Configure & build preset: release (${RELEASE_BUILD_DIR})"
cmake --preset release
cmake --build --preset release

log_step "Run ASan/UBSan/LSan tests"
CORE_TESTS_BIN="$(find_artifact "${ASAN_BUILD_DIR}" "dvda_core_tests" "-executable")"
[[ -n "${CORE_TESTS_BIN}" ]] || die "dvda_core_tests executable not found under ${ASAN_BUILD_DIR}"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 "${CORE_TESTS_BIN}"

PLUGIN_TESTS_BIN="$(find_artifact "${ASAN_BUILD_DIR}" "dvda_plugin_tests" "-executable")"
if [[ -n "${PLUGIN_TESTS_BIN}" ]]; then
    ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 "${PLUGIN_TESTS_BIN}"
else
    log_skip "dvda_plugin_tests not present yet"
fi

GUI_TESTS_BIN="$(find_artifact "${ASAN_BUILD_DIR}" "dvda_gui_tests" "-executable")"
if [[ -n "${GUI_TESTS_BIN}" ]]; then
    QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 "${GUI_TESTS_BIN}"
else
    log_skip "dvda_gui_tests not present yet"
fi

log_step "Check libdvda_core.a symbol hygiene (zero Qt/Fooyin symbols)"
CORE_LIB="$(find_artifact "${DEV_BUILD_DIR}" "libdvda_core.a")"
[[ -n "${CORE_LIB}" ]] || die "libdvda_core.a not found under ${DEV_BUILD_DIR}"
FORBIDDEN_SYMS="$(
    { nm -u "${CORE_LIB}"; nm -u -C "${CORE_LIB}"; } \
    | grep -E '([Ff][Oo][Oo][Yy][Ii][Nn]|[Qq][Ss][Tt][Rr][Ii][Nn][Gg]|\bQt[A-Za-z0-9_]*::|\bqt_|QObject|QByteArray|QVariant|QIODevice|QCoreApplication|QWidget|QMetaObject)' \
    || true
)"
if [[ -n "${FORBIDDEN_SYMS}" ]]; then
    printf '%s\n' "${FORBIDDEN_SYMS}" >&2
    die "Forbidden Qt/Fooyin symbols detected in ${CORE_LIB}"
fi
printf '[OK] %s is clean of Qt/Fooyin symbols\n' "${CORE_LIB}"

log_step "Run clang-format --dry-run --Werror on src/ and tests/"
FORMAT_FILES=()
for dir in src tests; do
    if [[ -d "${ROOT_DIR}/${dir}" ]]; then
        while IFS= read -r -d '' file; do
            FORMAT_FILES+=("${file}")
        done < <(find "${ROOT_DIR}/${dir}" -type f \( -name '*.h' -o -name '*.hpp' -o -name '*.c' -o -name '*.cc' -o -name '*.cpp' \) -print0)
    fi
done
if (( ${#FORMAT_FILES[@]} > 0 )); then
    clang-format --dry-run --Werror "${FORMAT_FILES[@]}"
    printf '[OK] clang-format clean (%d files)\n' "${#FORMAT_FILES[@]}"
else
    log_skip "No C/C++ source files found under src/ or tests/ yet"
fi

log_step "Run clang-tidy (-p ${DEV_BUILD_DIR} --warnings-as-errors='*')"
[[ -f "${DEV_BUILD_DIR}/compile_commands.json" ]] || die "compile_commands.json missing in ${DEV_BUILD_DIR} (enable CMAKE_EXPORT_COMPILE_COMMANDS in dev preset)"
TIDY_FILES=()
if (( CHANGED_ONLY == 1 )); then
    while IFS= read -r relpath; do
        [[ -z "${relpath}" ]] && continue
        if [[ "${relpath}" =~ ^(src|tests)/.*\.(c|cc|cpp)$ && -f "${ROOT_DIR}/${relpath}" ]]; then
            TIDY_FILES+=("${ROOT_DIR}/${relpath}")
        fi
    done < <({ git diff --name-only HEAD -- src tests 2>/dev/null || true; git ls-files --others --exclude-standard -- src tests 2>/dev/null || true; } | sort -u)
else
    for dir in src tests; do
        if [[ -d "${ROOT_DIR}/${dir}" ]]; then
            while IFS= read -r -d '' file; do
                TIDY_FILES+=("${file}")
            done < <(find "${ROOT_DIR}/${dir}" -type f \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' \) -print0)
        fi
    done
fi
if (( ${#TIDY_FILES[@]} > 0 )); then
    clang-tidy -p "${DEV_BUILD_DIR}" --warnings-as-errors='*' "${TIDY_FILES[@]}"
    printf '[OK] clang-tidy clean (%d translation units)\n' "${#TIDY_FILES[@]}"
else
    log_skip "No C/C++ translation units to lint with clang-tidy"
fi

log_step "Check fyplugin_dvda.so linkage via ldd -r"
PLUGIN_SOS=()
for bdir in "${DEV_BUILD_DIR}" "${RELEASE_BUILD_DIR}"; do
    SO_PATH="$(find_artifact "${bdir}" "fyplugin_dvda.so")"
    if [[ -n "${SO_PATH}" ]]; then
        PLUGIN_SOS+=("${SO_PATH}")
    fi
done
if (( ${#PLUGIN_SOS[@]} > 0 )); then
    for so in "${PLUGIN_SOS[@]}"; do
        LDD_OUT="$(ldd -r "${so}" 2>&1)" || { printf '%s\n' "${LDD_OUT}" >&2; die "ldd -r exited non-zero on ${so}"; }
        if printf '%s\n' "${LDD_OUT}" | grep -E 'not found|undefined symbol' >/dev/null; then
            printf '%s\n' "${LDD_OUT}" >&2
            die "Unresolved dependencies or symbols in ${so}"
        fi
        printf '[OK] ldd -r clean: %s\n' "${so}"
    done
else
    log_skip "fyplugin_dvda.so not built yet"
fi

printf '\n[PASS] All active verification gates succeeded.\n'
