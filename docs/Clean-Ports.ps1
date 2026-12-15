<#
.SYNOPSIS
    Cleans up a ports directory.

.DESCRIPTION
    For every game directory inside the given ports folder:
      1. Finds the Release folder that contains a *Port.exe file (checks
         both "<game>\Release" and "<game>\b\Release").
      2. Moves board.pack, SDL2.dll, libwinpthread-1.dll and every
         *Port.exe file up into the game directory itself (overwriting
         anything already there).
      3. Deletes everything else in the game directory, leaving only those
         files and the port's .titlescreen folder.

    Game directories that have no Release\*Port.exe are skipped with a
    warning and left untouched.

.PARAMETER PortsDir
    Path to the ports directory, e.g.
    C:\agent\capcomcps2recomp\.local\ports

.EXAMPLE
    .\Clean-Ports.ps1 -PortsDir "C:\agent\capcomcps2recomp\.local\ports" -WhatIf
    (dry run - shows what would happen, changes nothing)

.EXAMPLE
    .\Clean-Ports.ps1 -PortsDir "C:\agent\capcomcps2recomp\.local\ports"
    (actually cleans up)
#>
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory = $true)]
    [string]$PortsDir
)

$KeepFiles = @('board.pack', 'SDL2.dll', 'libwinpthread-1.dll')
# Wildcard for the port executable: matches CPS2Port.exe, FooPort.exe, etc.
$ExePattern = '*Port.exe'
# Folder kept in the game directory instead of moved up: the port's .titlescreen
# folder, holding the title screens F12 saves there.
$KeepDirs = @('.titlescreen')

if (-not (Test-Path -LiteralPath $PortsDir -PathType Container)) {
    throw "Ports directory not found: $PortsDir"
}

$gameDirs = Get-ChildItem -LiteralPath $PortsDir -Directory
if (-not $gameDirs) {
    Write-Host "No game directories found in $PortsDir - nothing to do."
    return
}

foreach ($game in $gameDirs) {
    $gamePath = $game.FullName

    # Locate the Release folder that actually holds a *Port.exe file.
    $releaseDir = $null
    foreach ($candidate in @(
            (Join-Path $gamePath 'Release'),
            (Join-Path $gamePath 'b\Release'))) {
        if ((Test-Path -LiteralPath $candidate -PathType Container) -and
            (Get-ChildItem -LiteralPath $candidate -Filter $ExePattern -File)) {
            $releaseDir = $candidate
            break
        }
    }

    if (-not $releaseDir) {
        Write-Warning "'$($game.Name)': no Release\$ExePattern found - skipping (left untouched)."
        continue
    }

    # 1) Move the keep files (plus any *Port.exe) up into the game directory.
    $moveNames = @($KeepFiles) + @(Get-ChildItem -LiteralPath $releaseDir -Filter $ExePattern -File | ForEach-Object { $_.Name })
    foreach ($name in $moveNames) {
        $src = Join-Path $releaseDir $name
        if (-not (Test-Path -LiteralPath $src -PathType Leaf)) {
            Write-Warning "'$($game.Name)': $name not found in $releaseDir."
            continue
        }
        $dst = Join-Path $gamePath $name
        if ($PSCmdlet.ShouldProcess("$src -> $dst", 'Move')) {
            Move-Item -LiteralPath $src -Destination $dst -Force
        }
    }

    # 2) Delete everything else in the game directory.
    foreach ($item in Get-ChildItem -LiteralPath $gamePath -Force) {
        if ($KeepFiles -contains $item.Name -or $KeepDirs -contains $item.Name -or $item.Name -like $ExePattern) { continue }
        if ($PSCmdlet.ShouldProcess($item.FullName, 'Delete')) {
            # The \\?\ prefix avoids MAX_PATH problems in deep build trees.
            Remove-Item -LiteralPath "\\?\$($item.FullName)" -Recurse -Force -ErrorAction Stop
        }
    }

    Write-Host "Cleaned: $($game.Name)"
}

Write-Host "Done."