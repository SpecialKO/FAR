# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

<#
.SYNOPSIS
  Prints the fingerprint Special K's plug-in updater gives a game executable.

.DESCRIPTION
  <TimeDateStamp>-<SizeOfImage>-<CodeView GUID><age>, as SK_PlugInUpdate_GameFingerprint
  reads it from the loaded executable. fingerprints.txt lists the NieR:Automata
  executables FAR works with; version.ini's GameFingerprints come from it, and a game
  update whose executable is not listed makes Special K check for a FAR update first.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\fingerprint.ps1 'F:\Games\Steam\steamapps\common\NieRAutomata\NieRAutomata.exe'
#>
param ([Parameter(Mandatory = $true, ValueFromRemainingArguments = $true)] [string[]] $Exe)

$ErrorActionPreference = 'Stop'

foreach ($path in $Exe) {
  $b  = [IO.File]::ReadAllBytes((Resolve-Path $path).Path)
  $nt = [BitConverter]::ToInt32($b, 0x3C)

  $timeStamp = [BitConverter]::ToUInt32($b, $nt + 8)
  $optional  = $nt + 24
  $pe32plus  = [BitConverter]::ToUInt16($b, $optional) -eq 0x20B
  $sizeImage = [BitConverter]::ToUInt32($b, $optional + 56)

  $fp = '{0:x8}-{1:x8}' -f $timeStamp, $sizeImage

  # The debug directory (data directory 6), from RVA to file offset through the sections
  $dirs     = $optional + $(if ($pe32plus) { 112 } else { 96 })
  $debugRva = [BitConverter]::ToUInt32($b, $dirs + 6 * 8)
  $debugLen = [BitConverter]::ToUInt32($b, $dirs + 6 * 8 + 4)

  $sections = $optional + [BitConverter]::ToUInt16($b, $nt + 20)
  $count    = [BitConverter]::ToUInt16($b, $nt + 6)

  function ToOffset ([uint32] $rva) {
    for ($i = 0; $i -lt $count; $i++) {
      $s    = $sections + $i * 40
      $va   = [BitConverter]::ToUInt32($b, $s + 12)
      $size = [BitConverter]::ToUInt32($b, $s + 8)
      $raw  = [BitConverter]::ToUInt32($b, $s + 20)
      if ($rva -ge $va -and $rva -lt $va + $size) { return $rva - $va + $raw }
    }
    return -1
  }

  if ($debugRva -ne 0) {
    $d = ToOffset $debugRva
    for ($e = 0; $d -ge 0 -and $e -lt $debugLen / 28; $e++) {
      $entry = $d + $e * 28
      if ([BitConverter]::ToUInt32($b, $entry + 12) -ne 2) { continue }  # IMAGE_DEBUG_TYPE_CODEVIEW

      $cv = [BitConverter]::ToUInt32($b, $entry + 24)                    # PointerToRawData
      if ([BitConverter]::ToUInt32($b, $cv) -eq 0x53445352) {            # RSDS
        $g = $cv + 4
        $fp += '-{0:x8}{1:x4}{2:x4}' -f [BitConverter]::ToUInt32($b, $g), [BitConverter]::ToUInt16($b, $g + 4), [BitConverter]::ToUInt16($b, $g + 6)
        for ($k = 8; $k -lt 16; $k++) { $fp += '{0:x2}' -f $b[$g + $k] }
        $fp += '-{0:x}' -f [BitConverter]::ToUInt32($b, $g + 16)
      }
      break
    }
  }

  "$fp  # $path"
}
