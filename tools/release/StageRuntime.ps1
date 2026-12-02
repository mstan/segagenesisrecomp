param(
    [Parameter(Mandatory = $true)][string]$StageDir,
    [Parameter(Mandatory = $true)][string]$RuntimeBin
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'RuntimeDllClosure.ps1')
Copy-RuntimeDllClosure -StageDir $StageDir -SearchDirs @($RuntimeBin)
Assert-RuntimeDllClosure -StageDir $StageDir
