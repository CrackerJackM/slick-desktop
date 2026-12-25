# Builds Slick for Windows from a clean folder. Not yet run on a real machine.
#
#   powershell -ExecutionPolicy Bypass -File build-win.ps1 -Work D:\SlickBuild
#
# Needs about 110 GB free and Helium's build tools already installed (Visual Studio with the
# C++ workload and Windows SDK, Python 3, Git, 7-Zip). Helium's own devutils\setup.ps1 installs
# those; it is NOT run from here because a Visual Studio install can ask for a restart.
# -LowPriority runs the build below normal priority so other programs on the machine stay quick.
param(
  [Parameter(Mandatory = $true)][string]$Work,
  [switch]$LowPriority
)
$ErrorActionPreference = 'Stop'
$slick = Split-Path -Parent $MyInvocation.MyCommand.Path
$pin = (Get-Content "$slick\HELIUM_REVISION" -Raw)
if ($pin -notmatch 'helium-windows\s+([0-9a-f]{40})') { throw 'HELIUM_REVISION has no helium-windows commit' }
$commit = $Matches[1]

$free = (Get-PSDrive ((Resolve-Path (Split-Path -Qualifier $Work)).Drive.Name)).Free / 1GB
if ($free -lt 110) { throw "Only $([int]$free) GB free on that drive; the build needs about 110 GB." }

New-Item -ItemType Directory -Force $Work | Out-Null
$repo = Join-Path $Work 'helium-windows'
if (-not (Test-Path $repo)) {
  git clone https://github.com/imputnet/helium-windows $repo
  git -C $repo checkout --recurse-submodules $commit
  git -C $repo submodule update --init --recursive
  python "$slick\layer.py" --platform-repo $repo
}
Set-Location $repo
if ($LowPriority) { (Get-Process -Id $PID).PriorityClass = 'BelowNormal' }
python build.py
python package.py
Write-Host "Done. Installers are in $repo\build"
