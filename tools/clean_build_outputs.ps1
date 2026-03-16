$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$buildPath = Join-Path $root "build"

if (-not (Test-Path -LiteralPath $buildPath)) {
    exit 0
}

$keep = @(
    "aben.exe",
    "showcase.exe",
    "showcase.obj",
    "toolchain_paths.txt",
    "runtime"
)

Get-ChildItem -LiteralPath $buildPath | ForEach-Object {
    if ($keep -notcontains $_.Name) {
        Remove-Item -LiteralPath $_.FullName -Recurse -Force
    }
}
