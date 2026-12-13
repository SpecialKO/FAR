# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

<#
.SYNOPSIS
  Makes FAR's release signing key.

.DESCRIPTION
  Writes the private key to -KeyFile and puts the public key into plugin.json
  ("update": { "signing_key" }). Then:

    1. Store the private key as the repository secret FAR_SIGNING_KEY:
         gh secret set FAR_SIGNING_KEY --repo SpecialKO/FAR < FAR.key
    2. Keep an offline backup of the key file, then delete the working copy.
       Special K trusts only this key for FAR updates; losing it means users are
       asked again when a new key appears.
    3. Commit plugin.json.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\new-signing-key.ps1 -KeyFile $HOME\FAR.key
#>
param ([Parameter(Mandatory = $true)] [string] $KeyFile)

$ErrorActionPreference = 'Stop'

$Root = Split-Path $PSScriptRoot
$Tool = Join-Path $Root 'external\SpecialK\sdk\tools\skplugin.ps1'

$out = & $Tool NewKey -KeyFile $KeyFile
$public = ($out | Select-Object -Last 1).Trim()

$manifest = Join-Path $Root 'plugin.json'
$json     = Get-Content -Raw $manifest
$json     = $json -replace '"signing_key":\s*"[^"]*"', "`"signing_key`": `"$public`""
[IO.File]::WriteAllText($manifest, $json)

"Private key: $KeyFile (keep it secret; see this script's help for the next steps)"
"Public key, now in plugin.json: $public"
