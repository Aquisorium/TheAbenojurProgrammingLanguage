$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $root "build"
$runtimeBuildDir = Join-Path $buildDir "runtime"
$output = Join-Path $buildDir "aben.exe"

New-Item -ItemType Directory -Force $buildDir | Out-Null
New-Item -ItemType Directory -Force $runtimeBuildDir | Out-Null

$clang = (Get-Command clang).Source
$clangCl = (Get-Command "clang-cl").Source
$llvmLib = (Get-Command "llvm-lib").Source
$lldLink = (Get-Command "lld-link").Source
$objcopy = (Get-Command "llvm-objcopy").Source

$msvcRoot = Get-ChildItem "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC" -Directory |
    Sort-Object Name |
    Select-Object -Last 1
if ($null -eq $msvcRoot) {
    throw "MSVC toolchain not found"
}
$msvcLib = Join-Path $msvcRoot.FullName "lib\x64"

$kitRoot = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Lib" -Directory |
    Sort-Object Name |
    Select-Object -Last 1
if ($null -eq $kitRoot) {
    throw "Windows SDK libs not found"
}
$ucrtLib = Join-Path $kitRoot.FullName "ucrt\x64"
$umLib = Join-Path $kitRoot.FullName "um\x64"

$includes = @(
    "-Isrc\core"
    "-Isrc\frontend"
    "-Isrc\runtime"
    "-Isrc\backend"
    "-Isrc\cli"
)

$toolSources = Get-ChildItem -Path (Join-Path $root "src") -Recurse -Filter *.c |
    Where-Object {
        $_.FullName -notlike "*\src\runtime\packaged_runner.c" -and
        $_.FullName -notlike "*\src\runtime\packaged_library_runner.c"
    } |
    Sort-Object FullName |
    ForEach-Object { $_.FullName }

& $clang -std=c17 -O2 -DNDEBUG -D_CRT_SECURE_NO_WARNINGS -ffunction-sections -fdata-sections -Wall -Wextra -Wpedantic @includes @toolSources "src\runtime\native\native_runtime_asm.s" -o $output -lwinhttp -lhttpapi -lws2_32 -luser32 -lshell32 -lbcrypt
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$packagedSources = @(
    "src\frontend\ast.c"
    "src\frontend\lexer.c"
    "src\frontend\parser.c"
    "src\frontend\module.c"
    "src\runtime\console_output.c"
    "src\runtime\interpreter.c"
    "src\runtime\packaged_runner.c"
    "src\runtime\packaged_payload_stub.c"
)

$packagedDllSources = @(
    "src\frontend\ast.c"
    "src\frontend\lexer.c"
    "src\frontend\parser.c"
    "src\frontend\module.c"
    "src\runtime\console_output.c"
    "src\runtime\interpreter.c"
    "src\runtime\packaged_library_runner.c"
    "src\runtime\packaged_payload_stub.c"
)

$packagedObjects = @()
foreach ($source in $packagedSources) {
    $baseName = [System.IO.Path]::GetFileNameWithoutExtension($source) + ".obj"
    $objectPath = Join-Path $runtimeBuildDir $baseName
    $packagedObjects += $objectPath
    & $clangCl /nologo /c /std:c17 /O2 /MT /D_CRT_SECURE_NO_WARNINGS=1 /Isrc\core /Isrc\frontend /Isrc\runtime /Isrc\backend /Isrc\cli $source /Fo$objectPath
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

$packagedLib = Join-Path $runtimeBuildDir "aben_packaged.lib"
& $llvmLib /nologo /out:$packagedLib @($packagedObjects | Where-Object { $_ -notlike "*packaged_payload_stub.obj" })
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}
$payloadStub = Join-Path $runtimeBuildDir "packaged_payload_stub.obj"

$packagedDllObjects = @()
foreach ($source in $packagedDllSources) {
    $baseName = [System.IO.Path]::GetFileNameWithoutExtension($source) + "_dll.obj"
    $objectPath = Join-Path $runtimeBuildDir $baseName
    $packagedDllObjects += $objectPath
    & $clangCl /nologo /c /std:c17 /O2 /MT /D_CRT_SECURE_NO_WARNINGS=1 /Isrc\core /Isrc\frontend /Isrc\runtime /Isrc\backend /Isrc\cli $source /Fo$objectPath
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

$packagedDllLib = Join-Path $runtimeBuildDir "aben_packaged_dll.lib"
& $llvmLib /nologo /out:$packagedDllLib @($packagedDllObjects | Where-Object { $_ -notlike "*packaged_payload_stub_dll.obj" })
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

$toolchainConfig = @(
    "LLD_LINK=$lldLink"
    "OBJCOPY=$objcopy"
    "RUNTIME_LIB=$packagedLib"
    "RUNTIME_DLL_LIB=$packagedDllLib"
    "PAYLOAD_STUB=$payloadStub"
    "MSVC_LIB=$msvcLib"
    "UCRT_LIB=$ucrtLib"
    "UM_LIB=$umLib"
)
Set-Content -Path (Join-Path $buildDir "toolchain_paths.txt") -Encoding ASCII -Value $toolchainConfig

Write-Host "Built $output"
Write-Host "Prepared packaged runtime $packagedLib"
