<#
  Install OpenWrt on a Comtrend / Jio JRDU4311 switch from Windows, with no
  serial cable. Driven by install.bat, which relaunches it elevated.

  What it does:
    1. Tags this PC's Ethernet NIC into the stock management VLAN (960) and
       gives it 192.168.33.2/24, so it can reach the stock switch at
       192.168.33.1 (cable in port 1 for stock R1.0.33 and newer; port 7 on
       the older R1.0.8).
    2. Enables the stock SSH server over the hidden web trigger.
    3. Pushes the bank image and install-from-stock.sh to the switch and runs
       the installer, which writes OpenWrt to boot bank 2 and switches to it.
    4. Reboots the switch, moves the NIC to untagged, and waits for OpenWrt at
       192.168.33.10.

  You type the stock root password when ssh asks (three or four times). The
  default for this model is in the README ("Getting a root shell on a stock
  unit"); this script does not store it.

  Read the README's Risks and Install sections first. If OpenWrt does not come
  up you need a serial cable to recover; the stock firmware in bank 1 is left
  untouched.
#>

[CmdletBinding()]
param(
    [string]$Image,          # path to jrdu4311-bank.img (default: next to this script)
    [string]$Adapter,        # NIC name, e.g. "Ethernet" (auto-detected if omitted)
    [string]$StockIP   = '192.168.33.1',
    [string]$OpenwrtIP = '192.168.33.10',
    [string]$PcIP      = '192.168.33.2',
    [int]   $Vlan      = 960
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function Info($m){ Write-Host "== $m" -ForegroundColor Cyan }
function Warn($m){ Write-Host "!! $m" -ForegroundColor Yellow }
function Die ($m){ Write-Host "STOP: $m" -ForegroundColor Red; exit 1 }

# --- Preconditions -------------------------------------------------------
if (-not ([Security.Principal.WindowsPrincipal] `
        [Security.Principal.WindowsIdentity]::GetCurrent()
        ).IsInRole([Security.Principal.WindowsBuiltinRole]::Administrator)) {
    Die 'Run this from install.bat (it needs Administrator for the VLAN change).'
}
if (-not (Get-Command ssh -ErrorAction SilentlyContinue)) {
    Die 'The OpenSSH client is missing. Install it: Settings > Apps > Optional features > OpenSSH Client.'
}

# Image + its md5.
if (-not $Image) { $Image = Join-Path $here 'jrdu4311-bank.img' }
if (-not (Test-Path $Image)) { Die "bank image not found: $Image (pass -Image <path>)" }
$Image   = (Resolve-Path $Image).Path
$md5file = "$Image.md5"
if (Test-Path $md5file) {
    $MD5 = (Get-Content $md5file -Raw).Trim().Split()[0]
} else {
    $MD5 = (Get-FileHash $Image -Algorithm MD5).Hash.ToLower()
}
$installer = Join-Path $here 'install-from-stock.sh'
if (-not (Test-Path $installer)) { Die "install-from-stock.sh not found next to this script" }

# NIC.
if (-not $Adapter) {
    $up = Get-NetAdapter -Physical | Where-Object Status -eq 'Up'
    if (@($up).Count -eq 1) { $Adapter = $up.Name }
    else {
        Write-Host 'Wired adapters:'; Get-NetAdapter -Physical | Format-Table -Auto Name,Status,LinkSpeed
        $Adapter = Read-Host 'Type the Ethernet adapter name to use'
    }
}
if (-not (Get-NetAdapter -Name $Adapter -ErrorAction SilentlyContinue)) { Die "no adapter named '$Adapter'" }

Write-Host ''
Write-Host 'This flashes OpenWrt onto the JRDU4311 on adapter' $Adapter'.' -ForegroundColor White
Write-Host 'Back up the switch first. If OpenWrt does not boot you need a serial cable.' -ForegroundColor White
Write-Host 'The stock firmware (bank 1) is left as a fallback.' -ForegroundColor White
if ((Read-Host 'Type YES to go on') -ne 'YES') { Die 'nothing was changed' }

# --- NIC helpers ---------------------------------------------------------
function Set-Vlan([int]$id){
    try {
        if ($id -gt 0) { Set-NetAdapterAdvancedProperty -Name $Adapter -RegistryKeyword '*PriorityVlanTag' -RegistryValue 3 -ErrorAction SilentlyContinue }
        Set-NetAdapterAdvancedProperty -Name $Adapter -RegistryKeyword 'RegVlanid' -RegistryValue $id
    } catch {
        Die "could not set VLAN on '$Adapter'. Set VLAN ID $id by hand in the adapter's advanced properties, then rerun."
    }
    Restart-NetAdapter -Name $Adapter
    Start-Sleep 10
}
function Set-StaticIP {
    Remove-NetIPAddress -InterfaceAlias $Adapter -AddressFamily IPv4 -Confirm:$false -ErrorAction SilentlyContinue
    New-NetIPAddress -InterfaceAlias $Adapter -IPAddress $PcIP -PrefixLength 24 -ErrorAction SilentlyContinue | Out-Null
    Start-Sleep 2
}
function Wait-Ping([string]$ip,[int]$secs){
    $t = [Diagnostics.Stopwatch]::StartNew()
    while ($t.Elapsed.TotalSeconds -lt $secs) {
        if (Test-Connection $ip -Count 1 -Quiet -ErrorAction SilentlyContinue) { return $true }
        Start-Sleep 3
    }
    return $false
}

# --- Phase 1: reach stock, enable SSH ------------------------------------
Info "Tagging $Adapter into VLAN $Vlan with $PcIP"
Set-Vlan $Vlan
Set-StaticIP

Info "Waiting for the stock switch at $StockIP (cable in port 1)"
if (-not (Wait-Ping $StockIP 40)) {
    Die "no answer from $StockIP. Check the cable is in the management port (1 on R1.0.33+, 7 on R1.0.8) and the unit is on."
}

Info 'Enabling the stock SSH server'
try { Invoke-WebRequest "http://$StockIP/SSH_ENABLE" -TimeoutSec 8 -UseBasicParsing | Out-Null } catch { }
# It may already be on; confirm port 22 opens.
$ok = $false
foreach ($i in 1..10) {
    if ((Test-NetConnection $StockIP -Port 22 -WarningAction SilentlyContinue).TcpTestSucceeded) { $ok = $true; break }
    Start-Sleep 2
}
if (-not $ok) { Die "SSH did not come up on $StockIP. Enable it from the stock web UI, then rerun." }

Write-Host ''
Warn 'ssh will ask for the stock root password several times.'
Warn "It is the model's default, in the README (Getting a root shell on a stock unit)."
Write-Host ''

# --- Phase 2: push and run the installer ---------------------------------
$sshopt = @('-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=NUL')
$dest   = "root@$StockIP"

Info 'Copying the bank image to the switch (password)'
cmd /c "ssh $($sshopt -join ' ') $dest ""cat > /tmp/jrdu4311-bank.img"" < ""$Image"""
if ($LASTEXITCODE) { Die 'copy of the image failed' }

Info 'Copying the installer to the switch (password)'
cmd /c "ssh $($sshopt -join ' ') $dest ""cat > /tmp/install-from-stock.sh"" < ""$installer"""
if ($LASTEXITCODE) { Die 'copy of the installer failed' }

Info 'Running the installer (password, then type yes when it asks)'
& ssh -t @sshopt $dest "sh /tmp/install-from-stock.sh /tmp/jrdu4311-bank.img $MD5"
if ($LASTEXITCODE) { Die 'the installer did not finish; the switch still boots stock. Read its output above.' }

Info 'Rebooting the switch into OpenWrt (password)'
& ssh @sshopt $dest "reboot" 2>$null

# --- Phase 3: move to untagged, wait for OpenWrt -------------------------
Info 'Moving this PC to untagged for OpenWrt'
Set-Vlan 0
Set-StaticIP

Info "Waiting for OpenWrt at $OpenwrtIP (first boot formats storage, up to ~3 min)"
if (Wait-Ping $OpenwrtIP 200) {
    Write-Host ''
    Write-Host "DONE. OpenWrt answers at http://$OpenwrtIP (LuCI) and ssh root@$OpenwrtIP." -ForegroundColor Green
    Write-Host 'Set a root password in LuCI. It runs no DHCP server; your PC keeps' -ForegroundColor Green
    Write-Host "$PcIP/24 until you change it. To use the switch on your router, set its" -ForegroundColor Green
    Write-Host 'lan to DHCP (LuCI Network > Interfaces) and put your PC back on DHCP.' -ForegroundColor Green
} else {
    Warn "No answer from $OpenwrtIP yet."
    Warn 'Give it another minute and ping it. If it never comes up, the switch still'
    Warn 'has stock in bank 1: recover with a serial cable (see the README).'
}
