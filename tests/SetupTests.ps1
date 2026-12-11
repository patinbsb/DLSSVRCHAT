$ErrorActionPreference='Stop'
$packageRoot=Split-Path $PSScriptRoot -Parent
$fixture=Join-Path $packageRoot ('build/setup-tests/run-'+(Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$bin=Join-Path $fixture 'bin/win64'
New-Item -ItemType Directory -Path $bin -Force | Out-Null
[IO.File]::WriteAllBytes((Join-Path $bin 'vrcompositor.exe'),[byte[]]@(0))
[IO.File]::WriteAllBytes((Join-Path $bin 'vrserver.exe'),[byte[]]@(0))
[IO.File]::WriteAllText((Join-Path $fixture '.dlssflow3-fixture'),'fixture')
# v11: a stand-in steamvr.vrsettings and the launcher's state file (fixture state folder).
$vrsettings=Join-Path $fixture 'config/steamvr.vrsettings'
New-Item -ItemType Directory -Path (Split-Path $vrsettings) -Force | Out-Null
$state=Join-Path $packageRoot 'build/setup-tests/state'
New-Item -ItemType Directory -Path $state -Force | Out-Null
$controlIni=Join-Path $state 'control.ini'
$results=@()
# Every action gets the fixture's settings file (Install now sets the refresh rate in it).
function Check([string]$action,[bool]$expected,[string]$label,[switch]$Settings,[int]$Rate=80){
 $extra=@('-VrSettingsPath',$vrsettings)
 if($Rate -ge 0){$extra+=@('-RefreshRate',$Rate)}
 $out=& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $packageRoot 'setup.ps1') -Action $action -SteamVRPath $fixture -TestFixture @extra 2>&1
 $code=$LASTEXITCODE
 if(($code -eq 0) -ne $expected){throw "$label failed: $out"}
 $script:results+=@{test=$label;passed=$true;message=($out -join "`n")}
}
function Lowered([string]$base,[int]$manual){[IO.File]::WriteAllText($controlIni,"[DLSSFLOW3]`r`nmode=2`r`nresolutionLowered=1`r`nresolutionBase=$base`r`nresolutionBaseManual=$manual`r`nscale=4`r`n")}
function Settings([string]$scale,[string]$manual){[IO.File]::WriteAllText($vrsettings,"{`n   `"steamvr`" : {`n      `"supersampleScale`" : $scale,`n      `"supersampleManualOverride`" : $manual,`n      `"lastVersion`" : `"2.9.1`"`n   },`n   `"steam.app.438100`" : {`n      `"resolutionScale`" : 80`n   }`n}`n")}
function Expect([string]$scale,[bool]$manual,[string]$label){
 $j=Get-Content -LiteralPath $vrsettings -Raw | ConvertFrom-Json
 if([math]::Abs([double]$j.steamvr.supersampleScale-[double]$scale) -gt 1e-6 -or [bool]$j.steamvr.supersampleManualOverride -ne $manual){throw "${label}: steamvr resolution is $($j.steamvr.supersampleScale)/$($j.steamvr.supersampleManualOverride)"}
 if($j.steamvr.lastVersion -ne '2.9.1' -or $j.'steam.app.438100'.resolutionScale -ne 80){throw "${label}: other SteamVR settings changed"}
 if([IO.File]::ReadAllText($controlIni) -notmatch '(?m)^resolutionLowered=0'){throw "${label}: control.ini still marks the resolution lowered"}
 $script:results+=@{test=$label;passed=$true;message="steamvr $scale manual $manual"}
}
# The refresh rate: a settings file with the rate between other keys ($null: no rate key), and its check.
function RateFile([string]$rate,[switch]$Last){
 $entries=[System.Collections.Generic.List[string]]@('"lastVersion" : "2.9.1"','"motionSmoothing" : false')
 if($rate){if($Last){$entries.Add("`"preferredRefreshRate`" : $rate")}else{$entries.Insert(1,"`"preferredRefreshRate`" : $rate")}}
 $body=$entries -join ",`n      "
 [IO.File]::WriteAllText($vrsettings,"{`n   `"LastKnown`" : {`n      `"preferredRefreshRate`" : 120`n   },`n   `"steamvr`" : {`n      $body`n   },`n   `"steam.app.438100`" : {`n      `"resolutionScale`" : 80`n   }`n}`n")}
function ExpectRate([string]$rate,[string]$label){
 $j=Get-Content -LiteralPath $vrsettings -Raw | ConvertFrom-Json
 $has=$j.steamvr.PSObject.Properties.Name -contains 'preferredRefreshRate'
 if($rate){if(-not $has -or [string]$j.steamvr.preferredRefreshRate -ne $rate){throw "${label}: refresh rate is $($j.steamvr.preferredRefreshRate), want $rate"}}
 elseif($has){throw "${label}: refresh rate key is $($j.steamvr.preferredRefreshRate), want none"}
 if($j.steamvr.lastVersion -ne '2.9.1' -or $j.steamvr.motionSmoothing -ne $false -or $j.'steam.app.438100'.resolutionScale -ne 80 -or $j.LastKnown.preferredRefreshRate -ne 120){throw "${label}: other SteamVR settings changed"}
 $script:results+=@{test=$label;passed=$true;message="refresh rate $(if($rate){$rate}else{'absent'})"}
}
if(Test-Path -LiteralPath $controlIni){Remove-Item -LiteralPath $controlIni}
RateFile '144'
Check Status $true 'clean status'
if($results[-1].message -notmatch 'refresh rate setting: 144 Hz'){throw 'Status does not report the refresh rate'}
[IO.File]::WriteAllText((Join-Path $bin 'dxgi.dll'),'prior installation')
$originalHash=(Get-FileHash -LiteralPath (Join-Path $bin 'dxgi.dll')).Hash
Check Install $false 'existing DLL conflict refused'
if((Get-FileHash -LiteralPath (Join-Path $bin 'dxgi.dll')).Hash -ne $originalHash){throw 'Conflicting DLL was changed'}
Remove-Item -LiteralPath (Join-Path $bin 'dxgi.dll')
# DLSSFLOW2 installed (its marker, then only its registered jitter driver): Install refuses and names DLSSFLOW2's Revert; nothing of it is touched.
[IO.File]::WriteAllText((Join-Path $bin 'dlssflow2-install.json'),'{}')
Check Install $false 'DLSSFLOW2 installation refused'
if($results[-1].message -notmatch 'DLSSFLOW2 launcher'){throw 'The refusal does not tell the user to revert DLSSFLOW2'}
if(-not (Test-Path -LiteralPath (Join-Path $bin 'dlssflow2-install.json')) -or (Test-Path -LiteralPath (Join-Path $bin 'dxgi.dll'))){throw 'DLSSFLOW2 refusal changed files'}
Check Status $true 'status names DLSSFLOW2'
if($results[-1].message -notmatch 'DLSSFLOW2 is installed'){throw 'Status does not report DLSSFLOW2'}
Remove-Item -LiteralPath (Join-Path $bin 'dlssflow2-install.json')
Add-Content -LiteralPath (Join-Path $fixture 'driver-registration.txt') -Value 'adddriver C:\somewhere\dlssflow2jitter'
Check Install $false 'registered DLSSFLOW2 jitter driver refused'
Add-Content -LiteralPath (Join-Path $fixture 'driver-registration.txt') -Value 'removedriver C:\somewhere\dlssflow2jitter'
# A settings file that is missing or not JSON: Install refuses before any file changes.
Remove-Item -LiteralPath $vrsettings
Check Install $false 'missing steamvr.vrsettings refused'
if(Test-Path -LiteralPath (Join-Path $bin 'dxgi.dll')){throw 'Install without settings changed files'}
[IO.File]::WriteAllText($vrsettings,'{ "steamvr" : { ');$broken=(Get-FileHash -LiteralPath $vrsettings).Hash
Check Install $false 'broken steamvr.vrsettings refused at install'
if((Test-Path -LiteralPath (Join-Path $bin 'dxgi.dll')) -or (Get-FileHash -LiteralPath $vrsettings).Hash -ne $broken){throw 'Install with a broken settings file changed files'}
if((Test-Path -LiteralPath (Join-Path $fixture 'driver-registration.txt')) -and (Get-Content -LiteralPath (Join-Path $fixture 'driver-registration.txt') -Tail 1) -like 'adddriver *dlssflow3jitter'){throw 'A refused install registered the jitter driver'}
RateFile '144'
for($cycle=0;$cycle -lt 3;$cycle++){
 # Cycle 2 installs over a file without the rate key (Revert then removes the key Install added).
 if($cycle -eq 2){RateFile $null -Last}
 Check Install $true "install $cycle"
 ExpectRate '80' "install $cycle sets 80 Hz"
 if($results[-2].message -notmatch '80 Hz'){throw 'The install message does not name the refresh rate'}
 $registration=Join-Path $fixture 'driver-registration.txt'
 $driverFolder=Join-Path $packageRoot 'dlssflow3jitter'
 if((Test-Path -LiteralPath $driverFolder) -and (Get-Content -LiteralPath $registration -Tail 1) -notlike 'adddriver *dlssflow3jitter'){throw 'Install did not register the jitter driver'}
 Check Status $true "installed status $cycle"
 Check Install $false "duplicate install $cycle refused"
 if($cycle -eq 0){
  Add-Content -LiteralPath (Join-Path $bin 'dlssflow3.ini') -Value '; user changed this'
  # A modified file must not block Revert: it is moved into the backup folder, everything else is removed.
  Check Revert $true 'modified installation still reverts'
  foreach($name in @('dxgi.dll','dlssflow3_bridge.dll','nvngx_dlss.dll','dlssflow3.ini','dlssflow3-install.json')){if(Test-Path -LiteralPath (Join-Path $bin $name)){throw "Revert left $name behind"}}
  $kept=@(Get-ChildItem -LiteralPath (Join-Path $state 'backup') -Recurse -Filter 'dlssflow3.ini' | Where-Object { $_.Directory.Name -like 'modified-at-revert-*' })
  if($kept.Count -lt 1 -or -not ((Get-Content -LiteralPath $kept[-1].FullName -Raw) -match 'user changed this')){throw 'Modified dlssflow3.ini was not kept in the backup folder'}
  if($results[-1].message -notmatch 'moved \(not deleted\)'){throw 'Revert did not report the moved file'}
  ExpectRate '144' 'modified revert restores the refresh rate'
  Check Install $true 'reinstall after modified revert'
 }
 if($cycle -eq 1){
  # The launcher lowered SteamVR (Auto, recorded as 1.5) and then died: Revert puts it back.
  Settings '0.3521' 'true';Lowered '1.5' 0
  # Settings rewrites the file without the rate key: the user's later choice (the SteamVR default) stays.
  Check Revert $true 'revert restores a lowered SteamVR resolution' -Settings
  Expect '1.5' $false 'revert restored Auto 1.5'
  if($results[-2].message -notmatch 'changed after installation'){throw 'Revert did not report a refresh rate changed after installation'}
  $j=Get-Content -LiteralPath $vrsettings -Raw | ConvertFrom-Json
  if($j.steamvr.PSObject.Properties.Name -contains 'preferredRefreshRate'){throw 'Revert overwrote a refresh rate the user changed'}
  RateFile '144'
 } else {
  Check Revert $true "revert $cycle"
  if($cycle -eq 0){ExpectRate '144' 'revert restores 144 Hz'}else{ExpectRate $null 'revert removes the rate key it added'}
 }
 if(Test-Path -LiteralPath (Join-Path $bin 'dxgi.dll')){throw 'Owned file remains after revert'}
 if((Test-Path -LiteralPath $driverFolder) -and (Get-Content -LiteralPath $registration -Tail 1) -notlike 'removedriver *dlssflow3jitter'){throw 'Revert did not remove the jitter driver'}
}
# The rate as the last key of its section, and another section's key of the same name, stay valid JSON.
RateFile '144' -Last
Check Install $true 'install with the rate as the last key'
ExpectRate '80' 'install sets 80 Hz in place'
Check Revert $true 'revert with the rate as the last key'
ExpectRate '144' 'revert restores 144 Hz in place'
# Default install (-RefreshRate 0) leaves preferredRefreshRate untouched (safe for non-Index headsets).
RateFile '90'
Check Install $true 'default install keeps refresh rate untouched' -Rate 0
ExpectRate '90' 'default install did not alter 90 Hz'
if(-not (Test-Path -LiteralPath (Join-Path $state 'driver/dlssflow3jitter/bin/win64/driver_dlssflow3jitter.dll'))){throw 'Jitter driver was not copied to permanent state folder'}
Check Revert $true 'revert after default install' -Rate 0
ExpectRate '90' 'revert keeps 90 Hz untouched'
# The user picks 90 Hz while installed: Revert leaves it.
RateFile '144'
Check Install $true 'install before a user rate change'
RateFile '90'
Check Revert $true 'revert after a user rate change'
ExpectRate '90' 'revert keeps the user''s 90 Hz'
# Crash recovery with SteamVR closed (the launcher runs this at its next start).
Settings '0.42' 'true';Lowered '1.25' 1
Check RestoreResolution $true 'restore lowered Custom resolution' -Settings
Expect '1.25' $true 'restored Custom 1.25'
if(-not(Test-Path -LiteralPath ($vrsettings+'.dlssflow3-backup'))){throw 'No backup of steamvr.vrsettings was kept'}
$before=(Get-FileHash -LiteralPath $vrsettings).Hash
Check RestoreResolution $true 'second restore changes nothing' -Settings
if((Get-FileHash -LiteralPath $vrsettings).Hash -ne $before){throw 'A second restore changed steamvr.vrsettings'}
# Missing keys are added to the steamvr section; a broken file is left alone.
[IO.File]::WriteAllText($vrsettings,"{`n   `"steamvr`" : {`n      `"lastVersion`" : `"2.9.1`"`n   },`n   `"steam.app.438100`" : {`n      `"resolutionScale`" : 80`n   }`n}`n");Lowered '1' 0
Check RestoreResolution $true 'restore adds missing keys' -Settings
Expect '1' $false 'restored Auto 1 into a section without the keys'
[IO.File]::WriteAllText($vrsettings,'{ "steamvr" : { ');Lowered '1.5' 1;$broken=(Get-FileHash -LiteralPath $vrsettings).Hash
Check RestoreResolution $false 'broken steamvr.vrsettings refused' -Settings
if((Get-FileHash -LiteralPath $vrsettings).Hash -ne $broken){throw 'A broken steamvr.vrsettings was changed'}
Remove-Item -LiteralPath $controlIni
Remove-Item -LiteralPath (Join-Path $fixture '.dlssflow3-fixture')
Check Install $false 'fixture marker required'
@{passed=$true;tests=$results;fixture=$fixture;liveSteamVRChanged=$false} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $packageRoot 'evidence/setup-tests.json') -Encoding utf8
Write-Output ('PASS '+$results.Count+' setup cases; live SteamVR untouched')
