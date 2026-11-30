param(
    [ValidateSet('Enable','Restore')] [string]$Mode = 'Enable',
    [switch]$Interactive
)
$ErrorActionPreference = 'Stop'
$stateKey = 'HKLM:\SOFTWARE\connectyourpro\HidHide'
$app = Join-Path $PSScriptRoot 'connectyourpro.exe'
$cliRoot = Join-Path $env:ProgramFiles 'Nefarius Software Solutions\HidHide'
$cli = @("$cliRoot\x64\HidHideCLI.exe", "$cliRoot\HidHideCLI.exe") |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1

function Invoke-HidHide ([string[]]$Arguments) {
    $result = & $cli @Arguments
    if ($LASTEXITCODE) { throw "HidHideCLI exited with code $LASTEXITCODE." }
    $result
}
function Get-Lists {
    $lines = @(Invoke-HidHide @('--inv-state','--cloak-state','--dev-list','--app-list'))
    if ($lines -notcontains '--inv-off' -and $lines -notcontains '--inv-on') { throw 'Cannot read HidHide. Restart Windows and try again.' }
    [pscustomobject]@{
        Inverse = $lines -contains '--inv-on'
        Active = $lines -contains '--cloak-on'
        Devices = @($lines | ForEach-Object { if ($_ -match '^--dev-hide "(.*)"$') { $Matches[1] } })
        Apps = @($lines | ForEach-Object { if ($_ -match '^--app-reg "(.*)"$') { $Matches[1] } })
    }
}
function Configure {
    $owned = Get-ItemProperty -LiteralPath $stateKey -ErrorAction SilentlyContinue
    if ($Mode -eq 'Restore' -and !$owned) { return 'No connectyourpro rules to restore.' }
    if (!$cli) { throw 'Install HidHide using the Game compatibility option in setup.' }
    $before = Get-Lists
    if ($before.Inverse) { throw 'HidHide uses an inverted application list. Review your custom profile in HidHide Configuration Client.' }
    $commands = @()
    if ($Mode -eq 'Restore') {
        foreach ($id in $owned.Devices) { if ($before.Devices -contains $id) { $commands += '--dev-unhide',$id } }
        if ($owned.AddedApp -and $before.Apps -contains $app) { $commands += '--app-unreg',$app }
        if ($owned.EnabledCloak -and !@($before.Devices | Where-Object { $_ -notin $owned.Devices }).Count) { $commands += '--cloak-off' }
        if ($commands.Count) { Invoke-HidHide $commands | Out-Null }
        $after = Get-Lists
        if (@($owned.Devices | Where-Object { $_ -in $after.Devices }).Count -or ($owned.AddedApp -and $app -in $after.Apps)) {
            throw 'HidHide did not remove the connectyourpro rules.'
        }
        Remove-Item -LiteralPath $stateKey
        return 'Rules restored. Reconnect the controller and reopen your game.'
    }
    if (!(Test-Path -LiteralPath $app -PathType Leaf)) { throw 'The installed connectyourpro executable is missing.' }
    $inventory = (Invoke-HidHide @('--dev-gaming')) -join [Environment]::NewLine | ConvertFrom-Json
    $ids = @(foreach ($group in $inventory) {
        foreach ($d in $group.devices) {
            if ($d.present -and $d.gamingDevice -and
                $d.deviceInstancePath -match '^HID\\(?:VID_057E&PID_(?:2009|2069)(?:&|\\)|[^\\]*_VID&0002057E_PID&(?:2009|2069)(?:&|\\))') {
                $d.deviceInstancePath
            }
        }
    })
    if (!$ids.Count) { return 'Connect a Nintendo Pro Controller and run Configure game compatibility from the Start menu.' }
    if (!$before.Active -and @($before.Devices | Where-Object { $_ -notin $ids -and $_ -notin $owned.Devices }).Count) {
        throw 'Another HidHide profile is currently disabled. Review it in HidHide before enabling device hiding.'
    }
    $new = @($ids | Where-Object { $_ -notin $before.Devices })
    if ($app -notin $before.Apps) { $commands += '--app-reg',$app }
    foreach ($id in $new) { $commands += '--dev-hide',$id }
    if (!$before.Active) { $commands += '--cloak-on' }
    # Journal ownership before the CLI writes its lists. A retry or uninstall
    # can then recover even if only part of the driver update succeeded.
    if (!(Test-Path -LiteralPath $stateKey)) { New-Item -Path $stateKey -Force | Out-Null }
    $mine = @(@($owned.Devices) + $new | Where-Object { $_ } | Select-Object -Unique)
    New-ItemProperty $stateKey Devices -Value ([string[]]$mine) -PropertyType MultiString -Force | Out-Null
    New-ItemProperty $stateKey AddedApp -Value ([int]($owned.AddedApp -or $app -notin $before.Apps)) -PropertyType DWord -Force | Out-Null
    New-ItemProperty $stateKey EnabledCloak -Value ([int]($owned.EnabledCloak -or !$before.Active)) -PropertyType DWord -Force | Out-Null
    if ($commands.Count) { Invoke-HidHide $commands | Out-Null }
    $after = Get-Lists
    if (!$after.Active -or $app -notin $after.Apps -or @($ids | Where-Object { $_ -notin $after.Devices }).Count) {
        throw 'HidHide did not apply the requested configuration. Restart Windows and run Configure game compatibility again.'
    }
    return 'Game compatibility enabled. Reconnect the controller, connect in the app, then reopen your game.'
}

try {
    if ($Interactive) {
        $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
        if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
            $p = Start-Process (Join-Path $PSHOME 'powershell.exe') -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Mode $Mode -Interactive" -Verb RunAs -WindowStyle Hidden -Wait -PassThru
            exit $p.ExitCode
        }
    }
    $message = Configure
    $code = 0
} catch {
    $message = $_.Exception.Message
    $code = 1
}
if ($Interactive) {
    Add-Type -AssemblyName System.Windows.Forms
    [void][Windows.Forms.MessageBox]::Show($message,'connectyourpro')
} else { Write-Output $message }
exit $code
