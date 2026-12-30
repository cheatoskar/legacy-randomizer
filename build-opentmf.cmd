@echo off
rem Builds the OpenTMF plugin (OpenTMF plugin ABI 1, see docs/opentmf.md). The Horizon build (build.cmd, x86) is untouched.
rem
rem   build-opentmf.cmd win       dist\opentmf\windows-x64\legacy_randomizer_plugin.dll   (MSVC x64)
rem   build-opentmf.cmd android   dist\opentmf\android-arm64\liblegacy_randomizer_plugin.so (Android NDK, arm64, API 26)
rem   build-opentmf.cmd test      builds and runs the stand-in host tests (needs "win" first): %LR_BUILD_ROOT%\opentmf-test\
rem   LR_BUILD_ROOT=<dir>           where the object files and test output go (default: build\); I set G:\Coding\_build\legacy-randomizer-opentmf
rem   LR_TEST_BUILD_ONLY=1         "test" only builds the test programs
rem   build-opentmf.cmd all       win, android (when the NDK is found), test
rem
rem Linux x64: build-opentmf.sh. The release ZIPs of all three: docs/release.md.
setlocal
cd /d "%~dp0"
if not defined LR_BUILD_ROOT set "LR_BUILD_ROOT=build"
set "WHAT=%~1"
if "%WHAT%"=="" set "WHAT=win"
if "%WHAT%"=="all" goto all
if "%WHAT%"=="win" goto win
if "%WHAT%"=="android" goto android
if "%WHAT%"=="test" goto test
echo usage: build-opentmf.cmd [win^|android^|test^|all]
exit /b 2

:all
call "%~f0" win || exit /b 1
if defined ANDROID_NDK_HOME (call "%~f0" android || exit /b 1) else if exist "%LOCALAPPDATA%\Android\Sdk\ndk" (call "%~f0" android || exit /b 1) else echo note: no Android NDK found, skipping the Android build
call "%~f0" test || exit /b 1
exit /b 0

rem ------------------------------------------------------------------ Windows x64
:win
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" call :findvc
if not exist "%VCVARS%" goto novc
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
set "OUT=%LR_BUILD_ROOT%\opentmf-win"
if not exist "%OUT%" mkdir "%OUT%"
if not exist dist\opentmf\windows-x64 mkdir dist\opentmf\windows-x64
set "CFLAGS=/nologo /c /O2 /MT /GS /W4 /WX /wd4267 /wd4244 /wd4324 /EHsc /std:c++17 /utf-8 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DLR_PORTABLE /DOTMF_PLUGIN_BUILD /I src /I third_party /I third_party\imgui /I third_party\opentmf"
set "SRC=src\core\tmx.cpp src\core\session.cpp src\core\gbx.cpp src\core\cheated.cpp src\plugin\again.cpp src\plugin\autosave_scan.cpp src\plugin\cheatedsrc.cpp src\plugin\fetcher.cpp src\plugin\history.cpp src\plugin\host_opentmf.cpp src\plugin\icons.cpp src\plugin\panels.cpp src\plugin\plugin.cpp src\plugin\run.cpp src\plugin\settings.cpp src\plugin\site_logos.cpp src\plugin\tmtext.cpp src\plugin\ui.cpp src\plugin\util.cpp src\plugin\widgets.cpp"
cl %CFLAGS% /Fo"%OUT%\\" %SRC% || exit /b 1
rem stb_image warns at /W4, third-party: own flags
cl /nologo /c /O2 /MT /GS /W3 /EHsc /std:c++17 /DLR_PORTABLE /I src /I third_party /Fo"%OUT%\\" src\plugin\image_stb.cpp || exit /b 1
cl /nologo /c /O2 /MT /GS /W3 /EHsc /std:c++17 /utf-8 /DLR_PORTABLE /I third_party\imgui /Fo"%OUT%\\" third_party\imgui\imgui.cpp third_party\imgui\imgui_draw.cpp third_party\imgui\imgui_tables.cpp third_party\imgui\imgui_widgets.cpp || exit /b 1
link /nologo /DLL /MACHINE:X64 /DYNAMICBASE /NXCOMPAT /OUT:dist\opentmf\windows-x64\legacy_randomizer_plugin.dll /IMPLIB:"%OUT%\legacy_randomizer_plugin.lib" "%OUT%\*.obj" user32.lib kernel32.lib || exit /b 1
copy /y src\plugin\plugin.opentmf.json dist\opentmf\windows-x64\plugin.json >nul || exit /b 1
copy /y assets\icon.png dist\opentmf\windows-x64\icon.png >nul || exit /b 1
echo built dist\opentmf\windows-x64\legacy_randomizer_plugin.dll
exit /b 0
:novc
echo MSVC vcvars64.bat not found
exit /b 1

rem any other Visual Studio with the x64 compiler (GitHub's machines)
:findvc
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer" || exit /b 1
for /f "delims=" %%I in ('.\vswhere.exe -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
popd
exit /b 0

rem ------------------------------------------------------------------ Android arm64
:android
setlocal enabledelayedexpansion
set "NDK=%ANDROID_NDK_HOME%"
if not defined NDK for /d %%D in ("%LOCALAPPDATA%\Android\Sdk\ndk\*") do set "NDK=%%D"
if not defined NDK (echo no Android NDK found ^(set ANDROID_NDK_HOME^) & exit /b 1)
set "CXX=%NDK%\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android26-clang++.cmd"
if not exist "%CXX%" (echo NDK compiler not found: %CXX% & exit /b 1)
set "OUT=%LR_BUILD_ROOT%\opentmf-android"
if not exist "%OUT%" mkdir "%OUT%"
if not exist dist\opentmf\android-arm64 mkdir dist\opentmf\android-arm64
rem OpenTMF's ELF rules (opentmf_imgui.h): hidden symbols, ImGui and libc++ kept inside, -Bsymbolic
set "CF=-std=c++17 -O2 -fPIC -fvisibility=hidden -fvisibility-inlines-hidden -fno-rtti -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -DLR_PORTABLE -DOTMF_PLUGIN_BUILD -I src -I third_party -I third_party/imgui -I third_party/opentmf"
set "CORE=src/core/tmx.cpp src/core/session.cpp src/core/gbx.cpp src/core/cheated.cpp"
set "PLG=src/plugin/again.cpp src/plugin/autosave_scan.cpp src/plugin/cheatedsrc.cpp src/plugin/fetcher.cpp src/plugin/history.cpp src/plugin/host_opentmf.cpp src/plugin/icons.cpp src/plugin/panels.cpp src/plugin/plugin.cpp src/plugin/run.cpp src/plugin/settings.cpp src/plugin/site_logos.cpp src/plugin/tmtext.cpp src/plugin/ui.cpp src/plugin/util.cpp src/plugin/widgets.cpp"
set "IMG=src/plugin/image_stb.cpp third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp third_party/imgui/imgui_widgets.cpp"
rem version script: only the two otmf_* symbols (libc++ typeinfo would otherwise leak out as weak exports)
> "%OUT%\exports.map" echo {
>> "%OUT%\exports.map" echo     global: otmf_plugin_info; otmf_plugin_init;
>> "%OUT%\exports.map" echo     local: *;
>> "%OUT%\exports.map" echo };
rem one object per source: clang names them after the file
set "OBJS="
for %%F in (%CORE% %PLG% %IMG%) do (
  call "%CXX%" %CF% -c %%F -o "%OUT%\%%~nF.o" || exit /b 1
  set "OBJS=!OBJS! %OUT%\%%~nF.o"
)
call "%CXX%" -shared -s -static-libstdc++ -Wl,--exclude-libs,ALL -Wl,--version-script="%OUT%\exports.map" -Wl,-Bsymbolic -Wl,--no-undefined -Wl,-z,max-page-size=16384 -o dist\opentmf\android-arm64\liblegacy_randomizer_plugin.so %OBJS% -llog -landroid || exit /b 1
copy /y src\plugin\plugin.opentmf.json dist\opentmf\android-arm64\plugin.json >nul || exit /b 1
copy /y assets\icon.png dist\opentmf\android-arm64\icon.png >nul || exit /b 1
echo built dist\opentmf\android-arm64\liblegacy_randomizer_plugin.so
exit /b 0

rem ------------------------------------------------------------------ test host (Windows x64)
:test
rem needs the objects of "win" (build-opentmf.cmd win first, or all)
if not exist %LR_BUILD_ROOT%\opentmf-win\imgui.obj (echo run "build-opentmf.cmd win" first & exit /b 1)
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" call :findvc
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
set "TOUT=%LR_BUILD_ROOT%\opentmf-test"
if not exist "%TOUT%\dll" mkdir "%TOUT%\dll"
if not exist "%TOUT%\emb" mkdir "%TOUT%\emb"
set "TF=/nologo /O2 /MT /W3 /wd4267 /wd4244 /wd4324 /EHsc /std:c++17 /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /I third_party\opentmf /I third_party\imgui /I third_party /I src"
set "IM=%LR_BUILD_ROOT%\opentmf-win\imgui.obj %LR_BUILD_ROOT%\opentmf-win\imgui_draw.obj %LR_BUILD_ROOT%\opentmf-win\imgui_tables.obj %LR_BUILD_ROOT%\opentmf-win\imgui_widgets.obj"
rem 1. the shipped DLL, loaded like OpenTMF loads it
cl %TF% /Fo"%TOUT%\dll\\" /Fe"%TOUT%\otmf_test_host.exe" test\opentmf\otmf_test_host.cpp %IM% user32.lib kernel32.lib || exit /b 1
rem 2. host_opentmf.cpp compiled in (the test presses Start): every plugin object except host_opentmf
set "PO=%LR_BUILD_ROOT%\opentmf-win\tmx.obj %LR_BUILD_ROOT%\opentmf-win\session.obj %LR_BUILD_ROOT%\opentmf-win\gbx.obj %LR_BUILD_ROOT%\opentmf-win\cheated.obj %LR_BUILD_ROOT%\opentmf-win\again.obj %LR_BUILD_ROOT%\opentmf-win\autosave_scan.obj %LR_BUILD_ROOT%\opentmf-win\cheatedsrc.obj %LR_BUILD_ROOT%\opentmf-win\fetcher.obj %LR_BUILD_ROOT%\opentmf-win\history.obj %LR_BUILD_ROOT%\opentmf-win\icons.obj %LR_BUILD_ROOT%\opentmf-win\panels.obj %LR_BUILD_ROOT%\opentmf-win\plugin.obj %LR_BUILD_ROOT%\opentmf-win\run.obj %LR_BUILD_ROOT%\opentmf-win\settings.obj %LR_BUILD_ROOT%\opentmf-win\site_logos.obj %LR_BUILD_ROOT%\opentmf-win\tmtext.obj %LR_BUILD_ROOT%\opentmf-win\ui.obj %LR_BUILD_ROOT%\opentmf-win\util.obj %LR_BUILD_ROOT%\opentmf-win\widgets.obj %LR_BUILD_ROOT%\opentmf-win\image_stb.obj"
cl %TF% /DLR_PORTABLE /DOTMF_PLUGIN_BUILD /DLR_TEST_EMBEDDED /Fo"%TOUT%\emb\\" /Fe"%TOUT%\otmf_test_embedded.exe" test\opentmf\otmf_test_host.cpp %PO% %IM% user32.lib kernel32.lib || exit /b 1
if defined LR_TEST_BUILD_ONLY exit /b 0
set "RC=0"
"%TOUT%\otmf_test_host.exe" --plugin dist\opentmf\windows-x64\legacy_randomizer_plugin.dll --fixtures test\opentmf\fixtures --work "%TOUT%\work-dll" || set "RC=1"
"%TOUT%\otmf_test_embedded.exe" --embedded --fixtures test\opentmf\fixtures --work "%TOUT%\work-nations" || set "RC=1"
"%TOUT%\otmf_test_embedded.exe" --embedded --united --fixtures test\opentmf\fixtures --work "%TOUT%\work-united" || set "RC=1"
rem an install with only Stadium and Island, and a host from before (no environments field, no save_replay)
"%TOUT%\otmf_test_embedded.exe" --embedded --united --envs 0x03 --fixtures test\opentmf\fixtures --work "%TOUT%\work-united-envs" || set "RC=1"
"%TOUT%\otmf_test_embedded.exe" --embedded --united --old-host --fixtures test\opentmf\fixtures --work "%TOUT%\work-old-host" || set "RC=1"
rem one awkward situation each (runCase in otmf_test_host.cpp)
for %%C in (faults offline missing-environment toggle manual-map unload bad-file-name failed paused survival tmx-name tmx-id) do (
  "%TOUT%\otmf_test_embedded.exe" --case %%C --fixtures test\opentmf\fixtures --work "%TOUT%\work-%%C" || set "RC=1"
)
exit /b %RC%
