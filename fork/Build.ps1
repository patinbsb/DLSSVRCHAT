# Builds dxgi.dll (vrupscale fork) natively on Windows using MinGW-w64. No runtime DLL dependencies.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $root
try {
    $CC = 'x86_64-w64-mingw32-gcc.exe'
    $CXX = 'x86_64-w64-mingw32-g++.exe'
    $WINDRES = 'windres.exe'
    $OUT = 'build'
    New-Item -ItemType Directory -Force -Path "$OUT/obj", "$OUT/gen" | Out-Null
    if (-not (Test-Path 'src/gen/shaders.bin')) {
        throw 'src/gen/shaders.bin missing'
    }

    $cflags = @('-O2', '-Wall', '-D__USE_MINGW_ANSI_STDIO=1', '-Wno-unknown-pragmas', '-DWIN32_LEAN_AND_MEAN', '-D_WIN32_WINNT=0x0A00', '-DUNICODE', '-D_UNICODE')
    $inc = @('-Isrc', "-I$OUT/gen", '-Ithird_party/ffx', '-Ithird_party/minhook/include')

    $mhFiles = @(
        'third_party/minhook/src/buffer.c',
        'third_party/minhook/src/hook.c',
        'third_party/minhook/src/trampoline.c',
        'third_party/minhook/src/hde/hde64.c'
    )
    foreach ($f in $mhFiles) {
        $base = [System.IO.Path]::GetFileNameWithoutExtension($f)
        & $CC @cflags -w @inc -c $f -o "$OUT/obj/mh_$base.o"
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling $f" }
    }

    & $CC @cflags @inc -c 'src/vtables.c' -o "$OUT/obj/vtables.o"
    if ($LASTEXITCODE -ne 0) { throw 'Failed compiling src/vtables.c' }
    & $CC -c 'src/exports.S' -o "$OUT/obj/exports.o"
    if ($LASTEXITCODE -ne 0) { throw 'Failed compiling src/exports.S' }
    & $CC -c 'src/shader_pack.S' -o "$OUT/obj/shader_pack.o"
    if ($LASTEXITCODE -ne 0) { throw 'Failed compiling src/shader_pack.S' }

    $cppFiles = @('dllmain', 'log', 'config', 'proxy', 'hooks', 'shaders', 'upscaler', 'temporal', 'control', 'gaze', 'dlss', 'pose')
    foreach ($f in $cppFiles) {
        & $CXX @cflags -std=c++17 -fno-exceptions -fno-rtti -Wno-unused-function @inc -c "src/$f.cpp" -o "$OUT/obj/$f.o"
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling src/$f.cpp" }
    }

    $verMatch = Select-String -Path 'src/common.h' -Pattern '^#define VU_VERSION_STR "([^"]+)"' | Select-Object -First 1
    if (-not $verMatch) { throw 'VU_VERSION_STR not found in src/common.h' }
    $ver = $verMatch.Matches[0].Groups[1].Value
    $rcVer = ($ver -replace '\.', ',') + ',0'
    & $WINDRES --use-temp-file "-DVU_RC_VERSION=$rcVer" "-DVU_RC_VERSION_STR=\`"$ver\`"" 'src/version.rc' -O coff -o "$OUT/obj/version.o"
    if ($LASTEXITCODE -ne 0) { throw 'Failed compiling src/version.rc' }

    $objs = Get-ChildItem "$OUT/obj/*.o" | ForEach-Object { $_.FullName }
    & $CXX -shared -o "$OUT/dxgi.dll" @objs 'src/exports.def' `
        -static -static-libgcc -static-libstdc++ '-Wl,--enable-stdcall-fixup' '-Wl,--subsystem,windows' `
        -luuid -ldxguid -s '-Wl,--no-insert-timestamp'
    if ($LASTEXITCODE -ne 0) { throw 'Failed linking dxgi.dll' }
    Write-Host "built $OUT/dxgi.dll"
} finally {
    Pop-Location
}
