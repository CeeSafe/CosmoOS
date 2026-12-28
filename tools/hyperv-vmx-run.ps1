# hyperv-vmx-run.ps1 - Boot a CosmoOS x86-64 disk in a Hyper-V VM with nested VT-x and keep its COM1 log
# (roadmap 1.2 C1: the VMX backend executed on an Intel host; docs/kernel-services/virtualization/testing.md, "VMX on an Intel host").
#
# Run on a Windows host with Hyper-V, as an administrator (usually through tools/hyperv-vmx-run.sh from WSL):
#
#   powershell -ExecutionPolicy Bypass -File hyperv-vmx-run.ps1 -Vhdx C:\cosmoos-hyperv\cosmoos.vhdx `
#       -Log C:\cosmoos-hyperv\serial.log [-Name CosmoOS-VMX] [-Cpus 2] [-MemoryGB 2] [-TimeoutSec 400] `
#       [-Disks C:\a.vhdx,C:\b.vhdx] [-Dvd C:\x.iso] [-Switch 'Default Switch' [-MacSpoofing]]
#
# The VM is a Generation 2 machine with Secure Boot off (the loader is not signed), static memory, no network
# adapter unless -Switch names a virtual switch for one (netvsc, DRV-22), nested virtualisation exposed (Set-VMProcessor -ExposeVirtualizationExtensions) and COM1 on a named
# pipe; it is created when missing and otherwise reused, its processor count set each run. The firmware's console
# goes to COM1 too (Set-VMFirmware -ConsoleMode COM1), so the log starts at the loader. The run ends at the
# self-tests' verdict line (SELFTEST: PASS|FAIL (...)) or another regular expression given as -Until (the shell's
# tests come after the self-tests), at "halting.", after 120 s without output, or at the timeout; the VM is then
# turned off. Hyper-V needs the VM's memory free: other VMs may have to be stopped.
#
# -Disks and -Dvd put more drives on the VM's SCSI controller (VMBus's storvsc, DRV-20): the disks at locations 1, 2,
# ... and the DVD after them. Every run first takes off the drives an earlier run added; the boot disk (location 0)
# stays first in the firmware's boot order.
param(
    [Parameter(Mandatory = $true)][string]$Vhdx,
    [Parameter(Mandatory = $true)][string]$Log,
    [string]$Name = 'CosmoOS-VMX',
    [int]$Cpus = 2,
    [int]$MemoryGB = 2,
    [int]$TimeoutSec = 400,
    [int]$QuietSec = 120,   # the run ends after this long with no output
    [string]$Until = 'SELFTEST: (PASS|FAIL) \(',
    [string]$Disks = '',
    [string]$Dvd = '',
    [string]$Switch = '',
    [switch]$MacSpoofing   # the adapter may use other hardware addresses than its own, as a guest behind it does
)
$ErrorActionPreference = 'Stop'
$pipeName = ($Name -replace '[^A-Za-z0-9-]', '') + '-com1'

$vm = Get-VM -Name $Name -ErrorAction SilentlyContinue
if ($vm -and $vm.State -ne 'Off') { Stop-VM -Name $Name -TurnOff -Force }
if (-not $vm) {
    New-VM -Name $Name -Generation 2 -MemoryStartupBytes ($MemoryGB * 1GB) -VHDPath $Vhdx `
        -Path (Split-Path -Parent $Vhdx) | Out-Null
    Set-VMFirmware -VMName $Name -EnableSecureBoot Off
    Set-VMMemory -VMName $Name -DynamicMemoryEnabled $false
    Set-VMComPort -VMName $Name -Number 1 -Path "\\.\pipe\$pipeName"
    Set-VM -Name $Name -AutomaticCheckpointsEnabled $false
    "created $Name"
}
Set-VMProcessor -VMName $Name -Count $Cpus -ExposeVirtualizationExtensions $true
if ($PSBoundParameters.ContainsKey('MemoryGB')) { Set-VMMemory -VMName $Name -StartupBytes ($MemoryGB * 1GB) }
Set-VMFirmware -VMName $Name -ConsoleMode COM1
Get-VMHardDiskDrive -VMName $Name | Where-Object { $_.ControllerNumber -ne 0 -or $_.ControllerLocation -ne 0 } |
    Remove-VMHardDiskDrive
Get-VMDvdDrive -VMName $Name | Remove-VMDvdDrive
Get-VMNetworkAdapter -VMName $Name | Remove-VMNetworkAdapter
if ($Switch) { Add-VMNetworkAdapter -VMName $Name -SwitchName $Switch }
if ($Switch -and $MacSpoofing) { Set-VMNetworkAdapter -VMName $Name -MacAddressSpoofing On }
$location = 1
foreach ($disk in ($Disks -split ',' | Where-Object { $_ })) {
    Add-VMHardDiskDrive -VMName $Name -ControllerType SCSI -ControllerNumber 0 -ControllerLocation $location -Path $disk
    $location++
}
if ($Dvd) { Add-VMDvdDrive -VMName $Name -ControllerNumber 0 -ControllerLocation $location -Path $Dvd }
Set-VMFirmware -VMName $Name -FirstBootDevice (Get-VMHardDiskDrive -VMName $Name -ControllerNumber 0 -ControllerLocation 0)

Remove-Item $Log -ErrorAction SilentlyContinue
Start-VM -Name $Name
$pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', $pipeName, [System.IO.Pipes.PipeDirection]::In)
$pipe.Connect(20000)
$buf = New-Object byte[] 65536
$deadline = (Get-Date).AddSeconds($TimeoutSec)
$quiet = (Get-Date).AddSeconds($QuietSec)
$done = $false
$length = 0
$recent = ''   # the end of the output, which -Until is matched against: a long run's whole log is not searched each read
[System.IO.File]::WriteAllText($Log, '')
$read = $pipe.ReadAsync($buf, 0, $buf.Length)
while (-not $done -and (Get-Date) -lt $deadline -and (Get-Date) -lt $quiet) {
    if ($read.Wait(1000)) {
        if ($read.Result -le 0) { break }
        $chunk = [System.Text.Encoding]::ASCII.GetString($buf, 0, $read.Result)
        [System.IO.File]::AppendAllText($Log, $chunk)   # as it comes, so a long run can be watched
        $length += $chunk.Length
        $quiet = (Get-Date).AddSeconds($QuietSec)
        $recent = $recent + $chunk
        if ($recent.Length -gt 8192) { $recent = $recent.Substring($recent.Length - 8192) }
        if ($recent -match $Until -or $recent -match 'halting\.') { Start-Sleep 2; $done = $true }
        else { $read = $pipe.ReadAsync($buf, 0, $buf.Length) }
    }
}
Stop-VM -Name $Name -TurnOff -Force
$pipe.Dispose()
"bytes: " + $length + "  finished: " + $done
