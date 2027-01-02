# Mechanical Windows release assembly. Title payload/provenance audits run first.
$platformCore = Join-Path $PSScriptRoot '../../external/shared-cores/recomp-platform-core/windows'
. (Join-Path $platformCore 'RuntimeDllClosure.ps1')
. (Join-Path $platformCore 'Archive.ps1')

function Assert-GenesisReleaseBuild {
  param([Parameter(Mandatory = $true)][string]$BuildDir)
  $cmake = (Get-Command cmake -ErrorAction Stop).Source
  & $cmake "-DGENESIS_RELEASE_BUILD_DIR=$BuildDir" -P "$PSScriptRoot/../../cmake/GenesisRequireRelease.cmake"
  if ($LASTEXITCODE -ne 0) { throw 'Release packaging refused: build the release profile first.' }
}

function Get-GenesisRuntimeSearchDirs {
  param([string[]]$SearchDirs = @())
  $dirs = @($SearchDirs)
  $compiler = Get-Command g++ -ErrorAction SilentlyContinue
  if ($compiler) { $dirs += Split-Path -Parent $compiler.Source }
  return @($dirs | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) } | Select-Object -Unique)
}

function Write-GenesisReleaseArchive {
  param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$StageDir,
    [Parameter(Mandatory = $true)][string]$Archive
  )
  Assert-GenesisReleaseBuild -BuildDir $BuildDir
  $stage = [IO.Path]::GetFullPath($StageDir).TrimEnd('\', '/')
  $files = @(Get-ChildItem -LiteralPath $stage -File -Recurse | Sort-Object FullName)
  if (-not $files.Count) { throw 'Release stage is empty' }
  foreach ($file in $files) {
    $rel = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
    if ($file.Attributes -band [IO.FileAttributes]::ReparsePoint -or
        $rel -match '(?i)\.(bin|gen|smd|srm|ram|vram|log|map|pdb|sav|replay(?:\..*)?)$' -or
        $rel -match '(?i)(settings\.ini|rom.*\.cfg|mods\.ini|rka-video\.ini|savestate|ramdump)') {
      throw "Forbidden release file: $rel"
    }
  }
  $archivePath = [IO.Path]::GetFullPath($Archive)
  [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($archivePath)) | Out-Null
  New-VerifiedReleaseArchive -Stage $stage -Zip $archivePath
  $hash = (Get-FileSha256 $archivePath).ToLowerInvariant()
  [IO.File]::WriteAllText("$archivePath.sha256", "$hash  $([IO.Path]::GetFileName($archivePath))`n", (New-Object Text.UTF8Encoding($false)))
  Write-Host "Built $archivePath ($($files.Count) files); SHA256 $hash"
}

function Complete-GenesisReleaseStage {
  param(
    [Parameter(Mandatory = $true)][string]$BuildDir,
    [Parameter(Mandatory = $true)][string]$StageDir,
    [Parameter(Mandatory = $true)][string]$Archive,
    [string[]]$SearchDirs = @()
  )
  $dirs = @(Get-GenesisRuntimeSearchDirs -SearchDirs $SearchDirs)
  $added = @(Copy-RuntimeDllClosure -StageDir $StageDir -SearchDirs $dirs)
  Assert-RuntimeDllClosure -StageDir $StageDir | Out-Null
  Write-Host "Staged dependency closure: $($added -join ', ')"
  Write-GenesisReleaseArchive -BuildDir $BuildDir -StageDir $StageDir -Archive $Archive
}
