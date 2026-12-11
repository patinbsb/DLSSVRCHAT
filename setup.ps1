param(
    [ValidateSet('Status','Install','Revert','RestoreResolution')][string]$Action = 'Status',
    [string]$SteamVRPath,
    [string]$VrSettingsPath,
    [int]$RefreshRate = 0,
    [switch]$TestFixture
)
$ErrorActionPreference = 'Stop'
$packageRoot = [IO.Path]::GetFullPath($PSScriptRoot)
$packageId = 'DLSSFLOW3-1'
$stateFolder = if($TestFixture){Join-Path $packageRoot 'build/setup-tests/state'}else{Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'DLSSVRCHAT'}
[IO.Directory]::CreateDirectory($stateFolder) | Out-Null
$resultPath = Join-Path $stateFolder 'setup-result.json'
# Avoid inherited PowerShell module paths from GUI launch environments.
function FileDigest([string]$path) {
    $stream=[IO.File]::OpenRead($path)
    $algorithm=[Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-','') }
    finally { $stream.Dispose(); $algorithm.Dispose() }
}
# v11: the launcher lowers SteamVR's global resolution while VRChat runs DLSS and records the
# user's own value in control.ini (resolutionLowered, resolutionBase, resolutionBaseManual). It
# restores the value itself through OpenVR; this puts it back in steamvr.vrsettings with SteamVR
# closed (after a crash, and on Revert). Only those two keys of the "steamvr" section change.
function SteamVrSettingsFile {
    if ($VrSettingsPath) {
        if ($TestFixture) {
            $fixtureRoot = [IO.Path]::GetFullPath((Join-Path $packageRoot 'build/setup-tests')).TrimEnd('\') + '\'
            if (-not ([IO.Path]::GetFullPath($VrSettingsPath)).StartsWith($fixtureRoot,[StringComparison]::OrdinalIgnoreCase)) { throw 'Fixture settings path must be inside build/setup-tests.' }
        }
        return [IO.Path]::GetFullPath($VrSettingsPath)
    }
    if ($TestFixture) { throw 'Fixture mode requires -VrSettingsPath.' }
    $paths = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'openvr/openvrpaths.vrpath'
    if (Test-Path -LiteralPath $paths) {
        $config = @((Get-Content -LiteralPath $paths -Raw | ConvertFrom-Json).config) | Where-Object { $_ } | Select-Object -First 1
        if ($config) { return Join-Path $config 'steamvr.vrsettings' }
    }
    $steam = (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($steam) { return Join-Path $steam 'config/steamvr.vrsettings' }
    return $null
}
# The span of the "steamvr" section's object in the settings text: from its '{' to just after its '}'.
# Braces inside strings do not count.
function SteamVrSectionSpan([string]$json) {
    $at = [regex]::Match($json,'"steamvr"\s*:\s*\{')
    if (-not $at.Success) { return $null }
    $open = $at.Index + $at.Length - 1
    $depth = 0; $inString = $false
    for ($i = $open; $i -lt $json.Length; $i++) {
        $c = $json[$i]
        if ($inString) { if ($c -eq '\') { $i++ } elseif ($c -eq '"') { $inString = $false }; continue }
        if ($c -eq '"') { $inString = $true } elseif ($c -eq '{') { $depth++ } elseif ($c -eq '}') { $depth--; if ($depth -eq 0) { return @{start=$open;end=$i+1} } }
    }
    return $null
}
# Sets (value text) or removes ($null) keys of the "steamvr" section, then writes the file atomically with a
# one-time .dlssflow3-backup. Refuses a file that is not JSON, before and after the edit. Returns the
# previous raw value text of every key ($null where it was absent).
function EditSteamVrSettings([string]$file, [System.Collections.Specialized.OrderedDictionary]$keys) {
    $json = [IO.File]::ReadAllText($file)
    $null = $json | ConvertFrom-Json   # refuse a file that is not JSON
    $span = SteamVrSectionSpan $json
    if (-not $span) { throw 'steamvr.vrsettings has no "steamvr" section; nothing changed.' }
    $section = $json.Substring($span.start, $span.end - $span.start)
    $previous = @{}
    $value = '(true|false|-?[0-9.eE+-]+)'
    foreach ($name in $keys.Keys) {
        $key = '"' + [regex]::Escape($name) + '"\s*:\s*'
        $found = [regex]::Match($section, $key + $value)
        $previous[$name] = if ($found.Success) { $found.Groups[1].Value } else { $null }
        $new = $keys[$name]
        if ($null -ne $new) {
            if ($found.Success) { $section = [regex]::Replace($section, '(' + $key + ')' + $value, '${1}' + $new, 1) }
            else { $comma = if ($section.Substring(1, $section.Length - 2).Trim()) { ',' } else { '' }; $section = $section.Insert(1, "`n      `"" + $name + "`" : " + $new + $comma) }
        } elseif ($found.Success) {
            # Take the key out with one of its commas, so the section stays valid JSON.
            $after = [regex]::Match($section, '\s*' + $key + $value + '\s*,')
            if ($after.Success) { $section = $section.Remove($after.Index, $after.Length) }
            else { $before = [regex]::Match($section, ',\s*' + $key + $value); if ($before.Success) { $section = $section.Remove($before.Index, $before.Length) } else { $section = [regex]::Replace($section, '\s*' + $key + $value, '', 1) } }
        }
    }
    $edited = $json.Substring(0, $span.start) + $section + $json.Substring($span.end)
    $null = $edited | ConvertFrom-Json
    if ($edited -ne $json) {
        $backup = $file + '.dlssflow3-backup'
        if (-not (Test-Path -LiteralPath $backup)) { Copy-Item -LiteralPath $file -Destination $backup }
        $temp = $file + '.dlssflow3-tmp'
        [IO.File]::WriteAllText($temp, $edited, (New-Object Text.UTF8Encoding($false)))
        Move-Item -LiteralPath $temp -Destination $file -Force
    }
    return $previous
}
# DLSSFLOW3 is tuned for the Index at 80 Hz: a 12.5 ms display tick leaves the GPU room for a denser DLSS
# output and a sharper presentation filter while VRChat is CPU-bound (VRChat then runs at 80, 40 or 26.7 fps).
# Install sets steamvr.preferredRefreshRate and records the user's value (pass -RefreshRate 0 to leave it untouched);
# Revert puts it back unless the user has chosen another rate since.
$targetRefreshRate = if ($RefreshRate -gt 0) { [string]$RefreshRate } else { $null }
function RestoreResolution {
    $ini = Join-Path $stateFolder 'control.ini'
    if (-not (Test-Path -LiteralPath $ini)) { return @{restored=$false;message='SteamVR resolution was not changed by DLSSVRCHAT.'} }
    $text = [IO.File]::ReadAllText($ini)
    if ($text -notmatch '(?m)^resolutionLowered=1\s*$') { return @{restored=$false;message='SteamVR resolution was not changed by DLSSVRCHAT.'} }
    $base = 1.0
    if ($text -match '(?m)^resolutionBase=([0-9.]+)\s*$') { $base = [double]::Parse($Matches[1],[Globalization.CultureInfo]::InvariantCulture) }
    if (-not ($base -gt 0.05 -and $base -lt 10)) { $base = 1.0 }
    $manual = $text -match '(?m)^resolutionBaseManual=1\s*$'
    $steamVrRunning = @((Get-Process -Name vrcompositor,vrserver -ErrorAction SilentlyContinue)).Count -gt 0
    if ($steamVrRunning -and -not $TestFixture) { return @{restored=$false;message='SteamVR is running: start the DLSSVRCHAT launcher, which restores the resolution through SteamVR.'} }
    $file = SteamVrSettingsFile
    if (-not $file -or -not (Test-Path -LiteralPath $file)) { throw 'steamvr.vrsettings was not found; set SteamVR resolution by hand.' }
    $scale = $base.ToString('0.####',[Globalization.CultureInfo]::InvariantCulture)
    $flag = if ($manual) { 'true' } else { 'false' }
    $keys = [ordered]@{}; $keys['supersampleScale'] = $scale; $keys['supersampleManualOverride'] = $flag
    $null = EditSteamVrSettings $file $keys
    # Use Win32 WritePrivateProfileStringW so CRLF line endings and non-UTF8/UTF-16 INI encodings stay intact.
    if (-not ('DlssFlowIni' -as [type])) {
        Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public static class DlssFlowIni { [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern bool WritePrivateProfileStringW(string s, string k, string v, string f); }'
    }
    $null = [DlssFlowIni]::WritePrivateProfileStringW('DLSSFLOW3','resolutionLowered','0',$ini)
    return @{restored=$true;message=('SteamVR resolution restored to ' + $scale + ($(if($manual){' (Custom)'}else{' (Auto)'})) + '.');file=$file}
}
# The preferred refresh rate in the settings file, as its raw value text ($null when absent or unreadable).
function PreferredRefreshRate([string]$file) {
    if (-not $file -or -not (Test-Path -LiteralPath $file)) { return $null }
    try { $rate = (Get-Content -LiteralPath $file -Raw | ConvertFrom-Json).steamvr.preferredRefreshRate } catch { return $null }
    if ($null -eq $rate) { return $null }
    return ([string]$rate)
}
# Revert's half of the refresh-rate change. Never throws: a settings problem must not block removing the files.
function RestoreRefreshRate($record) {
    if (-not $record -or -not $record.file) { return '' }
    try {
        $file = [string]$record.file
        if (-not (Test-Path -LiteralPath $file)) { return " steamvr.vrsettings was not found; set the headset's refresh rate in SteamVR > Settings > Video." }
        $current = PreferredRefreshRate $file
        $original = if ($record.existed) { [string]$record.original } else { $null }
        if ($current -ne [string]$record.installed) {
            $shown = if ($null -eq $current) { 'the SteamVR default' } else { $current + ' Hz' }
            return " The refresh rate stays at ${shown}: it was changed after installation."
        }
        $keys = [ordered]@{}; $keys['preferredRefreshRate'] = $original
        $null = EditSteamVrSettings $file $keys
        if ($null -eq $original) { return ' Refresh rate setting removed (SteamVR default), as before installation.' }
        return " Refresh rate restored to $original Hz."
    } catch { return " The refresh rate was not restored ($($_.Exception.Message)); set it in SteamVR > Settings > Video." }
}
function Finish([bool]$success, [string]$message, $details) {
    [ordered]@{ success=$success; action=$Action; message=$message; details=$details; time=(Get-Date).ToString('o') } |
        ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $resultPath -Encoding UTF8
    Write-Output $message
    if (-not $success) { exit 1 }
}
try {
    if ($Action -eq 'RestoreResolution') { $r = RestoreResolution; Finish $true $r.message $r; exit 0 }
    $names = @('dxgi.dll','dlssflow3_bridge.dll','nvngx_dlss.dll','dlssflow3.ini')
    $manifest = $null; $jitterDriverSource = $null
    if ($Action -ne 'Revert') {
        $manifest = Get-Content -LiteralPath (Join-Path $packageRoot 'package-manifest.json') -Raw | ConvertFrom-Json
        if ($manifest.packageId -ne $packageId -or -not $manifest.ready) { throw 'Package validation is incomplete. Installation is disabled.' }
        foreach ($name in $names) {
            $entry = @($manifest.files | Where-Object { $_.name -eq $name })
            if ($entry.Count -ne 1) { throw "Missing package manifest entry: $name" }
            $file = Join-Path $packageRoot ('files/' + $name)
            if ((FileDigest $file) -ne $entry[0].sha256) { throw "Package file failed integrity: $name" }
        }
        $jitterDriverSource = if ($manifest.jitterDriver) { [IO.Path]::GetFullPath((Join-Path $packageRoot $manifest.jitterDriver.folder)) } else { $null }
        if ($jitterDriverSource) {
            if ((FileDigest (Join-Path $jitterDriverSource 'bin/win64/driver_dlssflow3jitter.dll')) -ne $manifest.jitterDriver.dllSha256) { throw 'Package file failed integrity: driver_dlssflow3jitter.dll' }
            if ((FileDigest (Join-Path $jitterDriverSource 'driver.vrdrivermanifest')) -ne $manifest.jitterDriver.manifestSha256) { throw 'Package file failed integrity: driver.vrdrivermanifest' }
        }
    }
    $candidates = @()
    if ($SteamVRPath) { $candidates += $SteamVRPath }
    else {
        $paths = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'openvr/openvrpaths.vrpath'
        if (Test-Path -LiteralPath $paths) { $candidates += @((Get-Content -LiteralPath $paths -Raw | ConvertFrom-Json).runtime) }
        $steam = (Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
        if ($steam) { $candidates += Join-Path $steam 'steamapps/common/SteamVR' }
        $candidates += 'C:/Program Files (x86)/Steam/steamapps/common/SteamVR'
    }
    $runtimeRoot = $null
    foreach ($candidate in $candidates) {
        if ((Test-Path -LiteralPath (Join-Path $candidate 'bin/win64/vrcompositor.exe')) -and
            (Test-Path -LiteralPath (Join-Path $candidate 'bin/win64/vrserver.exe'))) { $runtimeRoot = [IO.Path]::GetFullPath($candidate); break }
    }
    if (-not $runtimeRoot) { throw 'SteamVR runtime not found. Pass -SteamVRPath with its runtime folder.' }
    $bin = [IO.Path]::GetFullPath((Join-Path $runtimeRoot 'bin/win64'))
    $prefix = $bin.TrimEnd([char[]]@([IO.Path]::DirectorySeparatorChar,[IO.Path]::AltDirectorySeparatorChar)) + [IO.Path]::DirectorySeparatorChar
    function Target([string]$name) {
        if ($name -notin @('dxgi.dll','dlssflow3_bridge.dll','nvngx_dlss.dll','dlssflow3.ini','dlssflow3-install.json')) { throw 'Unexpected destination filename.' }
        $path = [IO.Path]::GetFullPath((Join-Path $bin $name))
        if (-not $path.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)) { throw 'Destination escaped SteamVR bin folder.' }
        return $path
    }
    if ($TestFixture) {
        $fixturePrefix = [IO.Path]::GetFullPath((Join-Path $packageRoot 'build/setup-tests')).TrimEnd([char[]]@([IO.Path]::DirectorySeparatorChar,[IO.Path]::AltDirectorySeparatorChar)) + [IO.Path]::DirectorySeparatorChar
        if (-not $runtimeRoot.StartsWith($fixturePrefix,[StringComparison]::OrdinalIgnoreCase) -or
            -not (Test-Path -LiteralPath (Join-Path $runtimeRoot '.dlssflow3-fixture'))) { throw 'Fixture mode is restricted to this package build/setup-tests folder.' }
    }
    function DriverRegistration([string]$verb,[string]$path) {
        if ($TestFixture) { Add-Content -LiteralPath (Join-Path $runtimeRoot 'driver-registration.txt') -Value "$verb $path"; return }
        $tool = Join-Path $bin 'vrpathreg.exe'
        if (-not (Test-Path -LiteralPath $tool)) { throw 'vrpathreg.exe was not found in the SteamVR runtime.' }
        & $tool $verb $path | Out-Null
        $listed = ((& $tool show) -join "`n").Replace('/','\').ToLowerInvariant().Contains($path.Replace('/','\').ToLowerInvariant())
        if ($listed -ne ($verb -eq 'adddriver')) { throw "vrpathreg $verb did not take effect for $path." }
    }
    $running = @((Get-Process -Name vrcompositor,vrserver,vrmonitor,VRChat -ErrorAction SilentlyContinue)).Count -gt 0
    if ($Action -ne 'Status' -and $running -and -not $TestFixture) { throw 'Close SteamVR and VRChat before installation or reversion. No files were changed.' }
    # DLSSFLOW2 (the previous project) owns the same compositor DLL and registers its own jitter driver. DLSSFLOW3 never
    # removes another installation: its own launcher's Revert SteamVR does, with its own hash checks.
    function Dlssflow2Installed {
        foreach ($name in @('dlssflow2-install.json','dlssflow2_bridge.dll','dlssflow2.ini')) { if (Test-Path -LiteralPath (Join-Path $bin $name)) { return $true } }
        if ($TestFixture) { $reg = Join-Path $runtimeRoot 'driver-registration.txt'; if (-not (Test-Path -LiteralPath $reg)) { return $false }; $last = @(Get-Content -LiteralPath $reg | Where-Object { $_ -match 'dlssflow2jitter' }) | Select-Object -Last 1; return [bool]$last -and $last.StartsWith('adddriver') }
        $tool = Join-Path $bin 'vrpathreg.exe'
        if (Test-Path -LiteralPath $tool) { return ((& $tool show) -join "`n").ToLowerInvariant().Contains('dlssflow2jitter') }
        return $false
    }
    $dlssflow2 = Dlssflow2Installed
    $dlssflow2Message = 'DLSSFLOW2 is installed in SteamVR. Close SteamVR, start the DLSSFLOW2 launcher (DLSSFLOW2.exe in its package folder) and click Revert SteamVR, then install DLSSFLOW3.'
    $marker = Target 'dlssflow3-install.json'
    $installed = Test-Path -LiteralPath $marker
    $conflicts = @($names | Where-Object { (Test-Path -LiteralPath (Target $_)) -and -not $installed })
    if ($Action -eq 'Status') {
        $matches = $true
        if ($installed) {
            $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json
            if ($state.packageId -ne $packageId -or $state.bin -ne $bin) { $matches = $false }
            foreach ($entry in $state.files) {
                $path = Target $entry.name
                if (-not (Test-Path -LiteralPath $path) -or (FileDigest $path) -ne $entry.installedHash) { $matches = $false }
            }
        }
        $message = if ($dlssflow2) { $dlssflow2Message } elseif ($installed -and $matches) { 'DLSSVRCHAT is installed and its files match.' } elseif ($installed) { 'DLSSVRCHAT installation is incomplete or modified; click Uninstall / Revert then reinstall.' } elseif ($conflicts.Count) { 'Conflicting SteamVR DLLs exist. Revert the previous installation first.' } else { 'DLSSVRCHAT is not installed. Package checks passed.' }
        $lowered = (Test-Path -LiteralPath (Join-Path $stateFolder 'control.ini')) -and ([IO.File]::ReadAllText((Join-Path $stateFolder 'control.ini')) -match '(?m)^resolutionLowered=1\s*$')
        if ($lowered) { $message += ' SteamVR resolution is lowered by the launcher (restored on Original, VRChat closing, launcher closing or Revert).' }
        $rate = $null; try { $rate = PreferredRefreshRate (SteamVrSettingsFile) } catch {}
        if ($targetRefreshRate) {
            $message += if ($null -ne $rate) { " Headset refresh rate setting: $rate Hz (DLSSVRCHAT is tuned for $targetRefreshRate Hz)." } else { " Headset refresh rate setting: not set or not found (DLSSVRCHAT is tuned for $targetRefreshRate Hz)." }
        } else {
            $message += if ($null -ne $rate) { " Headset refresh rate setting: $rate Hz (kept untouched)." } else { " Headset refresh rate setting: SteamVR default (kept untouched)." }
        }
        Finish $true $message @{bin=$bin;installed=$installed;matches=$matches;running=$running;conflicts=$conflicts;dlssflow2Installed=$dlssflow2;vrchatTouched=$false;steamvrResolutionLowered=$lowered;preferredRefreshRate=$rate;targetRefreshRate=$(if($targetRefreshRate){[int]$targetRefreshRate}else{0})}
        exit 0
    }
    if ($Action -eq 'Install') {
        if (-not $TestFixture) {
            $tmpRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
            if ($packageRoot.StartsWith($tmpRoot, [StringComparison]::OrdinalIgnoreCase)) {
                throw 'Cannot install from a temporary archive folder. Extract the ZIP to a permanent folder first.'
            }
        }
        if ($dlssflow2) { throw $dlssflow2Message }
        if ($installed) { throw 'DLSSVRCHAT is already installed. Revert / Uninstall first before installing a different build.' }
        if ($conflicts.Count) { throw ('Refusing to overwrite existing files in SteamVR bin/win64: ' + ($conflicts -join ', ') + '. Uninstall any existing SteamVR mod (such as ReShade or vrupscale) first.') }
        $settingsFile = $null
        if ($targetRefreshRate) {
            # The refresh-rate change needs a readable settings file; check it before anything changes.
            $settingsFile = SteamVrSettingsFile
            if (-not $settingsFile -or -not (Test-Path -LiteralPath $settingsFile)) { throw 'steamvr.vrsettings was not found. Start SteamVR once, close it, then install. No files were changed.' }
            try { $settings = [IO.File]::ReadAllText($settingsFile) | ConvertFrom-Json } catch { throw 'steamvr.vrsettings is not valid JSON. No files were changed.' }
            if ($null -eq $settings.steamvr) { throw 'steamvr.vrsettings has no "steamvr" section. No files were changed.' }
        }
        # Store backups and the registered jitter driver in permanent stateFolder so moving/deleting the extracted ZIP never breaks SteamVR.
        $backup = Join-Path $stateFolder ('backup/' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
        [IO.Directory]::CreateDirectory($backup) | Out-Null
        $jitterDriver = $null
        if ($jitterDriverSource) {
            $jitterDriver = [IO.Path]::GetFullPath((Join-Path $stateFolder 'driver/dlssflow3jitter'))
            [IO.Directory]::CreateDirectory((Join-Path $jitterDriver 'bin/win64')) | Out-Null
            Copy-Item -LiteralPath (Join-Path $jitterDriverSource 'driver.vrdrivermanifest') -Destination (Join-Path $jitterDriver 'driver.vrdrivermanifest') -Force
            Copy-Item -LiteralPath (Join-Path $jitterDriverSource 'bin/win64/driver_dlssflow3jitter.dll') -Destination (Join-Path $jitterDriver 'bin/win64/driver_dlssflow3jitter.dll') -Force
            if ((FileDigest (Join-Path $jitterDriver 'bin/win64/driver_dlssflow3jitter.dll')) -ne $manifest.jitterDriver.dllSha256) { throw 'Copied driver integrity failed: driver_dlssflow3jitter.dll' }
            if ((FileDigest (Join-Path $jitterDriver 'driver.vrdrivermanifest')) -ne $manifest.jitterDriver.manifestSha256) { throw 'Copied driver integrity failed: driver.vrdrivermanifest' }
        }
        try {
            Copy-Item -LiteralPath (Join-Path $packageRoot 'setup.ps1') -Destination (Join-Path $stateFolder 'setup.ps1') -Force
            if (Test-Path -LiteralPath (Join-Path $packageRoot 'Revert-DLSSVRCHAT.bat')) {
                Copy-Item -LiteralPath (Join-Path $packageRoot 'Revert-DLSSVRCHAT.bat') -Destination (Join-Path $stateFolder 'Revert-DLSSVRCHAT.bat') -Force
            }
        } catch {}
        $bootGuard = Join-Path $stateFolder 'boot-guard.txt'
        if (Test-Path -LiteralPath $bootGuard) { Remove-Item -LiteralPath $bootGuard -Force -ErrorAction SilentlyContinue }
        $entries = @(); $created = @(); $temporary = @(); $registered = $false; $rateWritten = $false; $previousRate = $null
        try {
            foreach ($name in $names) {
                $source = Join-Path $packageRoot ('files/' + $name); $destination = Target $name
                $expected = ($manifest.files | Where-Object { $_.name -eq $name }).sha256
                $temp = [IO.Path]::GetFullPath((Join-Path $bin ('.DLSSFLOW3-' + [guid]::NewGuid().ToString('N') + '-' + $name)))
                if (-not $temp.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)) { throw 'Unexpected staging path.' }
                Copy-Item -LiteralPath $source -Destination $temp; $temporary += $temp
                if ((FileDigest $temp) -ne $expected) { throw "Staged file integrity failed: $name" }
                if (Test-Path -LiteralPath $destination) { throw "Destination appeared during setup: $name" }
                Move-Item -LiteralPath $temp -Destination $destination; $created += $destination
                $entries += @{ name=$name; originalExisted=$false; installedHash=$expected }
            }
            if ($jitterDriver) { DriverRegistration 'adddriver' $jitterDriver; $registered = $true }
            $refreshRateState = $null
            if ($targetRefreshRate) {
                $keys = [ordered]@{}; $keys['preferredRefreshRate'] = $targetRefreshRate
                $previousRate = (EditSteamVrSettings $settingsFile $keys)['preferredRefreshRate']; $rateWritten = $true
                $refreshRateState = @{file=$settingsFile;existed=($null -ne $previousRate);original=$previousRate;installed=$targetRefreshRate}
            }
            $state = @{packageId=$packageId;bin=$bin;backup=$backup;files=$entries;jitterDriverPath=$jitterDriver;steamvrSettingsTouched=($null -ne $targetRefreshRate);refreshRate=$refreshRateState;vrchatTouched=$false;time=(Get-Date).ToString('o')}
            $stateJson = $state | ConvertTo-Json -Depth 10
            [IO.File]::WriteAllText((Join-Path $backup 'installation.json'), $stateJson, (New-Object Text.UTF8Encoding($false)))
            [IO.File]::WriteAllText($marker, $stateJson, (New-Object Text.UTF8Encoding($false)))
        } catch {
            if ($rateWritten) { $undo = [ordered]@{}; $undo['preferredRefreshRate'] = $previousRate; try { $null = EditSteamVrSettings $settingsFile $undo } catch {} }
            if ($registered) { DriverRegistration 'removedriver' $jitterDriver }
            foreach ($path in $created) {
                $name = Split-Path $path -Leaf; $expected = ($manifest.files | Where-Object {$_.name -eq $name}).sha256
                if ((Test-Path -LiteralPath $path) -and (FileDigest $path) -eq $expected) { Remove-Item -LiteralPath $path }
            }
            throw
        } finally {
            foreach ($path in $temporary) { if ((Test-Path -LiteralPath $path) -and $path.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase)) { Remove-Item -LiteralPath $path } }
        }
        if ($targetRefreshRate) {
            $was = if ($null -eq $previousRate) { 'the SteamVR default' } else { "$previousRate Hz" }
            Finish $true ("Installed into SteamVR. The headset's refresh rate is set to $targetRefreshRate Hz (was $was; Revert puts it back). Start SteamVR, wear a DLSSVRCHAT-ready avatar with OSC enabled, and choose DLSS in the launcher or SteamVR Dashboard.") @{bin=$bin;backup=$backup;vrchatTouched=$false;steamvrSettingsTouched=$true;refreshRate=$refreshRateState}
        } else {
            Finish $true ("Installed into SteamVR. Headset refresh rate was kept untouched. Start SteamVR, wear a DLSSVRCHAT-ready avatar with OSC enabled, and choose DLSS in the launcher or SteamVR Dashboard.") @{bin=$bin;backup=$backup;vrchatTouched=$false;steamvrSettingsTouched=$false;refreshRate=$null}
        }
        exit 0
    }
    $resolutionResult = RestoreResolution
    if (-not $installed) { Finish $true ('No DLSSVRCHAT installation marker exists. ' + $resolutionResult.message) @{bin=$bin;resolution=$resolutionResult}; exit 0 }
    $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json
    if ($state.packageId -ne $packageId -or $state.bin -ne $bin) { throw 'Installation marker does not belong to this SteamVR location.' }
    if (@($state.files).Count -ne $names.Count) { throw 'Incomplete installation manifest; no files changed.' }
    # A file changed after installation (dlssflow3-5/-6 launchers wrote logLevel into dlssflow3.ini) must never strand the
    # user in a modified SteamVR: Revert moves it into the package backup folder (nothing is deleted) and carries on.
    $modified = @()
    foreach ($entry in $state.files) {
        if ($entry.originalExisted) { throw 'Unexpected original-file backup state; manual review required.' }
        $path = Target $entry.name
        if ((Test-Path -LiteralPath $path) -and (FileDigest $path) -ne $entry.installedHash) { $modified += $entry.name }
    }
    $keptFolder = $null
    if ($modified.Count) {
        $keptRoot = Join-Path $stateFolder 'backup'
        if ($state.backup) {
            $candParent = Split-Path ([string]$state.backup) -Parent
            if ($candParent -and (Test-Path -LiteralPath (Split-Path $candParent -Qualifier))) { $keptRoot = [string]$state.backup }
        }
        $keptFolder = Join-Path $keptRoot ('modified-at-revert-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
        [IO.Directory]::CreateDirectory($keptFolder) | Out-Null
    }
    $rateMessage = RestoreRefreshRate $state.refreshRate
    if ($state.jitterDriverPath) { DriverRegistration 'removedriver' $state.jitterDriverPath }
    foreach ($entry in $state.files) {
        $path = Target $entry.name
        if (-not (Test-Path -LiteralPath $path)) { continue }
        if ($entry.name -in $modified) { Move-Item -LiteralPath $path -Destination (Join-Path $keptFolder $entry.name) } else { Remove-Item -LiteralPath $path }
    }
    Remove-Item -LiteralPath $marker
    $bootGuard = Join-Path $stateFolder 'boot-guard.txt'
    if (Test-Path -LiteralPath $bootGuard) { Remove-Item -LiteralPath $bootGuard -Force -ErrorAction SilentlyContinue }
    $permDriver = Join-Path $stateFolder 'driver'
    if (Test-Path -LiteralPath $permDriver) { Remove-Item -LiteralPath $permDriver -Recurse -Force -ErrorAction SilentlyContinue }
    $keptMessage = if ($modified.Count) { ' Changed after installation, moved (not deleted) to ' + $keptFolder + ': ' + ($modified -join ', ') + '.' } else { '' }
    Finish $true ('DLSSVRCHAT removed. ' + $resolutionResult.message + $rateMessage + $keptMessage + ' VRChat settings were not changed.') @{bin=$bin;vrchatTouched=$false;resolution=$resolutionResult;refreshRate=$rateMessage.Trim();modifiedMoved=$modified;modifiedFolder=$keptFolder}
} catch { Finish $false $_.Exception.Message $null }
