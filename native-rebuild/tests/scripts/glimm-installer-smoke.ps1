[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$StageDirectory,
    [Parameter(Mandatory=$true)][string]$SetupDirectory
)
$ErrorActionPreference = 'Stop'
# This fixture installs and uninstalls the real artifact. Only run on an empty
# ephemeral Windows CI user profile; never use the user's desktop account.
if ($env:GITHUB_ACTIONS -ne 'true' -or !$env:RUNNER_TEMP) {
    throw 'Installer smoke test requires an ephemeral GitHub Actions runner.'
}
$productKey = 'HKCU:\Software\GlazeNook'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$oldNotifyKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Notifications\Settings\Starfie1d.GlazeNook'
$newIdentityKey = 'HKCU:\Software\Classes\AppUserModelId\Starfie1d.Glimm'
if ((Test-Path $oldNotifyKey) -or (Test-Path $newIdentityKey)) { throw 'Existing notification identity: refusing fixture.' }
if (Test-Path $productKey) { throw 'Existing Glimm profile: refusing fixture.' }
if ((Get-ItemProperty -LiteralPath $runKey -Name GlazeNook -ErrorAction SilentlyContinue).GlazeNook) {
    throw 'Existing Glimm startup entry: refusing fixture.'
}
$root = Join-Path $env:RUNNER_TEMP "glimm-install-$([guid]::NewGuid())"
$program = Join-Path $root 'Program'
$profile = Join-Path $root 'Profile'
New-Item -ItemType Directory -Path $profile -Force | Out-Null
New-Item -Path $productKey -Force | Out-Null
New-ItemProperty -Path $productKey -Name DataDirectory -Value $profile -PropertyType String | Out-Null
$sentinel = Join-Path $profile 'user-owned.json'
Set-Content -LiteralPath $sentinel -Value '{"fixture":"preserve me"}' -Encoding UTF8
$originalHash = (Get-FileHash -LiteralPath $sentinel).Hash
$setups = @(Get-ChildItem $SetupDirectory -Filter '*.exe')
if ($setups.Count -ne 1) { throw 'Expected one setup executable.' }
$setup = $setups[0].FullName
function Invoke-Setup([int]$ExpectedExit = 0, [string]$LogName = 'install.log', [string]$Directory = $program) {
    $log = Join-Path $root $LogName
    $args = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR="' + $Directory + '" /LOG="' + $log + '"'
    $p = Start-Process -FilePath $setup -ArgumentList $args -PassThru -Wait
    if ($p.ExitCode -ne $ExpectedExit) {
        Get-Content -LiteralPath $log -Tail 40 -ErrorAction SilentlyContinue | Write-Output
        throw "Setup exited $($p.ExitCode)."
    }
}
function Assert-Payload {
    foreach ($asset in Get-ChildItem -LiteralPath $StageDirectory -File -Recurse) {
        $relative = $asset.FullName.Substring($StageDirectory.TrimEnd('\').Length + 1)
        $installed = Join-Path $program $relative
        if (!(Test-Path -LiteralPath $installed -PathType Leaf) -or
            (Get-FileHash -LiteralPath $installed).Hash -ne (Get-FileHash -LiteralPath $asset.FullName).Hash) {
            throw "Installed asset differs: $relative"
        }
    }
}
$hookProcesses = [Collections.Generic.List[Diagnostics.Process]]::new()
$trayProcesses = [Collections.Generic.List[Diagnostics.Process]]::new()
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class TrayProbe {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, string title);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);
}
"@
function Start-TrayFixture {
    $p = Start-Process -FilePath (Join-Path $program 'Glimm.exe') -ArgumentList '--tray-only' -WorkingDirectory $program -PassThru
    $trayProcesses.Add($p)
    for ($i = 0; $i -lt 200; $i++) {
        if ($p.HasExited) { throw "Glimm tray exited before setup: $($p.ExitCode)" }
        $window = [TrayProbe]::FindWindow('GlazeNookApplicationTray', 'Glimm background')
        [uint32]$owner = 0
        if ($window -ne [IntPtr]::Zero) {
            $null = [TrayProbe]::GetWindowThreadProcessId($window, [ref]$owner)
            if ($owner -eq $p.Id) { return $p }
        }
        Start-Sleep -Milliseconds 100
    }
    throw 'Real previous Glimm tray did not become ready.'
}
function Assert-TrayExited($p, [string]$LogName) {
    if (!$p.WaitForExit(5000) -or $p.ExitCode -ne 0) {
        throw 'Setup did not gracefully exit the previously running Glimm.'
    }
    if (!(Select-String -LiteralPath (Join-Path $root $LogName) -SimpleMatch 'Glimm graceful shutdown result: 0')) {
        throw 'The setup did not successfully run its owned shutdown helper.'
    }
}
try {
    $unrelated = Join-Path $root 'Unrelated'
    New-Item -ItemType Directory -Path $unrelated | Out-Null
    $unrelatedFile = Join-Path $unrelated 'LICENSE'
    Set-Content -LiteralPath $unrelatedFile -Value 'not owned by Glimm'
    $unrelatedHash = (Get-FileHash -LiteralPath $unrelatedFile).Hash
    Invoke-Setup -ExpectedExit 7 -LogName 'unrelated-folder.log' -Directory $unrelated
    if ((Get-FileHash -LiteralPath $unrelatedFile).Hash -ne $unrelatedHash -or
        (Test-Path (Join-Path $unrelated 'Glimm.exe'))) { throw 'Setup modified an unrelated nonempty directory.' }
    $junction = Join-Path $root 'Junction'
    New-Item -ItemType Junction -Path $junction -Target $unrelated | Out-Null
    Invoke-Setup -ExpectedExit 7 -LogName 'junction-folder.log' -Directory $junction
    if ((Get-FileHash -LiteralPath $unrelatedFile).Hash -ne $unrelatedHash) { throw 'Setup followed a reparse root.' }
    New-ItemProperty -Path $productKey -Name DataDirectory -Value 17 -PropertyType DWord -Force | Out-Null
    Invoke-Setup -ExpectedExit 7 -LogName 'malformed-profile.log'
    if ((Get-ItemProperty -LiteralPath $productKey).DataDirectory -ne 17 -or (Test-Path (Join-Path $program 'Glimm.exe'))) {
        throw 'Setup treated a malformed existing data registration as absent.'
    }
    New-ItemProperty -Path $productKey -Name DataDirectory -Value $profile -PropertyType String -Force | Out-Null
    New-Item -Path $oldNotifyKey -Force | Out-Null
    New-ItemProperty -Path $oldNotifyKey -Name PeriodicNotificationCount -Value 2 -PropertyType DWord | Out-Null
    Invoke-Setup
    if ((Test-Path $oldNotifyKey) -or (Get-ItemProperty -LiteralPath $newIdentityKey).DisplayName -ne 'Glimm') {
        throw 'Legacy notification bookkeeping was not replaced with Glimm identity.'
    }
    Assert-Payload
    if ((Get-ItemProperty -LiteralPath $productKey).DataDirectory -ne $profile) {
        throw 'Existing profile path was not preserved.'
    }
    if (Get-ItemProperty -LiteralPath $runKey -Name GlazeNook -ErrorAction SilentlyContinue) {
        throw 'Installer enabled startup without consent.'
    }
    $exe = Join-Path $program 'Glimm.exe'
    $marker = Join-Path $program 'user-owned.txt'
    Set-Content -LiteralPath $marker -Value 'must survive upgrade and uninstall'
    New-ItemProperty -Path $runKey -Name GlazeNook -Value ('"' + $exe + '" --tray-only') -PropertyType String -Force | Out-Null
    # A real installed root is owned, but its payload subtrees must not redirect
    # setup into an unrelated directory.
    $ui = Join-Path $program 'ui'
    $heldUi = Join-Path $root 'held-ui'
    $outsideUi = Join-Path $root 'outside-ui'
    New-Item -ItemType Directory -Path $outsideUi | Out-Null
    $outsideSentinel = Join-Path $outsideUi 'index.html'
    Set-Content -LiteralPath $outsideSentinel -Value 'unrelated UI sentinel'
    $outsideHash = (Get-FileHash -LiteralPath $outsideSentinel).Hash
    Move-Item -LiteralPath $ui -Destination $heldUi
    try {
        New-Item -ItemType Junction -Path $ui -Target $outsideUi | Out-Null
        Invoke-Setup -ExpectedExit 7 -LogName 'nested-ui-junction.log'
        if ((Get-FileHash -LiteralPath $outsideSentinel).Hash -ne $outsideHash) { throw 'Setup followed a nested UI junction.' }
        $unsafePreparation = Start-Process -FilePath $exe -ArgumentList '--prepare-uninstall' -PassThru -Wait
        if ($unsafePreparation.ExitCode -ne 6 -or !(Get-ItemProperty -LiteralPath $runKey -Name GlazeNook)) {
            throw 'Uninstall preparation accepted a linked payload or removed startup.'
        }
        $unsafeUninstaller = (Get-ChildItem -LiteralPath $program -Filter 'unins*.exe' | Select-Object -First 1).FullName
        $unsafeRemoval = Start-Process -FilePath $unsafeUninstaller -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -PassThru -Wait
        if ($unsafeRemoval.ExitCode -eq 0 -or !(Test-Path -LiteralPath $exe) -or
            !(Get-ItemProperty -LiteralPath $runKey -Name GlazeNook) -or
            (Get-FileHash -LiteralPath $outsideSentinel).Hash -ne $outsideHash) { throw 'Uninstall followed a linked payload.' }
    } finally {
        if (Test-Path -LiteralPath $ui) { [IO.Directory]::Delete($ui) }
        Move-Item -LiteralPath $heldUi -Destination $ui
    }
    Assert-Payload

    New-Item -Path $oldNotifyKey -Force | Out-Null
    New-ItemProperty -Path $oldNotifyKey -Name Enabled -Value 0 -PropertyType DWord | Out-Null
    # Windows may keep real hook images mapped in applications after Glimm
    # exits. Load both architectures in disposable processes on the runner,
    # not by installing a global hook. PE overlay bytes distinguish old files.
    $loader = Join-Path $root 'MapHook.ps1'
    @'
param([string]$Hook, [string]$Ready, [string]$Release)
$ErrorActionPreference = 'Stop'
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class HookLoader {
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    public static extern IntPtr LoadLibraryEx(string path, IntPtr reserved, uint flags);
    [DllImport("kernel32.dll", SetLastError=true)]
    public static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("kernel32.dll", SetLastError=true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool FreeLibrary(IntPtr module);
}
"@
$module = [HookLoader]::LoadLibraryEx($Hook, [IntPtr]::Zero, 0x900)
if ($module -eq [IntPtr]::Zero) { throw "Could not map hook: $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
try {
    if ([HookLoader]::GetProcAddress($module, 'LumeMinimizeCbt') -eq [IntPtr]::Zero) {
        throw 'Mapped hook is missing its CBT export.'
    }
    Set-Content -LiteralPath $Ready -Value 'loaded' -Encoding ascii
    for ($n = 0; $n -lt 300 -and !(Test-Path -LiteralPath $Release); $n++) { Start-Sleep -Milliseconds 100 }
    if (!(Test-Path -LiteralPath $Release)) { throw 'Hook fixture was not released.' }
} finally {
    [HookLoader]::FreeLibrary($module) | Out-Null
}
'@ | Set-Content -LiteralPath $loader -Encoding ascii
    function Start-HookFixture([int]$Arch, [string]$Phase) {
        $path = Join-Path $program "LumeMinimizeHook${Arch}.dll"
        $ready = Join-Path $root "ready-$Phase-$Arch"
        $release = Join-Path $root 'release-hooks'
        $system = if ($Arch -eq 32) { 'SysWOW64' } else { 'System32' }
        $shell = Join-Path $env:SystemRoot "$system\WindowsPowerShell\v1.0\powershell.exe"
        $args = '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "{0}" -Hook "{1}" -Ready "{2}" -Release "{3}"' -f $loader,$path,$ready,$release
        $p = Start-Process -FilePath $shell -ArgumentList $args -PassThru
        $hookProcesses.Add($p)
        for ($i = 0; $i -lt 150 -and !(Test-Path -LiteralPath $ready); $i++) {
            if ($p.HasExited) { throw "Hook fixture exited: $($p.ExitCode)" }
            Start-Sleep -Milliseconds 100
        }
        if (!(Test-Path -LiteralPath $ready)) { throw "Hook did not load: $path" }
        return $p
    }
    $oldHookHash = @{}
    foreach ($arch in 32,64) {
        $path = Join-Path $program "LumeMinimizeHook${arch}.dll"
        $file = [IO.File]::Open($path, [IO.FileMode]::Append)
        try { $file.WriteByte(123) } finally { $file.Dispose() }
        $oldHookHash[$arch] = (Get-FileHash -LiteralPath $path).Hash
    }

    $foreignMutex = [Threading.Mutex]::new($false, 'Local\GlazeNook.Shell.v1')
    try { Invoke-Setup -ExpectedExit 7 -LogName 'foreign-mutex.log' } finally { $foreignMutex.Dispose() }
    foreach ($arch in 32,64) {
        $path = Join-Path $program "LumeMinimizeHook${arch}.dll"
        if ((Get-FileHash -LiteralPath $path).Hash -ne $oldHookHash[$arch]) {
            throw 'Another running Glimm singleton did not block preflight.'
        }
    }
    # A non-delete-sharing handle on the second DLL must block before
    # [Files] or registry writes, and restore the first successfully moved DLL.
    $oldTray = Start-TrayFixture
    $lockedHook = Join-Path $program 'LumeMinimizeHook64.dll'
    $hardLock = [IO.File]::Open($lockedHook, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try { Invoke-Setup -ExpectedExit 7 -LogName 'hard-lock.log' } finally { $hardLock.Dispose() }
    Assert-TrayExited $oldTray 'hard-lock.log'
    if (!(Select-String -LiteralPath (Join-Path $root 'hard-lock.log') -SimpleMatch 'Moved previous Glimm animation DLL:')) {
        throw 'Hard-lock fixture did not exercise the partial preflight rollback.'
    }
    foreach ($arch in 32,64) {
        $path = Join-Path $program "LumeMinimizeHook${arch}.dll"
        if ((Get-FileHash -LiteralPath $path).Hash -ne $oldHookHash[$arch]) {
            throw "Failed preflight changed the old $arch-bit DLL."
        }
    }
    if (@(Get-ChildItem -LiteralPath $program -Filter '*.glimm-upgrade-*.old').Count -ne 0) {
        throw 'Failed preflight left a displaced DLL.'
    }

    # Existing mapped images remain usable at the renamed paths, and a fresh
    # process can load the newly installed image at the canonical path.
    $oldLoaders = @(Start-HookFixture 32 'old'; Start-HookFixture 64 'old')
    $oldTray = Start-TrayFixture
    Invoke-Setup -LogName 'running-upgrade.log'
    Assert-TrayExited $oldTray 'running-upgrade.log'
    Write-Output 'PASS: setup gracefully exited a previously running real Glimm tray before copying files.'
    Assert-Payload
    foreach ($arch in 32,64) {
        $prior = Get-ChildItem -LiteralPath $program -Filter "LumeMinimizeHook${arch}.dll.glimm-upgrade-*.old"
        if (@($prior).Count -ne 1 -or (Get-FileHash -LiteralPath $prior.FullName).Hash -ne $oldHookHash[$arch]) {
            throw "Displaced $arch-bit image does not match the live old version."
        }
        $null = Start-HookFixture $arch 'new'
    }
    if ($oldLoaders | Where-Object HasExited) { throw 'Setup closed a process using an old image.' }
    Set-Content -LiteralPath (Join-Path $root 'release-hooks') -Value 'exit' -Encoding ascii
    foreach ($p in $hookProcesses) {
        if (!$p.WaitForExit(10000) -or $p.ExitCode -ne 0) { throw 'Hook loader did not exit cleanly.' }
    }
    Invoke-Setup
    if (@(Get-ChildItem -LiteralPath $program -Filter '*.glimm-upgrade-*.old').Count -ne 0) {
        throw 'Released old images were not removed on the subsequent upgrade.'
    }
    Write-Output 'PASS: mapped x86/x64 DLL upgrade, fresh loads, hard-lock preflight rollback, and old-image cleanup.'
    if ((Get-ItemProperty -LiteralPath $oldNotifyKey).Enabled -ne 0) { throw 'Personal notification setting removed.' }
    Assert-Payload
    if (!(Test-Path -LiteralPath $marker) -or (Get-FileHash -LiteralPath $sentinel).Hash -ne $originalHash) {
        throw 'Upgrade altered user files.'
    }
    if ((Get-ItemProperty -LiteralPath $runKey -Name GlazeNook).GlazeNook -ne ('"' + $exe + '" --tray-only')) {
        throw 'Upgrade altered an existing startup choice.'
    }
    $uninstallers = @(Get-ChildItem -LiteralPath $program -Filter 'unins*.exe')
    if ($uninstallers.Count -ne 1) { throw 'Setup did not maintain one uninstall registration.' }
    $uninstall = $uninstallers[0].FullName
    $oldTray = Start-TrayFixture
    $blockedUninstall = Start-Process -FilePath $uninstall -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -PassThru -Wait
    if ($blockedUninstall.ExitCode -eq 0 -or $oldTray.HasExited -or !(Test-Path -LiteralPath $exe) -or
        (Get-ItemProperty -LiteralPath $productKey).InstalledDirectory -ne $program -or
        (Get-ItemProperty -LiteralPath $runKey -Name GlazeNook).GlazeNook -ne ('"' + $exe + '" --tray-only')) {
        throw 'Running Glimm was not protected against uninstall.'
    }
    # The installer closes this actual tray gracefully. It is still running
    # after the denied uninstall, and its files/registration remain intact.
    Invoke-Setup -LogName 'after-uninstall-guard.log'
    Assert-TrayExited $oldTray 'after-uninstall-guard.log'
    Write-Output 'PASS: running tray blocks uninstall without changing files or registry.'
    # An unresolved native recovery journal must block uninstall, without
    # starting Explorer or altering the journal. Then remove this fixture
    # record to permit the ordinary uninstall path.
    New-ItemProperty -Path $productKey -Name DataDirectory -Value 17 -PropertyType DWord -Force | Out-Null
    $invalidRoot = Start-Process -FilePath $exe -ArgumentList '--prepare-uninstall' -PassThru -Wait
    if ($invalidRoot.ExitCode -ne 4 -or !(Get-ItemProperty -LiteralPath $runKey -Name GlazeNook)) {
        throw 'Uninstall preparation did not fail closed for malformed data registration.'
    }
    New-ItemProperty -Path $productKey -Name DataDirectory -Value $profile -PropertyType String -Force | Out-Null
    $journal = Join-Path $profile 'taskbar-state.json'
    Set-Content -LiteralPath $journal -Value '{"version":2,"enabled":true,"transparentTaskbar":false,"autoHideTaskbar":true,"hideBehavior":"fully-hidden","hiddenTaskbars":[],"ownsAutoHide":true,"originalAutoHide":false,"ownsCore":false,"appearances":[]}' -Encoding ascii
    $blocked = Start-Process -FilePath $exe -ArgumentList '--prepare-uninstall' -PassThru -Wait
    if ($blocked.ExitCode -ne 4 -or !(Test-Path -LiteralPath $exe) -or !(Get-ItemProperty -LiteralPath $runKey -Name GlazeNook)) {
        throw 'Pending shell recovery did not block uninstall preparation.'
    }
    Remove-Item -LiteralPath $journal
    $p = Start-Process -FilePath $uninstall -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -PassThru -Wait
    if ($p.ExitCode -ne 0 -or (Test-Path -LiteralPath $exe)) { throw "Uninstall failed: $($p.ExitCode)" }
    if (Get-ItemProperty -LiteralPath $runKey -Name GlazeNook -ErrorAction SilentlyContinue) {
        throw 'Owned startup entry survived uninstall.'
    }
    if (!(Test-Path -LiteralPath $marker) -or (Get-FileHash -LiteralPath $sentinel).Hash -ne $originalHash) {
        throw 'Uninstall removed/altered personal data.'
    }
    if ((Get-ItemProperty -LiteralPath $productKey).DataDirectory -ne $profile) {
        throw 'Uninstall lost the registered profile path.'
    }
    Write-Output 'PASS: actual setup, complete payload, upgrade, recovery guard, native startup cleanup and data preservation.'
} finally {
    foreach ($fixture in @($trayProcesses) + @($hookProcesses)) {
        if (!$fixture.HasExited) {
            $fixture.Kill() # Only disposable processes started by this fixture.
            $fixture.WaitForExit()
        }
        $fixture.Dispose()
    }
    Remove-Item -LiteralPath $oldNotifyKey,$newIdentityKey -Force -Recurse -ErrorAction SilentlyContinue
    Remove-ItemProperty -LiteralPath $runKey -Name GlazeNook -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $productKey -Force -Recurse -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $root -Force -Recurse -ErrorAction SilentlyContinue
}
