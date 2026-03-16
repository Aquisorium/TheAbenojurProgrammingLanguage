$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$projectRoot = Split-Path -Parent $root
$repoRoot = Join-Path $projectRoot "packagemanagement\AbenojurLang-PackageRepo"
$packagesRoot = Join-Path $repoRoot "packages"
$stageRoot = Join-Path $projectRoot "build\registry_package_stage"

$packageDefinitions = @(
    @{
        Name = "harborweb"
        Alias = "harbor"
        Version = "1-0-0"
        Entry = "harbor/harbor.abj"
        Type = "harbor"
    },
    @{
        Name = "stdcore"
        Alias = "stdcore"
        Version = "1-0-0"
        Entry = "stdcore/prelude.abj"
        Type = "stdlib"
        Readme = @(
            "# stdcore",
            "",
            "Core e prelude principal do ecossistema Abenojur.",
            "",
            "Importe com:",
            "",
            'import "stdcore/prelude.abj";'
        ) -join "`n"
    },
    @{
        Name = "stdsystem"
        Alias = "stdsystem"
        Version = "1-0-0"
        Entry = "stdsystem/io.abj"
        Type = "stdlib"
        Readme = @(
            "# stdsystem",
            "",
            "Camada de sistema para IO, processo, tempo, memoria e utilidades do Windows.",
            "",
            "Imports comuns:",
            "",
            'import "stdsystem/io.abj";',
            'import "stdsystem/process.abj";',
            'import "stdsystem/memory.abj";'
        ) -join "`n"
    },
    @{
        Name = "stdnet"
        Alias = "stdnet"
        Version = "1-0-0"
        Entry = "stdnet/harbor.abj"
        Type = "stdlib"
        Readme = @(
            "# stdnet",
            "",
            "Camada de rede com HTTP, webserver, websocket e Harbor.",
            "",
            "Imports comuns:",
            "",
            'import "stdnet/http.abj";',
            'import "stdnet/webserver.abj";',
            'import "stdnet/harbor.abj";'
        ) -join "`n"
    },
    @{
        Name = "cryptokit"
        Alias = "cryptokit"
        Version = "1-0-0"
        Entry = "cryptokit/crypto.abj"
        Type = "stdlib"
        Readme = @(
            "# cryptokit",
            "",
            "Helpers de hash, UUID e aleatoriedade da stdlib do Abenojur.",
            "",
            "Importe com:",
            "",
            'import "cryptokit/crypto.abj";'
        ) -join "`n"
    },
    @{
        Name = "winbridge"
        Alias = "winbridge"
        Version = "1-0-0"
        Entry = "winbridge/winapi.abj"
        Type = "stdlib"
        Readme = @(
            "# winbridge",
            "",
            "Bindings de WinAPI e FFI para projetos Abenojur no Windows.",
            "",
            "Imports comuns:",
            "",
            'import "winbridge/winapi.abj";',
            'import "winbridge/cffi.abj";'
        ) -join "`n"
    }
)

function Remove-PathIfExists {
    param([string]$Path)
    if (Test-Path $Path) {
        Remove-Item $Path -Recurse -Force
    }
}

function New-Utf8File {
    param(
        [string]$Path,
        [string]$Text
    )

    $directory = Split-Path -Parent $Path
    if ($directory -and !(Test-Path $directory)) {
        New-Item -ItemType Directory -Force -Path $directory | Out-Null
    }

    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $Text, $utf8NoBom)
}

function Pack-Harbor {
    param([hashtable]$Package)

    $aliasRoot = Join-Path $stageRoot $Package.Alias
    New-Item -ItemType Directory -Force -Path (Join-Path $aliasRoot "public\static") | Out-Null
    Copy-Item (Join-Path $projectRoot "examples\harbor\harbor.abj") (Join-Path $aliasRoot "harbor.abj") -Force
    Copy-Item (Join-Path $projectRoot "examples\harbor\public\index.html") (Join-Path $aliasRoot "public\index.html") -Force
    Copy-Item (Join-Path $projectRoot "examples\harbor\public\static\site.css") (Join-Path $aliasRoot "public\static\site.css") -Force
    Copy-Item (Join-Path $projectRoot "examples\harbor\vendor") (Join-Path $aliasRoot "vendor") -Recurse -Force
}

function Pack-StdlibTree {
    param([hashtable]$Package)

    $aliasRoot = Join-Path $stageRoot $Package.Alias
    New-Item -ItemType Directory -Force -Path $aliasRoot | Out-Null
    Copy-Item (Join-Path $projectRoot "standabenoj\*") $aliasRoot -Recurse -Force
    if ($Package.ContainsKey("Readme")) {
        New-Utf8File -Path (Join-Path $aliasRoot "README.md") -Text $Package.Readme
    }
}

if (!(Test-Path $packagesRoot)) {
    New-Item -ItemType Directory -Force -Path $packagesRoot | Out-Null
}

Remove-PathIfExists $stageRoot
New-Item -ItemType Directory -Force -Path $stageRoot | Out-Null

$registryPackages = @()

foreach ($package in $packageDefinitions) {
    $archiveName = "$($package.Name)-$($package.Version).zip"
    $zipPath = Join-Path $packagesRoot $archiveName
    $aliasStageRoot = Join-Path $stageRoot $package.Alias

    Remove-PathIfExists $aliasStageRoot

    if ($package.Type -eq "harbor") {
        Pack-Harbor -Package $package
    } else {
        Pack-StdlibTree -Package $package
    }

    if (Test-Path $zipPath) {
        Remove-Item $zipPath -Force
    }

    Compress-Archive -Path $aliasStageRoot -DestinationPath $zipPath -Force

    $registryPackages += [ordered]@{
        name = $package.Name
        importAlias = $package.Alias
        version = $package.Version
        archive = $archiveName
        entry = $package.Entry
    }

    Write-Host "Packed $zipPath"
}

$registry = [ordered]@{
    schemaVersion = 1
    packages = $registryPackages
}

$registryJson = $registry | ConvertTo-Json -Depth 8
New-Utf8File -Path (Join-Path $repoRoot "repolist.json") -Text ($registryJson + "`n")

$packagesReadme = @(
    '# Packages',
    '',
    'Arquivos `.zip` distribuidos pelo registry do Aben.',
    '',
    'Formato atual:',
    '',
    '- `<nome>-<versao>.zip`',
    '',
    'Pacotes publicados:',
    '',
    '- `harborweb-1-0-0.zip`',
    '- `stdcore-1-0-0.zip`',
    '- `stdsystem-1-0-0.zip`',
    '- `stdnet-1-0-0.zip`',
    '- `cryptokit-1-0-0.zip`',
    '- `winbridge-1-0-0.zip`'
) -join "`n"
New-Utf8File -Path (Join-Path $repoRoot "packages\README.md") -Text $packagesReadme

$repoReadme = @(
    '# Abenojur Package Registry',
    '',
    'Este repositorio guarda os pacotes distribuidos pelo ecossistema do Aben.',
    '',
    'Estrutura:',
    '',
    '- `repolist.json`: indice oficial de pacotes e versoes',
    '- `packages/`: arquivos `.zip` prontos para instalacao',
    '',
    'Formato de versao:',
    '',
    '- `1-0-0`',
    '',
    'Pacotes iniciais:',
    '',
    '- `harborweb` -> alias `harbor`',
    '- `stdcore` -> alias `stdcore`',
    '- `stdsystem` -> alias `stdsystem`',
    '- `stdnet` -> alias `stdnet`',
    '- `cryptokit` -> alias `cryptokit`',
    '- `winbridge` -> alias `winbridge`',
    '',
    'Exemplos de uso:',
    '',
    '- `aben get harborweb`',
    '- `aben get stdcore`',
    '- `aben get winbridge 1-0-0`',
    '',
    'Depois da instalacao, o projeto pode importar:',
    '',
    '- `import "harbor/harbor.abj";`',
    '- `import "stdcore/prelude.abj";`',
    '- `import "stdnet/http.abj";`',
    '- `import "cryptokit/crypto.abj";`',
    '- `import "winbridge/winapi.abj";`'
) -join "`n"
New-Utf8File -Path (Join-Path $repoRoot "README.md") -Text $repoReadme
