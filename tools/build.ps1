<#
.SYNOPSIS
  Configures, builds and tests my-airplay-receiver with MSVC + Ninja + vcpkg.
.EXAMPLE
  .\tools\build.ps1                 # msvc-debug
  .\tools\build.ps1 -Preset msvc-release
#>
param(
  [ValidateSet('msvc-debug', 'msvc-release')]
  [string]$Preset = 'msvc-debug',
  [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

# Refresh PATH/VCPKG_ROOT in case tools were installed after this shell started.
$env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
if (-not $env:VCPKG_ROOT) { $env:VCPKG_ROOT = [Environment]::GetEnvironmentVariable('VCPKG_ROOT', 'User') }
if (-not $env:VCPKG_ROOT) { throw 'VCPKG_ROOT is not set' }

# Install vcpkg dependencies BEFORE entering the dev shell. The dev-shell environment changes
# vcpkg's ABI hash and would force a full FFmpeg rebuild; the CMake preset therefore has
# VCPKG_MANIFEST_INSTALL=OFF and consumes build\vcpkg_installed directly.
& "$env:VCPKG_ROOT\vcpkg.exe" install --triplet x64-windows-static-md "--x-manifest-root=$root" "--x-install-root=$root\build\vcpkg_installed"
if ($LASTEXITCODE) { throw "vcpkg install failed ($LASTEXITCODE)" }

# Enter the MSVC developer environment (x64) unless cl.exe is already available.
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
  $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
  $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
  if (-not $vs) { throw 'MSVC build tools not found' }
  Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
  Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
}

Push-Location $root
try {
  cmake --preset $Preset
  if ($LASTEXITCODE) { throw "configure failed ($LASTEXITCODE)" }
  cmake --build --preset $Preset
  if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
  if (-not $SkipTests) {
    ctest --preset $Preset
    if ($LASTEXITCODE) { throw "tests failed ($LASTEXITCODE)" }
  }
  Write-Host "OK: $root\build\$Preset\my-airplay-receiver.exe"
} finally {
  Pop-Location
}
