# collect.ps1: one text file about this PC's Bluetooth and Wii Remotes, for a Wii Remote bring-up or a player's bug
# report. Reads only: nothing on Windows is changed, nothing is sent anywhere. The file names the PC's devices (and the
# Wi-Fi network's name is left out), so look at it before passing it on.
#
#   powershell -ExecutionPolicy Bypass -File tools\wiiprobe\collect.ps1 [-Out collect.txt]
param([string]$Out = ("collect_" + (Get-Date -Format "yyyyMMdd_HHmmss") + ".txt"))

$lines = New-Object System.Collections.Generic.List[string]
function Say([string]$s) { $lines.Add($s) }
function Section([string]$s) { Say ""; Say "== $s" }

Say ("collect.ps1 at " + (Get-Date -Format "yyyy-MM-dd HH:mm:ss zzz"))

Section "Windows"
try {
    $cv = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    $eleven = if ([int]$cv.CurrentBuild -ge 22000) { " (Windows 11: the registry's name still says 10)" } else { "" }
    Say ("{0} {1}, build {2}.{3}{4}" -f $cv.ProductName, $cv.DisplayVersion, $cv.CurrentBuild, $cv.UBR, $eleven)
} catch { Say "(not readable: $_)" }

function Props([string]$id) {
    $want = 'DEVPKEY_Device_DriverVersion', 'DEVPKEY_Device_DriverDate', 'DEVPKEY_Device_DriverProvider', 'DEVPKEY_Device_HardwareIds'
    foreach ($k in $want) {
        try {
            $p = Get-PnpDeviceProperty -InstanceId $id -KeyName $k -ErrorAction Stop
            $v = $p.Data
            if ($v -is [array]) { $v = $v -join '; ' }
            Say ("    {0}: {1}" -f ($k -replace 'DEVPKEY_Device_', ''), $v)
        } catch { }
    }
}

Section "Bluetooth (adapter and paired devices)"
try {
    $bt = Get-PnpDevice -Class Bluetooth -ErrorAction Stop | Sort-Object FriendlyName
    foreach ($d in $bt) {
        Say ("- {0} [{1}] {2}" -f $d.FriendlyName, $d.Status, $d.InstanceId)
        # The adapter itself (a USB or PCI device, not a paired one): its driver, the first suspect for odd behaviour.
        if ($d.InstanceId -match '^(USB|PCI)\\') { Props $d.InstanceId }
    }
} catch { Say "(none listed: $_)" }

Section "HID devices with Nintendo's vendor id (057E)"
try {
    $hid = Get-PnpDevice -ErrorAction Stop | Where-Object { $_.InstanceId -match '057E' } | Sort-Object InstanceId
    if (-not $hid) { Say "(none)" }
    foreach ($d in $hid) {
        Say ("- {0} [{1}] class {2}: {3}" -f $d.FriendlyName, $d.Status, $d.Class, $d.InstanceId)
        Props $d.InstanceId
    }
} catch { Say "(not readable: $_)" }

Section "Other game controllers and HID input devices that are present"
try {
    Get-PnpDevice -PresentOnly -Class HIDClass, XnaComposite, XboxComposite -ErrorAction SilentlyContinue |
        Where-Object { $_.FriendlyName -match 'game|controller|xbox|gamepad|joystick|wireless|bluetooth' } |
        Sort-Object FriendlyName | ForEach-Object { Say ("- {0} [{1}] {2}" -f $_.FriendlyName, $_.Status, $_.InstanceId) }
} catch { Say "(not readable: $_)" }

Section "Wi-Fi (shares the radio with Bluetooth on many adapters: 2.4 GHz is the first suspect for gaps)"
try {
    $w = netsh wlan show interfaces 2>$null
    $keep = $w | Where-Object { $_ -match '^\s*(Name|Description|State|Radio type|Band|Channel|Receive rate|Transmit rate|Signal)\s*:' }
    if ($keep) { $keep | ForEach-Object { Say ("  " + $_.Trim()) } } else { Say "(no Wi-Fi interface, or not connected)" }
} catch { Say "(not readable: $_)" }

Section "Programs that can take a Wii Remote"
foreach ($n in 'steam', 'steamwebhelper', 'Dolphin', 'DS4Windows', 'BetterJoy', 'x360ce') {
    $p = Get-Process -Name $n -ErrorAction SilentlyContinue
    Say ("- {0}: {1}" -f $n, $(if ($p) { "RUNNING" } else { "not running" }))
}

$lines | Set-Content -Path $Out -Encoding UTF8
Write-Output ("wrote " + (Resolve-Path $Out))
