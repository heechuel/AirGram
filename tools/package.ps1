<#
.SYNOPSIS
  Builds a portable folder + zip of my-airplay-receiver that runs on any Windows 10/11 x64 PC
  without installing anything.

.DESCRIPTION
  The vcpkg dependencies (FFmpeg, OpenSSL, ...) are static libraries built against the DLL C/C++
  runtime (triplet x64-windows-static-md). Switching to the static runtime (/MT, x64-windows-static)
  would mean rebuilding every dependency, FFmpeg included. Instead the Visual C++ runtime DLLs the
  exe imports (MSVCP140.dll, VCRUNTIME140.dll, VCRUNTIME140_1.dll) are copied next to it from the
  Visual Studio "Redist" folder (Microsoft's supported app-local deployment). The Universal CRT
  (api-ms-win-crt-*) and every other import (d3d11, d3dcompiler_47, dnsapi, ...) ship with
  Windows 10/11.

  The script checks the exe's import table (dumpbin /dependents) and fails if any DLL would be
  missing on a clean Windows 10/11 PC.

  Output: build\dist\my-airplay-receiver-<version>-win64\  and  build\dist\my-airplay-receiver-<version>-win64.zip

.EXAMPLE
  .\tools\package.ps1              # build Release (with tests), then package
  .\tools\package.ps1 -SkipBuild   # package the existing build\msvc-release output
#>
param(
  [switch]$SkipBuild
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$preset = 'msvc-release'

if (-not $SkipBuild) {
  & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build.ps1') -Preset $preset
  if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
}
$exe = Join-Path $root "build\$preset\my-airplay-receiver.exe"
if (-not (Test-Path $exe)) { throw "not found: $exe (run without -SkipBuild)" }

# Version from vcpkg.json.
$version = (Get-Content (Join-Path $root 'vcpkg.json') -Raw | ConvertFrom-Json).'version-string'

# Visual Studio tools: dumpbin and the redistributable CRT folder.
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'MSVC build tools not found' }
$dumpbin = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC') -Recurse -Filter dumpbin.exe |
  Where-Object { $_.FullName -like '*\Hostx64\x64\*' } | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $dumpbin) { throw 'dumpbin.exe not found' }
$crt = Get-ChildItem (Join-Path $vs 'VC\Redist\MSVC') -Directory |
  Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } | Sort-Object { [version]$_.Name } -Descending |
  ForEach-Object { Get-ChildItem (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue } |
  Select-Object -First 1
if (-not $crt) { throw 'Visual C++ redistributable folder (VC\Redist\MSVC\<ver>\x64\Microsoft.VC*.CRT) not found' }

# Imports of the exe.
$deps = & $dumpbin.FullName /nologo /dependents $exe |
  ForEach-Object { $_.Trim() } | Where-Object { $_ -match '\.dll$' }

# DLLs present on every Windows 10/11 x64 installation.
$osDlls = @(
  'kernel32.dll', 'user32.dll', 'gdi32.dll', 'advapi32.dll', 'shell32.dll', 'ole32.dll', 'oleaut32.dll',
  'rpcrt4.dll', 'ws2_32.dll', 'iphlpapi.dll', 'dnsapi.dll', 'crypt32.dll', 'bcrypt.dll', 'secur32.dll',
  'd3d11.dll', 'dxgi.dll', 'd3dcompiler_47.dll', 'avrt.dll', 'ksuser.dll', 'mfplat.dll', 'imm32.dll',
  'shlwapi.dll', 'version.dll', 'winmm.dll', 'propsys.dll', 'comctl32.dll', 'userenv.dll', 'ntdll.dll'
)
# wlanapi.dll (Wi-Fi media streaming mode) is deliberately NOT in this list: Windows Server without the
# Wireless LAN Service lacks it, so WifiStreamingMode loads it at run time (LoadLibraryExW, System32).
# If it shows up in the import table again, packaging fails below.

$out = Join-Path $root "build\dist\my-airplay-receiver-$version-win64"
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force $out | Out-Null
Copy-Item $exe $out

$missing = @()
foreach ($d in $deps) {
  $name = $d.ToLowerInvariant()
  if ($name -like 'api-ms-win-*' -or $osDlls -contains $name) { continue }  # UCRT / OS
  $src = Join-Path $crt.FullName $d
  if (Test-Path $src) { Copy-Item $src $out; Write-Host "app-local runtime: $d" }
  else { $missing += $d }
}
if ($missing) { throw "No redistributable source for: $($missing -join ', '). Add it to the package or to the OS list after checking." }

# Helper files.
Copy-Item (Join-Path $root 'tools\firewall.ps1') $out
New-Item -ItemType Directory -Force (Join-Path $out 'licenses') | Out-Null
Copy-Item (Join-Path $root 'third_party\uxplay\LICENSE') (Join-Path $out 'licenses\UxPlay-LICENSE.txt')
$readme = @"
my-airplay-receiver $version (Windows 10/11 x64)

설치 없이 이 폴더째 복사해서 my-airplay-receiver.exe를 실행하면 됩니다.
(Visual C++ 런타임 DLL이 함께 들어 있어 재배포 패키지를 설치할 필요가 없습니다.)

처음 실행할 때
  - Windows 방화벽 창이 뜨면 "개인 네트워크" 허용을 선택하세요.
    또는 관리자 PowerShell에서:  .\firewall.ps1 -ExePath .\my-airplay-receiver.exe
  - Mac과 같은 Wi-Fi(또는 케이블)에 연결한 뒤, Mac의 화면 미러링 목록에서 이 PC 이름을 고르세요.
  - 해상도는 이 PC 모니터의 실제 해상도(최대 3840x2160)로 자동 설정됩니다. F1에서 바꿀 수 있습니다.

단축키
  F1 설정 · F2 로그 · F3 통계 HUD · F11 전체화면(Esc 해제) · Ctrl+T 항상 위 · Ctrl+H HW/SW 디코딩 · M 음소거

파일 위치
  설정  %APPDATA%\my-airplay-receiver\config.json
  로그  %LOCALAPPDATA%\my-airplay-receiver\logs\

라이선스
  AirPlay 프로토콜 처리는 UxPlay(GPL-3.0)를 사용합니다. licenses\ 폴더를 참고하세요.
"@
Set-Content -Path (Join-Path $out 'README.txt') -Value $readme -Encoding UTF8

# Re-check the packaged exe's imports against what is now in the folder.
foreach ($d in $deps) {
  $name = $d.ToLowerInvariant()
  if ($name -like 'api-ms-win-*' -or $osDlls -contains $name) { continue }
  if (-not (Test-Path (Join-Path $out $d))) { throw "packaged folder lacks $d" }
}

$zip = "$out.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $out '*') -DestinationPath $zip
$size = [math]::Round((Get-Item $zip).Length / 1MB, 1)
Write-Host "Imports: $($deps.Count) DLLs, all from Windows 10/11 or packaged app-local"
Write-Host "OK: $out"
Write-Host "OK: $zip ($size MB)"
