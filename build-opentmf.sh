#!/bin/bash
# Builds the OpenTMF plugin for Linux x86_64 (OpenTMF plugin ABI 1, docs/opentmf.md) and runs the stand-in host tests.
#   ./build-opentmf.sh [CXX]        CXX defaults to g++ (clang++ also works)
#   LR_BUILD_ROOT=<dir>             object files and test output (default: build)
# Output: dist/opentmf/linux-x64/{liblegacy_randomizer_plugin.so,plugin.json,icon.png}
# Same sources and ELF rules as the Android build in build-opentmf.cmd (hidden symbols, ImGui kept inside, -Bsymbolic),
# plus a version script so only otmf_plugin_info and otmf_plugin_init are exported.
set -e
cd "$(dirname "$0")"
CXX="${1:-g++}"
B="${LR_BUILD_ROOT:-build}"
OUT="$B/opentmf-linux"
mkdir -p "$OUT/obj" "$OUT/test" dist/opentmf/linux-x64
INC="-I src -I third_party -I third_party/imgui -I third_party/opentmf"
CF="-std=c++17 -O2 -fPIC -fvisibility=hidden -fvisibility-inlines-hidden -fno-rtti -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -DLR_PORTABLE -DOTMF_PLUGIN_BUILD $INC"
CORE="src/core/tmx.cpp src/core/session.cpp src/core/gbx.cpp src/core/cheated.cpp"
PLG="src/plugin/again.cpp src/plugin/autosave_scan.cpp src/plugin/cheatedsrc.cpp src/plugin/fetcher.cpp src/plugin/history.cpp src/plugin/host_opentmf.cpp src/plugin/icons.cpp src/plugin/panels.cpp src/plugin/plugin.cpp src/plugin/run.cpp src/plugin/settings.cpp src/plugin/site_logos.cpp src/plugin/tmtext.cpp src/plugin/ui.cpp src/plugin/util.cpp src/plugin/widgets.cpp"
IMG="src/plugin/image_stb.cpp third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp"
printf '{\n    global: otmf_plugin_info; otmf_plugin_init;\n    local: *;\n};\n' > "$OUT/exports.map"
OBJS=""
for f in $CORE $PLG $IMG; do
  o="$OUT/obj/$(basename "${f%.cpp}").o"
  $CXX $CF -c "$f" -o "$o"
  OBJS="$OBJS $o"
done
$CXX -shared -s -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,-Bsymbolic -Wl,--no-undefined -Wl,--version-script="$OUT/exports.map" -pthread -o dist/opentmf/linux-x64/liblegacy_randomizer_plugin.so $OBJS -ldl
cp src/plugin/plugin.opentmf.json dist/opentmf/linux-x64/plugin.json
cp assets/icon.png dist/opentmf/linux-x64/icon.png
echo "built dist/opentmf/linux-x64/liblegacy_randomizer_plugin.so"

# test host: 1. the shipped .so loaded with dlopen, 2. host_opentmf.cpp compiled in (the test presses Start)
TF="-std=c++17 -O2 -Wall -Wno-unused-function -pthread -I third_party/opentmf -I third_party/imgui -I third_party -I src"
IM="$OUT/obj/imgui.o $OUT/obj/imgui_draw.o $OUT/obj/imgui_tables.o $OUT/obj/imgui_widgets.o"
PO=""
for f in $CORE $PLG src/plugin/image_stb.cpp; do
  n="$(basename "${f%.cpp}")"
  [ "$n" = host_opentmf ] || PO="$PO $OUT/obj/$n.o"
done
$CXX $TF -o "$OUT/test/otmf_test_host" test/opentmf/otmf_test_host.cpp $IM -ldl
$CXX $TF -DLR_PORTABLE -DOTMF_PLUGIN_BUILD -DLR_TEST_EMBEDDED -o "$OUT/test/otmf_test_embedded" test/opentmf/otmf_test_host.cpp $PO $IM -ldl
RC=0
T="$OUT/test"
"$T/otmf_test_host" --plugin dist/opentmf/linux-x64/liblegacy_randomizer_plugin.so --fixtures test/opentmf/fixtures --work "$T/work-so" || RC=1
"$T/otmf_test_embedded" --embedded --fixtures test/opentmf/fixtures --work "$T/work-nations" || RC=1
"$T/otmf_test_embedded" --embedded --united --fixtures test/opentmf/fixtures --work "$T/work-united" || RC=1
"$T/otmf_test_embedded" --embedded --united --envs 0x03 --fixtures test/opentmf/fixtures --work "$T/work-united-envs" || RC=1
"$T/otmf_test_embedded" --embedded --united --old-host --fixtures test/opentmf/fixtures --work "$T/work-old-host" || RC=1
# one awkward situation each (runCase in otmf_test_host.cpp)
for c in faults offline missing-environment toggle manual-map unload bad-file-name failed paused survival tmx-name tmx-id; do
  "$T/otmf_test_embedded" --case $c --fixtures test/opentmf/fixtures --work "$T/work-$c" || RC=1
done
exit $RC
