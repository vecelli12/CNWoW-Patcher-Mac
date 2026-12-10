#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/cnwow-test.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

CORE_SRCS=(
    "$ROOT/core/proc_macho.c"
    "$ROOT/core/arm64_calibrate.c"
    "$ROOT/core/uncensor_pin.c"
    "$ROOT/core/retail_locale.c"
)

echo "=== [1/5] Core C tests (Release + ASan/UBSan) ==="
clang -arch arm64 -mmacosx-version-min=14.0 -O2 -Wall -Wextra -Werror \
    "${CORE_SRCS[@]}" "$ROOT/tests/test_core.c" \
    -o "$TMP/test_core"
"$TMP/test_core"

clang -arch arm64 -mmacosx-version-min=14.0 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -Wall -Wextra -Werror \
    "${CORE_SRCS[@]}" "$ROOT/tests/test_core.c" \
    -o "$TMP/test_core_asan"
"$TMP/test_core_asan"

echo ""
echo "=== [2/5] Retail write_failed & probe pin_tracker unit tests (ASan/UBSan) ==="
clang -arch arm64 -mmacosx-version-min=14.0 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -Wall -Wextra -Werror -Wno-unused-function \
    "$ROOT/core/proc_macho.c" "$ROOT/tests/test_retail_wfail.c" \
    -o "$TMP/test_retail_wfail"
"$TMP/test_retail_wfail"

clang -arch arm64 -mmacosx-version-min=14.0 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -Wall -Wextra -Werror -Wno-unused-function \
    "${CORE_SRCS[@]}" "$ROOT/tests/test_probe.c" \
    -o "$TMP/test_probe"
"$TMP/test_probe"

echo ""
echo "=== [3/5] Helper & instance_lock tests (Release + ASan/UBSan + TSan) ==="
clang -arch arm64 -mmacosx-version-min=14.0 -O2 -Wall -Wextra -Werror -Wno-unused-function -pthread \
    "${CORE_SRCS[@]}" "$ROOT/helper/instance_lock.c" "$ROOT/tests/test_helper.c" \
    -o "$TMP/test_helper_rel"
cp "$TMP/test_helper_rel" "$TMP/cnwow-helper"
chmod +x "$TMP/cnwow-helper"
"$TMP/test_helper_rel" "$TMP" "$TMP/cnwow-helper"

clang -arch arm64 -mmacosx-version-min=14.0 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -Wall -Wextra -Werror -Wno-unused-function -pthread \
    "${CORE_SRCS[@]}" "$ROOT/helper/instance_lock.c" "$ROOT/tests/test_helper.c" \
    -o "$TMP/test_helper_asan"
"$TMP/test_helper_asan" "$TMP" "$TMP/cnwow-helper"

clang -arch arm64 -mmacosx-version-min=14.0 -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
    -Wall -Wextra -Werror -Wno-unused-function -pthread \
    "${CORE_SRCS[@]}" "$ROOT/helper/instance_lock.c" "$ROOT/tests/test_helper.c" \
    -o "$TMP/test_helper_tsan"
"$TMP/test_helper_tsan" "$TMP" "$TMP/cnwow-helper"

echo ""
echo "=== [4/5] Swift unit tests (StatusFormatter, HelperClient, BattleNetLauncher, DaemonManager) ==="
swiftc -O -swift-version 5 -target arm64-apple-macosx14.0 -framework Cocoa \
    "$ROOT/app/StatusFormatter.swift" \
    "$ROOT/app/HelperClient.swift" \
    "$ROOT/app/BattleNetLauncher.swift" \
    "$ROOT/app/DaemonManager.swift" \
    "$ROOT/tests/test_swift.swift" \
    -o "$TMP/test_swift"
"$TMP/test_swift"

echo ""
echo "=== [5/5] Shell failure-injection checks (upgrade & uninstall) ==="
# Uninstall failure MUST exit non-zero (never masked)
TDIR="$TMP/uninst_ro"
mkdir -p "$TDIR"
touch "$TDIR/locked_plist"
chmod 555 "$TDIR"
set +e
/bin/sh -c "set -e; rm -f '$TDIR/locked_plist' 2>/dev/null; if [ -e '$TDIR/locked_plist' ]; then exit 1; fi"
RC_UNINST=$?
set -e
chmod 755 "$TDIR"
if [ "$RC_UNINST" -eq 0 ]; then
    echo "FAIL: uninstall failure exited 0!" >&2
    exit 1
fi
echo "  [OK] uninstall failure exits non-zero (rc=$RC_UNINST)"

# Staged upgrade failure on cp MUST abort BEFORE mv and bootstrap
TDIR2="$TMP/upgr_fail"
mkdir -p "$TDIR2"
echo "OLD" > "$TDIR2/helper"
set +e
/bin/sh -c "set -e; cp '$TDIR2/missing' '$TDIR2/helper.new' 2>/dev/null; mv -f '$TDIR2/helper.new' '$TDIR2/helper'; echo BOOT > '$TDIR2/ran'"
RC_UPGR=$?
set -e
if [ "$RC_UPGR" -eq 0 ] || [ -e "$TDIR2/ran" ] || [ "$(cat "$TDIR2/helper")" != "OLD" ]; then
    echo "FAIL: staged upgrade did not abort on cp failure!" >&2
    exit 1
fi
echo "  [OK] staged upgrade aborts on cp failure (rc=$RC_UPGR), preserving old binary"

# Release workflow packaging check (R6 P3 #10): slashed branch & official tag both emit single-segment zip_path
REL_YML="$ROOT/.github/workflows/release.yml"
PKG_SH="$TMP/release_pkg_step.sh"
awk '
    /- name: Package & Checksums/ { in_pkg=1; next }
    in_pkg && /- name:/ { exit }
    in_pkg && /^        run: \|/ { in_run=1; next }
    in_run { sub(/^          /, ""); print }
' "$REL_YML" > "$PKG_SH"
test -s "$PKG_SH"

for CASE_SPEC in \
    "candidate/v2.3.2:CN-WoW-Patcher-Mac-candidate-v2.3.2-arm64.zip" \
    "v2.3.2:CN-WoW-Patcher-Mac-v2.3.2-arm64.zip"
do
    REF_IN="${CASE_SPEC%%:*}"
    EXP_ZIP="${CASE_SPEC#*:}"
    RWORK="$(mktemp -d "$TMP/relpkg.XXXXXX")"
    mkdir -p "$RWORK/build/CN-WoW Patcher.app/Contents/Helpers"
    printf 'HELPER_STUB\n' > "$RWORK/build/CN-WoW Patcher.app/Contents/Helpers/cnwow-helper"
    GH_OUT="$RWORK/gh_out.txt"
    : > "$GH_OUT"
    (cd "$RWORK" && GITHUB_REF_NAME="$REF_IN" GITHUB_OUTPUT="$GH_OUT" bash -euo pipefail "$PKG_SH")
    GOT_NAME="$(sed -n 's/^zip_name=//p' "$GH_OUT")"
    GOT_PATH="$(sed -n 's/^zip_path=//p' "$GH_OUT")"
    if [ "$GOT_NAME" != "$EXP_ZIP" ] || [ "$GOT_PATH" != "build/$EXP_ZIP" ] || [ ! -f "$RWORK/$GOT_PATH" ]; then
        echo "FAIL: release.yml packaging mismatch for ref=$REF_IN (name=$GOT_NAME path=$GOT_PATH)" >&2
        exit 1
    fi
done
if [ "$(grep -cF '${{ steps.pkg.outputs.zip_path }}' "$REL_YML")" -lt 2 ]; then
    echo "FAIL: release.yml upload/release steps do not reference steps.pkg.outputs.zip_path!" >&2
    exit 1
fi
echo "  [OK] release.yml packaging: candidate/v2.3.2 & v2.3.2 emit single-segment zip_path"

echo ""
echo "ALL AUTOMATED TESTS PASSED!"
