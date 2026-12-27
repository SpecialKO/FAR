# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

<#
.SYNOPSIS
  Packs a FAR build into a signed FAR.skplugin and writes the version.ini that
  Special K's updater reads.

.DESCRIPTION
  Used by the release workflow (.github/workflows/release.yml) and for local tests.

    -BuildDir  the build output (FAR64.dll, FAR64.pdb, plugin.json, the button pictures)
    -OutDir    where FAR.skplugin and version.ini go
    -Version   shown to users, e.g. 2.0.0
    -Build     a number that grows with every release (the workflow's run number)
    -BaseUrl   where the release's files are downloaded from
    -Notes     one line of release notes

  The signing key comes from SKPLUGIN_SIGNING_KEY (the FAR_SIGNING_KEY secret) or
  -KeyFile; without one the package is unsigned. 7-Zip is needed (on PATH, in
  Program Files, or -SevenZip).
#>
param (
  [Parameter(Mandatory = $true)] [string] $BuildDir,
  [Parameter(Mandatory = $true)] [string] $OutDir,
  [Parameter(Mandatory = $true)] [string] $Version,
  [Parameter(Mandatory = $true)] [int]    $Build,
  [Parameter(Mandatory = $true)] [string] $BaseUrl,
  [string] $Notes = '',
  [string] $Branch = 'Latest',
  [string] $KeyFile,
  [string] $SevenZip
)

$ErrorActionPreference = 'Stop'

$Root = Split-Path $PSScriptRoot
$Tool = Join-Path $Root 'external\SpecialK\sdk\tools\skplugin.ps1'

$null = New-Item -ItemType Directory -Force $OutDir
$OutDir = (Resolve-Path $OutDir).Path

# The package's contents, with version and build stamped into plugin.json
$stage = Join-Path $OutDir 'package'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
$null = New-Item -ItemType Directory $stage

Copy-Item (Join-Path $BuildDir 'FAR64.dll'), (Join-Path $BuildDir 'FAR64.pdb') $stage

# Spodi's button pictures, with their credits
Copy-Item (Join-Path $Root 'buttons\*') $stage

$json = Get-Content -Raw (Join-Path $Root 'plugin.json')
$json = $json -replace '("load_stage":)', "`"version`":     `"$Version`",`n  `"build`":       $Build,`n  `$1"
[IO.File]::WriteAllText((Join-Path $stage 'plugin.json'), $json)

$manifest = $json | ConvertFrom-Json

$keyArgs = @{}
if ($KeyFile)  { $keyArgs.KeyFile = $KeyFile }
$packArgs = $keyArgs.Clone()
if ($SevenZip) { $packArgs.SevenZip = $SevenZip }

# A package signed with another key than plugin.json's would be refused by Special K
$WarningPreference = 'Stop'

$package = Join-Path $OutDir 'FAR.skplugin'
& $Tool Pack -Folder $stage -Out $package -Include 'plugin.json', '*.dll', '*.pdb', '*.dds', '*.txt' @packArgs
$sign = & $Tool Sign -File $package @keyArgs

# The Special K version FAR was built against: Special K builds older than that do not get it
$dllVersion = Get-Content -Raw (Join-Path $Root 'external\SpecialK\include\SpecialK\DLL_VERSION.H')
$sk = foreach ($part in 'YEAR', 'MONTH', 'DATE') {
  if ($dllVersion -match "#define SK_$part\s+(\d+)") { $Matches[1] } else { throw "DLL_VERSION.H: no SK_$part" }
}

# Game executables FAR is known to work with (Special K's recovery check)
$fpFile = Join-Path $Root 'fingerprints.txt'
$fingerprints = @()
if (Test-Path $fpFile) {
  $fingerprints = Get-Content $fpFile | ForEach-Object { ($_ -split '#')[0].Trim() } | Where-Object { $_ }
}

$ini = @"
[Version.$Branch]
InstallPackage=FAR.$Build,$Build
Title=FAR $Version
ReleaseNotes=$Notes
ApiMajor=$($manifest.api.major)
MinApiMinor=$($manifest.api.min_minor)
SdkVersion=$($sk -join '.')
LiveReload=$(if ($manifest.live_reload) { 'true' } else { 'false' })
GameFingerprints=$($fingerprints -join ' ')

[Archive.FAR.$Build]
URL=$BaseUrl/FAR.skplugin
$($sign -join "`r`n")
"@

[IO.File]::WriteAllText((Join-Path $OutDir 'version.ini'), $ini.Replace("`r`n", "`n").Replace("`n", "`r`n"))
Remove-Item -Recurse -Force $stage

"Wrote $package and version.ini (build $Build, Special K $($sk -join '.') or newer)"
