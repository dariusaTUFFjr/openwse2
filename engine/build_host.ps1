#!/usr/bin/env pwsh
# Host tests for the portable engine sources.
#
# Builds every test with Zig's clang++ for the host and runs it. The Android
# cross-compile gate still needs an NDK; this script is the host half of the
# gate.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File engine/build_host.ps1 [-Zig C:\path\to\zig.exe]

[CmdletBinding()]
param(
    [string]$Zig
)

$ErrorActionPreference = "Stop"

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path $here "build\host"
New-Item -ItemType Directory -Force -Path $out | Out-Null

function Resolve-Zig([string]$explicit) {
    if ($explicit) {
        if (-not (Test-Path $explicit)) {
            throw "zig not found at $explicit"
        }
        return (Resolve-Path $explicit).Path
    }

    $command = Get-Command zig -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $bundled = Join-Path $env:APPDATA "Python\Python312\site-packages\ziglang\zig.exe"
    if (Test-Path $bundled) {
        return $bundled
    }

    throw "zig not found; pass -Zig or put zig on PATH"
}

$zig = Resolve-Zig $Zig
$include = Join-Path $here "include"
$tarExe = if (Test-Path "$env:SystemRoot\System32\tar.exe") { "$env:SystemRoot\System32\tar.exe" } else { "tar" }

# Ensure stock MIT Lua 5.1.5 is cached and verified under engine/build/third_party/.
$thirdParty = Join-Path $here "build\third_party"
$luaRoot = Join-Path $thirdParty "lua-5.1.5"
$luaSrc = Join-Path $luaRoot "src"
$luaTar = Join-Path $thirdParty "lua-5.1.5.tar.gz"
$luaExpectedHash = "2640FC56A795F29D28EF15E13C34A47E223960B0240E8CB0A82D9B0738695333"
if (-not (Test-Path (Join-Path $luaSrc "lua.h"))) {
    New-Item -ItemType Directory -Force -Path $thirdParty | Out-Null
    if (-not (Test-Path $luaTar)) {
        Write-Host "downloading  lua-5.1.5.tar.gz"
        Invoke-WebRequest -Uri "https://www.lua.org/ftp/lua-5.1.5.tar.gz" -OutFile $luaTar -UseBasicParsing
    }
    $actualHash = (Get-FileHash -Path $luaTar -Algorithm SHA256).Hash
    if ($actualHash -ne $luaExpectedHash) {
        throw "lua-5.1.5.tar.gz SHA-256 mismatch: expected $luaExpectedHash, got $actualHash"
    }
    & $tarExe -xf $luaTar -C $thirdParty
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $luaSrc "lua.h"))) {
        throw "failed to extract lua-5.1.5.tar.gz"
    }
}

$luaCoreFiles = @(
    "lapi.c", "lauxlib.c", "lbaselib.c", "lcode.c", "ldblib.c", "ldebug.c",
    "ldo.c", "ldump.c", "lfunc.c", "lgc.c", "linit.c", "liolib.c", "llex.c",
    "lmathlib.c", "lmem.c", "loadlib.c", "lobject.c", "lopcodes.c", "loslib.c",
    "lparser.c", "lstate.c", "lstring.c", "lstrlib.c", "ltable.c", "ltablib.c",
    "ltm.c", "lundump.c", "lvm.c", "lzio.c"
)
$luaObjDir = Join-Path $out "lua51_obj"
New-Item -ItemType Directory -Force -Path $luaObjDir | Out-Null
# Lua is compiled as C++ so Lua errors unwind as exceptions through wse_lua's
# C++ callbacks. The archive name differs from the earlier C build so a stale
# cached C archive is never linked against the C++-linkage headers.
$luaLib = Join-Path $out "liblua51_cxx.a"
if (-not (Test-Path $luaLib)) {
    Write-Host "building     lua51"
    $luaObjs = @()
    foreach ($cf in $luaCoreFiles) {
        $obj = Join-Path $luaObjDir ($cf -replace '\.c$', '.o')
        & $zig c++ -target x86_64-windows-gnu -x c++ -std=c++20 -O2 -w -I $luaSrc -c (Join-Path $luaSrc $cf) -o $obj
        if ($LASTEXITCODE -ne 0) { throw "lua51 compile failed: $cf" }
        $luaObjs += $obj
    }
    & $zig ar rcs $luaLib @luaObjs
    if ($LASTEXITCODE -ne 0) { throw "lua51 archive failed" }
}

$wseLuaFiles = @(
    "lua_bitop.cpp", "wse_lua_callbacks.cpp", "wse_lua_manager.cpp", "wse_lua_ops.cpp"
)
$wseLuaObjDir = Join-Path $out "wse_lua_obj"
New-Item -ItemType Directory -Force -Path $wseLuaObjDir | Out-Null
$wseLuaLib = Join-Path $out "libwse_lua.a"
if (Test-Path $wseLuaLib) { Remove-Item -Force $wseLuaLib }
Write-Host "building     wse_lua"
$wseLuaObjs = @()
foreach ($cpp in $wseLuaFiles) {
    $obj = Join-Path $wseLuaObjDir ($cpp -replace '\.cpp$', '.o')
    & $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
        -I $include -I $luaSrc -c (Join-Path $here "src\lua\$cpp") -o $obj
    if ($LASTEXITCODE -ne 0) { throw "wse_lua compile failed: $cpp" }
    $wseLuaObjs += $obj
}
& $zig ar rcs $wseLuaLib @wseLuaObjs
if ($LASTEXITCODE -ne 0) { throw "wse_lua archive failed" }

# Ensure stb_vorbis.c, dr_mp3.h, and dr_flac.h are cached and verified under engine/build/third_party/audio/.
$audioThirdParty = Join-Path $thirdParty "audio"
New-Item -ItemType Directory -Force -Path $audioThirdParty | Out-Null
$audioDownloads = @(
    @{
        Name = "stb_vorbis.c";
        Url  = "https://raw.githubusercontent.com/nothings/stb/9600522de53973336fa033a289858a4354cbb04c/stb_vorbis.c";
        Hash = "B52CF518355F7B2D181F18B97B812F361FFEB26299D935C8CF29E842401D60A6"
    },
    @{
        Name = "dr_mp3.h";
        Url  = "https://raw.githubusercontent.com/mackron/dr_libs/f12e197fd462e4c22873fbd70d11b1d2f2c1dc3c/dr_mp3.h";
        Hash = "7A6CC38B0AFDB55CFC9EEC991D9169D67BEB8FD910BE2995121510CDAA99C356"
    },
    @{
        Name = "dr_flac.h";
        Url  = "https://raw.githubusercontent.com/mackron/dr_libs/f12e197fd462e4c22873fbd70d11b1d2f2c1dc3c/dr_flac.h";
        Hash = "3F010D3142A5B9DF80A0BD8B325DE54317468B1AFF85ABB257C86DBFEFE9BD2A"
    }
)
foreach ($item in $audioDownloads) {
    $dst = Join-Path $audioThirdParty $item.Name
    if (-not (Test-Path $dst)) {
        Write-Host ("downloading  {0}" -f $item.Name)
        Invoke-WebRequest -Uri $item.Url -OutFile $dst -UseBasicParsing
    }
    $actualHash = (Get-FileHash -Path $dst -Algorithm SHA256).Hash
    if ($actualHash -ne $item.Hash) {
        Remove-Item -Force $dst -ErrorAction SilentlyContinue
        throw ("{0} SHA-256 mismatch: expected {1}, got {2}" -f $item.Name, $item.Hash, $actualHash)
    }
}

$audioSrcDir = Join-Path $here "src\audio"
$wseAudioObjDir = Join-Path $out "wse_audio_obj"
New-Item -ItemType Directory -Force -Path $wseAudioObjDir | Out-Null
$wseAudioLib = Join-Path $out "libwse_audio.a"
if (Test-Path $wseAudioLib) { Remove-Item -Force $wseAudioLib }
Write-Host "building     wse_audio"
$audioVendorObj = Join-Path $wseAudioObjDir "wse_audio_vendor.o"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -w `
    -I $include -I $audioThirdParty -I $audioSrcDir `
    -c (Join-Path $audioSrcDir "wse_audio_vendor.cpp") -o $audioVendorObj
if ($LASTEXITCODE -ne 0) { throw "wse_audio_vendor compile failed" }
$audioCodecsObj = Join-Path $wseAudioObjDir "wse_audio_codecs.o"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -I $audioSrcDir `
    -c (Join-Path $audioSrcDir "wse_audio_codecs.cpp") -o $audioCodecsObj
if ($LASTEXITCODE -ne 0) { throw "wse_audio_codecs compile failed" }
& $zig ar rcs $wseAudioLib $audioVendorObj $audioCodecsObj
if ($LASTEXITCODE -ne 0) { throw "wse_audio archive failed" }

# Ensure stock Khronos glslang 16.6.0 is cached and verified under engine/build/third_party/.
$glslangRoot = Join-Path $thirdParty "glslang-16.6.0"
$glslangTar = Join-Path $thirdParty "glslang-16.6.0.tar.gz"
$glslangExpectedHash = "9C09B901149C729DF745057DAFA815278AAA101B84D2B6E14F16A42DE52F97F2"
if (-not (Test-Path (Join-Path $glslangRoot "glslang\Public\ShaderLang.h"))) {
    New-Item -ItemType Directory -Force -Path $thirdParty | Out-Null
    if (-not (Test-Path $glslangTar)) {
        Write-Host "downloading  glslang-16.6.0.tar.gz"
        Invoke-WebRequest -Uri "https://github.com/KhronosGroup/glslang/archive/refs/tags/16.6.0.tar.gz" -OutFile $glslangTar -UseBasicParsing
    }
    $actualHash = (Get-FileHash -Path $glslangTar -Algorithm SHA256).Hash
    if ($actualHash -ne $glslangExpectedHash) {
        Remove-Item -Force $glslangTar -ErrorAction SilentlyContinue
        throw "glslang-16.6.0.tar.gz SHA-256 mismatch: expected $glslangExpectedHash, got $actualHash"
    }
    & $tarExe -xf $glslangTar -C $thirdParty
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $glslangRoot "glslang\Public\ShaderLang.h"))) {
        throw "failed to extract glslang-16.6.0.tar.gz"
    }
}

$glslangGenInc = Join-Path $out "glslang_gen"
New-Item -ItemType Directory -Force -Path (Join-Path $glslangGenInc "glslang") | Out-Null
$buildInfoTmpl = Get-Content -Raw (Join-Path $glslangRoot "build_info.h.tmpl")
$buildInfoText = $buildInfoTmpl.Replace("@major@", "16").Replace("@minor@", "6").Replace("@patch@", "0").Replace("@flavor@", "")
[System.IO.File]::WriteAllText((Join-Path $glslangGenInc "glslang\build_info.h"), $buildInfoText)

$glslangFiles = @(
    "glslang\GenericCodeGen\CodeGen.cpp",
    "glslang\GenericCodeGen\Link.cpp",
    "glslang\MachineIndependent\glslang_tab.cpp",
    "glslang\MachineIndependent\attribute.cpp",
    "glslang\MachineIndependent\Constant.cpp",
    "glslang\MachineIndependent\iomapper.cpp",
    "glslang\MachineIndependent\InfoSink.cpp",
    "glslang\MachineIndependent\Initialize.cpp",
    "glslang\MachineIndependent\IntermTraverse.cpp",
    "glslang\MachineIndependent\Intermediate.cpp",
    "glslang\MachineIndependent\ParseContextBase.cpp",
    "glslang\MachineIndependent\ParseHelper.cpp",
    "glslang\MachineIndependent\PoolAlloc.cpp",
    "glslang\MachineIndependent\RemoveTree.cpp",
    "glslang\MachineIndependent\Scan.cpp",
    "glslang\MachineIndependent\ShaderLang.cpp",
    "glslang\MachineIndependent\SpirvIntrinsics.cpp",
    "glslang\MachineIndependent\SymbolTable.cpp",
    "glslang\MachineIndependent\Versions.cpp",
    "glslang\MachineIndependent\intermOut.cpp",
    "glslang\MachineIndependent\limits.cpp",
    "glslang\MachineIndependent\linkValidate.cpp",
    "glslang\MachineIndependent\parseConst.cpp",
    "glslang\MachineIndependent\reflection.cpp",
    "glslang\MachineIndependent\preprocessor\Pp.cpp",
    "glslang\MachineIndependent\preprocessor\PpAtom.cpp",
    "glslang\MachineIndependent\preprocessor\PpContext.cpp",
    "glslang\MachineIndependent\preprocessor\PpScanner.cpp",
    "glslang\MachineIndependent\preprocessor\PpTokens.cpp",
    "glslang\MachineIndependent\propagateNoContraction.cpp",
    "glslang\ResourceLimits\ResourceLimits.cpp",
    "glslang\OSDependent\Windows\ossource.cpp",
    "SPIRV\GlslangToSpv.cpp",
    "SPIRV\InReadableOrder.cpp",
    "SPIRV\Logger.cpp",
    "SPIRV\SpvBuilder.cpp",
    "SPIRV\SpvPostProcess.cpp",
    "SPIRV\doc.cpp",
    "SPIRV\SpvTools.cpp",
    "SPIRV\disassemble.cpp"
)
$glslangObjDir = Join-Path $out "wse_glslang_obj"
New-Item -ItemType Directory -Force -Path $glslangObjDir | Out-Null
$glslangLib = Join-Path $out "libwse_glslang.a"
if (-not (Test-Path $glslangLib)) {
    Write-Host "building     wse_glslang"
    $glslangObjs = @()
    foreach ($gf in $glslangFiles) {
        $objName = ($gf -replace '[\\/]', '_') -replace '\.cpp$', '.o'
        $obj = Join-Path $glslangObjDir $objName
        & $zig c++ -target x86_64-windows-gnu -std=c++17 -O2 -w -DENABLE_OPT=0 `
            -I $glslangRoot -I $glslangGenInc -c (Join-Path $glslangRoot $gf) -o $obj
        if ($LASTEXITCODE -ne 0) { throw "wse_glslang compile failed: $gf" }
        $glslangObjs += $obj
    }
    & $zig ar rcs $glslangLib @glslangObjs
    if ($LASTEXITCODE -ne 0) { throw "wse_glslang archive failed" }
}

$shaderSrcDir = Join-Path $here "src\shader"
$wseShaderObjDir = Join-Path $out "wse_shader_obj"
New-Item -ItemType Directory -Force -Path $wseShaderObjDir | Out-Null
$wseShaderLib = Join-Path $out "libwse_shader.a"
if (Test-Path $wseShaderLib) { Remove-Item -Force $wseShaderLib }
Write-Host "building     wse_shader"
$shaderCompilerObj = Join-Path $wseShaderObjDir "wse_shader_compiler.o"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -I $glslangRoot -I $glslangGenInc `
    -c (Join-Path $shaderSrcDir "wse_shader_compiler.cpp") -o $shaderCompilerObj
if ($LASTEXITCODE -ne 0) { throw "wse_shader_compiler compile failed" }
& $zig ar rcs $wseShaderLib $shaderCompilerObj
if ($LASTEXITCODE -ne 0) { throw "wse_shader archive failed" }

# Ensure stock wolfpld/etcpak 2.1 (commit 7f15da4739cc5f8562311bdbb800436986d268ca) is cached and verified under engine/build/third_party/.
$etcpakRoot = Join-Path $thirdParty "etcpak-2.1"
$etcpakTar = Join-Path $thirdParty "etcpak-2.1.tar.gz"
$etcpakExpectedHash = "7B076CA044318BAFEEFEF28BF5653F2FE6A21CC63F68F628FC696964925F695E"
if (-not (Test-Path (Join-Path $etcpakRoot "ProcessRGB.hpp"))) {
    New-Item -ItemType Directory -Force -Path $thirdParty | Out-Null
    if (-not (Test-Path $etcpakTar)) {
        Write-Host "downloading  etcpak-2.1.tar.gz"
        Invoke-WebRequest -Uri "https://github.com/wolfpld/etcpak/archive/refs/tags/2.1.tar.gz" -OutFile $etcpakTar -UseBasicParsing
    }
    $actualHash = (Get-FileHash -Path $etcpakTar -Algorithm SHA256).Hash
    if ($actualHash -ne $etcpakExpectedHash) {
        Remove-Item -Force $etcpakTar -ErrorAction SilentlyContinue
        throw "etcpak-2.1.tar.gz SHA-256 mismatch: expected $etcpakExpectedHash, got $actualHash"
    }
    & $tarExe -xf $etcpakTar -C $thirdParty
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $etcpakRoot "ProcessRGB.hpp"))) {
        throw "failed to extract etcpak-2.1.tar.gz"
    }
}

$etcpakFiles = @("ProcessRGB.cpp", "Tables.cpp", "Dither.cpp")
$etcpakObjDir = Join-Path $out "wse_etcpak_obj"
New-Item -ItemType Directory -Force -Path $etcpakObjDir | Out-Null
$etcpakLib = Join-Path $out "libwse_etcpak.a"
if (-not (Test-Path $etcpakLib)) {
    Write-Host "building     wse_etcpak"
    $etcpakObjs = @()
    foreach ($ef in $etcpakFiles) {
        $obj = Join-Path $etcpakObjDir ($ef -replace '\.cpp$', '.o')
        & $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -w "-msse4.1" -mno-avx -mno-avx2 -mno-avx512f `
            -I $etcpakRoot -c (Join-Path $etcpakRoot $ef) -o $obj
        if ($LASTEXITCODE -ne 0) { throw "wse_etcpak compile failed: $ef" }
        $etcpakObjs += $obj
    }
    & $zig ar rcs $etcpakLib @etcpakObjs
    if ($LASTEXITCODE -ne 0) { throw "wse_etcpak archive failed" }
}

$assetSrcDir = Join-Path $here "src\asset"
$wseTextureObjDir = Join-Path $out "wse_texture_obj"
New-Item -ItemType Directory -Force -Path $wseTextureObjDir | Out-Null
$wseTextureLib = Join-Path $out "libwse_texture.a"
if (Test-Path $wseTextureLib) { Remove-Item -Force $wseTextureLib }
Write-Host "building     wse_texture"
$etc2Obj = Join-Path $wseTextureObjDir "etc2.o"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -I $etcpakRoot `
    -c (Join-Path $assetSrcDir "etc2.cpp") -o $etc2Obj
if ($LASTEXITCODE -ne 0) { throw "wse_texture compile failed: etc2.cpp" }
& $zig ar rcs $wseTextureLib $etc2Obj
if ($LASTEXITCODE -ne 0) { throw "wse_texture archive failed" }

$tests = @(
    @{ Name = "operand"; Source = Join-Path $here "tests\operand_test.cpp" },
    @{ Name = "trigger"; Source = Join-Path $here "tests\trigger_test.cpp" },
    @{ Name = "savegame"; Source = Join-Path $here "tests\savegame_test.cpp" },
    @{ Name = "script"; Source = Join-Path $here "tests\script_test.cpp";
       Args = @(Join-Path $here "fixtures\scripts.txt") },
    @{ Name = "wse_bitwise_fp"; Source = Join-Path $here "tests\wse_bitwise_fp_test.cpp" },
    @{ Name = "wse_system"; Source = Join-Path $here "tests\wse_system_test.cpp" },
    @{ Name = "wse_string"; Source = Join-Path $here "tests\wse_string_test.cpp" },
    @{ Name = "wse_dict"; Source = Join-Path $here "tests\wse_dict_test.cpp" },
    @{ Name = "wse_array"; Source = Join-Path $here "tests\wse_array_test.cpp" },
    @{ Name = "wse_world"; Source = Join-Path $here "tests\wse_world_test.cpp" },
    @{ Name = "block_vm"; Source = Join-Path $here "tests\block_vm_test.cpp" },
    @{ Name = "native_world"; Source = Join-Path $here "tests\native_world_test.cpp" },
    @{ Name = "native_m5"; Source = Join-Path $here "tests\native_m5_test.cpp" },
    @{ Name = "wse_m6"; Source = Join-Path $here "tests\wse_m6_test.cpp" },
    @{ Name = "platform"; Source = Join-Path $here "tests\platform_test.cpp"; LinkDriverLoader = $true; LinkShader = $true; LinkTexture = $true },
    @{ Name = "module_loaders"; Source = Join-Path $here "tests\module_loaders_test.cpp" },
    @{ Name = "headless"; Source = Join-Path $here "tests\headless_test.cpp" },
    @{ Name = "lua"; Source = Join-Path $here "tests\lua_test.cpp"; LinkLua = $true },
    @{ Name = "asset"; Source = Join-Path $here "tests\asset_test.cpp"; LinkShader = $true; LinkTexture = $true },
    @{ Name = "audio"; Source = Join-Path $here "tests\audio_test.cpp"; LinkAudio = $true },
    @{ Name = "input"; Source = Join-Path $here "tests\input_test.cpp" },
    @{ Name = "scene"; Source = Join-Path $here "tests\scene_test.cpp" },
    @{ Name = "ui"; Source = Join-Path $here "tests\ui_test.cpp" },
    @{ Name = "recomp"; Source = Join-Path $here "tests\recomp_test.cpp" }
)

Write-Host "zig          $zig"
Write-Host "output       $out"

$vulkanInclude = Join-Path $here "..\platform\vulkan"
$vkHeadersInclude = Join-Path $here "..\runtime\android\third_party"
$driverLoaderObj = Join-Path $out "driver_loader.o"
Write-Host "building     driver_loader"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -I $vulkanInclude -I $vkHeadersInclude `
    -c (Join-Path $vulkanInclude "driver_loader.cpp") -o $driverLoaderObj
if ($LASTEXITCODE -ne 0) {
    throw "driver_loader build failed"
}
$d3d9VulkanObj = Join-Path $out "d3d9_vulkan.o"
Write-Host "building     d3d9_vulkan"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -I $vulkanInclude -I $vkHeadersInclude `
    -c (Join-Path $vulkanInclude "d3d9_vulkan.cpp") -o $d3d9VulkanObj
if ($LASTEXITCODE -ne 0) {
    throw "d3d9_vulkan build failed"
}

foreach ($test in $tests) {
    $binary = Join-Path $out ("{0}_test.exe" -f $test.Name)
    Write-Host ("building     {0}" -f $test.Name)
    $extraLibs = @()
    if ($test.ContainsKey("LinkLua") -and $test.LinkLua) {
        $extraLibs += @($wseLuaLib, $luaLib)
    }
    if ($test.ContainsKey("LinkAudio") -and $test.LinkAudio) {
        $extraLibs += @($wseAudioLib)
    }
    if ($test.ContainsKey("LinkDriverLoader") -and $test.LinkDriverLoader) {
        $extraLibs += @($driverLoaderObj, $d3d9VulkanObj)
    }
    if ($test.ContainsKey("LinkShader") -and $test.LinkShader) {
        $extraLibs += @($wseShaderLib, $glslangLib)
    }
    if ($test.ContainsKey("LinkTexture") -and $test.LinkTexture) {
        $extraLibs += @($wseTextureLib, $etcpakLib)
    }
    & $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
        -I $include -I $vulkanInclude -o $binary $test.Source @extraLibs
    if ($LASTEXITCODE -ne 0) {
        throw ("{0} test build failed" -f $test.Name)
    }

    if ($test.ContainsKey("Args")) {
        & $binary @($test.Args)
    } else {
        & $binary
    }
    if ($LASTEXITCODE -ne 0) {
        throw ("{0} tests failed" -f $test.Name)
    }
}

$selftestObjDir = Join-Path $out "selftest_obj"
New-Item -ItemType Directory -Force -Path $selftestObjDir | Out-Null
$selftestSources = @($tests | ForEach-Object { $_.Source }) + @(Join-Path $here "tests\wse_selftest.cpp")
$selftestObjs = @()
Write-Host "building     selftest_host"
foreach ($src in $selftestSources) {
    $stem = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj = Join-Path $selftestObjDir ("{0}.o" -f $stem)
    & $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
        -DWSE_SELF_TEST_LIBRARY=1 -I $include -I $vulkanInclude -c $src -o $obj
    if ($LASTEXITCODE -ne 0) {
        throw ("selftest compile failed: {0}" -f $src)
    }
    $selftestObjs += $obj
}
$selftestBinary = Join-Path $out "selftest_host_test.exe"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -o $selftestBinary (Join-Path $here "tests\selftest_host_test.cpp") `
    @selftestObjs $driverLoaderObj $d3d9VulkanObj $wseLuaLib $luaLib $wseAudioLib $wseShaderLib $glslangLib $wseTextureLib $etcpakLib
if ($LASTEXITCODE -ne 0) {
    throw "selftest_host link failed"
}
& $selftestBinary (Join-Path $here "fixtures\scripts.txt")
if ($LASTEXITCODE -ne 0) {
    throw "selftest_host tests failed"
}

$headlessTool = Join-Path $out "wse_headless.exe"
Write-Host "building     wse_headless"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -o $headlessTool (Join-Path $here "tools\wse_headless.cpp") $wseLuaLib $luaLib
if ($LASTEXITCODE -ne 0) {
    throw "wse_headless build failed"
}

$brfTool = Join-Path $out "wse_brf.exe"
Write-Host "building     wse_brf"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -o $brfTool (Join-Path $here "tools\wse_brf.cpp") $wseShaderLib $glslangLib
if ($LASTEXITCODE -ne 0) {
    throw "wse_brf build failed"
}

$replayVulkanTool = Join-Path $out "r5_replay_vulkan.exe"
Write-Host "building     r5_replay_vulkan"
& $zig c++ -target x86_64-windows-gnu -std=c++20 -O2 -Wall -Wextra -Werror `
    -I $include -I $vulkanInclude -o $replayVulkanTool (Join-Path $here "..\tools\r5_replay_vulkan.cpp") `
    $driverLoaderObj $d3d9VulkanObj $wseShaderLib $glslangLib $wseTextureLib $etcpakLib
if ($LASTEXITCODE -ne 0) {
    throw "r5_replay_vulkan build failed"
}

Write-Host "engine host tests: PASS"
