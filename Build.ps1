param(
 [string]$RevisionName='dlssflow4-12',
 [string]$BridgeRevision='dlssflow4-12',
 [string]$Defaults='',
 [switch]$CreateReleaseZip,
 [string]$ReleaseVersion='v1.0.0'
)
# DLSSVRCHAT v1 (DLSSFLOW4) build, verification, and staging script.
# Builds with CMake (Visual Studio 17 2022, empty defaults by default), runs all fast offline tests,
# stages updates/<RevisionName>/package, writes package-manifest.json with SHA-256 hashes,
# and optionally creates DLSSVRCHAT-<ReleaseVersion>-win64.zip + SHA256SUMS.txt.
$ErrorActionPreference='Stop'
$root=$PSScriptRoot
$revision=Join-Path $root ('updates/'+$RevisionName)
$package=Join-Path $revision 'package'
function Checked([string]$program,[string[]]$arguments){& $program @arguments;if($LASTEXITCODE -ne 0){throw "$program failed ($LASTEXITCODE)"}}
function Digest([string]$p){(Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash}

Push-Location $root
try {
 Checked 'cmake' @('-S','.','-B','build','-G','Visual Studio 17 2022','-A','x64',"-DDLSSFLOW4_BRIDGE_REVISION=$BridgeRevision","-DDLSSFLOW4_DEFAULTS=$Defaults")
 Checked 'cmake' @('--build','build','--config','Release','-j','8')

 # Run all fast offline tests.
 $tests=@(
  'dlssflow4_rs_test.exe',
  'dlssflow4_carrier_test.exe',
  'dlssflow4_jitter_driver_test.exe',
  'dlssflow4_lever_picture_test.exe',
  'dlssflow4_launcher_enabled_test.exe',
  'dlssflow4_launcher_fps_test.exe',
  'dlssflow4_build_defaults_test.exe',
  'dlssflow4_vr_overlay_test.exe'
 )
 foreach($t in $tests){
  Write-Host "Running $t..."
  Checked (Join-Path $root ('build/Release/'+$t)) @()
 }
 Write-Host "Running dlssflow4_jitter_driver_test.exe at 80 Hz..."
 $prevHz=$env:D2_DISPLAY_HZ;$env:D2_DISPLAY_HZ='80'
 try { Checked (Join-Path $root 'build/Release/dlssflow4_jitter_driver_test.exe') @() } finally { $env:D2_DISPLAY_HZ=$prevHz }

 $unityGateRan=$false
 if(Test-Path -LiteralPath (Join-Path $root 'temp/unity-d4n1-1008x1120.rgba')){
  Write-Host "Verifying Unity CarrierD4N1.shader render..."
  Checked (Join-Path $root 'build/Release/dlssflow4_carrier_test.exe') @('--rgba',(Join-Path $root 'temp/unity-d4n1-1008x1120.rgba'),'1008','1120')
  $unityGateRan=$true
 }

 # Never delete a package that holds a SteamVR installation backup or is currently installed in SteamVR.
 if(Test-Path -LiteralPath (Join-Path $package 'backup')){
  throw "Refusing to overwrite ${package}: package/backup exists (holds SteamVR backup files). Use a new -RevisionName."
 }
 $steamMarker='C:\Program Files (x86)\Steam\steamapps\common\SteamVR\bin\win64\dlssflow3-install.json'
 if(Test-Path -LiteralPath $steamMarker){
  try {
   $inst=Get-Content -LiteralPath $steamMarker -Raw | ConvertFrom-Json
   $pkgFull=([IO.Path]::GetFullPath($package)).TrimEnd('\')+'\'
   if(($inst.backup -and ([IO.Path]::GetFullPath([string]$inst.backup)).StartsWith($pkgFull,[StringComparison]::OrdinalIgnoreCase)) -or
      ($inst.jitterDriverPath -and ([IO.Path]::GetFullPath([string]$inst.jitterDriverPath)).StartsWith($pkgFull,[StringComparison]::OrdinalIgnoreCase))){
    throw "Refusing to overwrite ${package}: currently referenced by installed SteamVR marker ($steamMarker). Use a new -RevisionName."
   }
  } catch { if($_.Exception.Message -like 'Refusing to overwrite*'){throw} }
 }
 if(Test-Path -LiteralPath $package){Remove-Item -LiteralPath $package -Recurse -Force}
 foreach($d in @('files','avatar','licenses','tests','dlssflow3jitter/bin/win64')){New-Item -ItemType Directory -Path (Join-Path $package $d) -Force | Out-Null}
 Copy-Item -LiteralPath 'build/Release/DLSSVRCHAT.exe','openvr_api.dll','setup.ps1','Revert-DLSSVRCHAT.bat','LICENSE','THIRD_PARTY_NOTICES.md' -Destination $package -Force
 Copy-Item -LiteralPath 'RELEASE-README.md' -Destination (Join-Path $package 'README.txt') -Force
 foreach($lic in @('vrupscale.txt','OpenVR.txt','MinHook.txt','NVIDIA-DLSS.txt')){
  Copy-Item -LiteralPath (Join-Path 'licenses' $lic) -Destination (Join-Path $package 'licenses') -Force
 }
 Copy-Item -LiteralPath 'build/Release/dlssflow3_bridge.dll' -Destination (Join-Path $package 'files') -Force
 Copy-Item -LiteralPath 'files/dxgi.dll','files/nvngx_dlss.dll','files/dlssflow3.ini' -Destination (Join-Path $package 'files') -Force
 Copy-Item -LiteralPath 'avatar/README.txt' -Destination (Join-Path $package 'avatar') -Force
 Get-ChildItem -LiteralPath (Join-Path $root 'avatar') -Filter '*.unitypackage' -ErrorAction SilentlyContinue | ForEach-Object {
  Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $package 'avatar') -Force
 }
 if(Test-Path -LiteralPath 'tests/SetupTests.ps1'){Copy-Item -LiteralPath 'tests/SetupTests.ps1' -Destination (Join-Path $package 'tests') -Force}
 Copy-Item -LiteralPath 'src/driver.vrdrivermanifest' -Destination (Join-Path $package 'dlssflow3jitter') -Force
 Copy-Item -LiteralPath 'build/Release/driver_dlssflow3jitter.dll' -Destination (Join-Path $package 'dlssflow3jitter/bin/win64') -Force

 $passed=@('cpu-8','jitter-driver-80hz','carrier-d4n1-gpu-cpu','vr-overlay-layout')
 $waived=@('ngx-replay-scoreboard','clip-pacing','headset-validation')
 if($unityGateRan){$passed+='unity-d4n1-1008x1120'}else{$waived+='unity-d4n1-1008x1120'}

 $fileList=@('dxgi.dll','dlssflow3_bridge.dll','nvngx_dlss.dll','dlssflow3.ini') | ForEach-Object {
  [ordered]@{name=$_;sha256=(Digest (Join-Path $package ('files/'+$_)))}
 }
 $manifest=[ordered]@{
  packageId='DLSSFLOW3-1'
  packageRevision=$RevisionName
  bridgeRevision=$BridgeRevision
  releaseVersion=$ReleaseVersion
  protocol='D4N1'
  ready=$true
  headsetValidated=$false
  builtUtc=(Get-Date).ToUniversalTime().ToString('o')
  files=$fileList
  jitterDriver=[ordered]@{
   folder='dlssflow3jitter'
   dllSha256=(Digest (Join-Path $package 'dlssflow3jitter/bin/win64/driver_dlssflow3jitter.dll'))
   manifestSha256=(Digest (Join-Path $package 'dlssflow3jitter/driver.vrdrivermanifest'))
  }
  gatesPassed=$passed
  waivedGates=$waived
 }
 $manifestJson=$manifest | ConvertTo-Json -Depth 8
 [IO.File]::WriteAllText((Join-Path $package 'package-manifest.json'),$manifestJson,(New-Object Text.UTF8Encoding($false)))
 if(Test-Path -LiteralPath (Join-Path $package 'tests/SetupTests.ps1')){
  Write-Host "Running SetupTests.ps1..."
  New-Item -ItemType Directory -Path (Join-Path $package 'evidence') -Force | Out-Null
  Checked 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',(Join-Path $package 'tests/SetupTests.ps1'))
  if(Test-Path -LiteralPath (Join-Path $package 'build')){Remove-Item -LiteralPath (Join-Path $package 'build') -Recurse -Force}
  if(Test-Path -LiteralPath (Join-Path $package 'backup')){Remove-Item -LiteralPath (Join-Path $package 'backup') -Recurse -Force}
  if(Test-Path -LiteralPath (Join-Path $package 'evidence')){Remove-Item -LiteralPath (Join-Path $package 'evidence') -Recurse -Force}
  if(Test-Path -LiteralPath (Join-Path $package 'tests')){Remove-Item -LiteralPath (Join-Path $package 'tests') -Recurse -Force}
  $manifest.gatesPassed+='setup-tests'
  [IO.File]::WriteAllText((Join-Path $package 'package-manifest.json'),($manifest | ConvertTo-Json -Depth 8),(New-Object Text.UTF8Encoding($false)))
 }
 if($CreateReleaseZip){
  $zipName="DLSSVRCHAT-$ReleaseVersion-win64.zip"
  $zipPath=Join-Path $revision $zipName
  if(Test-Path -LiteralPath $zipPath){Remove-Item -LiteralPath $zipPath -Force}
  Compress-Archive -Path (Join-Path $package '*') -DestinationPath $zipPath -CompressionLevel Optimal
  $sumLines=@(
   "$(Digest $zipPath)  $zipName",
   "$(Digest (Join-Path $package 'DLSSVRCHAT.exe'))  DLSSVRCHAT.exe",
   "$(Digest (Join-Path $package 'files/dlssflow3_bridge.dll'))  files/dlssflow3_bridge.dll",
   "$(Digest (Join-Path $package 'files/dxgi.dll'))  files/dxgi.dll",
   "$(Digest (Join-Path $package 'dlssflow3jitter/bin/win64/driver_dlssflow3jitter.dll'))  dlssflow3jitter/bin/win64/driver_dlssflow3jitter.dll"
  )
  Get-ChildItem -LiteralPath (Join-Path $package 'avatar') -Filter '*.unitypackage' -ErrorAction SilentlyContinue | ForEach-Object {
   $sumLines += "$(Digest $_.FullName)  $($_.Name)"
  }
  $sums = $sumLines -join "`n"
  [IO.File]::WriteAllText((Join-Path $revision 'SHA256SUMS.txt'),$sums + "`n",(New-Object Text.UTF8Encoding($false)))
  Write-Host "Release ZIP created: $zipPath"
 }
 Write-Host "Staged DLSSVRCHAT package: $package"
 Write-Host "Bridge SHA-256: $((Digest (Join-Path $package 'files/dlssflow3_bridge.dll')))"
} finally {
 Pop-Location
}
