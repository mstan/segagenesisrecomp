# Shared MinGW title build entry point. Product wrappers supply inputs/data only.
param(
  [Parameter(Mandatory)][string]$ProjectRoot,
  [Parameter(Mandatory)][string[]]$Rom,
  [Parameter(Mandatory)][string[]]$Prefix,
  [Parameter(Mandatory)][string[]]$Target,
  [string]$BuildDir = 'build',
  [ValidateSet('quick','release')][string]$Profile = 'quick',
  [string]$Python = 'python',
  [string]$EngineRoot = (Split-Path -Parent $PSScriptRoot),
  [string[]]$CMakeArgs = @(),
  [int]$Jobs = 3
)
$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath $ProjectRoot).Path
$build = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $project $BuildDir }
$pythonExe = (Get-Command $Python -ErrorAction Stop).Source
$arguments = @("$EngineRoot/tools/build_title.py", '--title', $project,
  '--build-dir', $build, '--profile', $Profile, '--jobs', "$Jobs", '--engine', $EngineRoot)
if ($Rom.Count -ne $Prefix.Count) { throw 'Supply one prefix for each original ROM.' }
for ($i=0; $i -lt $Rom.Count; $i++) { $arguments += @('--rom', $Rom[$i], '--prefix', $Prefix[$i]) }
foreach ($name in $Target) { $arguments += @('--target', $name) }
foreach ($setting in $CMakeArgs) { $arguments += "--cmake-arg=$setting" }
# Native stderr includes ordinary compiler warnings; use the actual exit status.
$previous = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try { & $pythonExe @arguments; $buildExit = $LASTEXITCODE }
finally { $ErrorActionPreference = $previous }
if ($buildExit) { throw "Shared MinGW build failed ($buildExit)" }
