# Called by local_menu.py after game identity and campaign backup checks.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Pair,
      [Parameter(Mandatory)][string]$HostProfile,
      [Parameter(Mandatory)][string]$GuestProfile,
      [switch]$Interactive)

$ErrorActionPreference = 'Stop'
if ($HostProfile -eq $GuestProfile) { throw 'Expected independent profiles' }
if (Get-Process -Name Mewgenics -ErrorAction SilentlyContinue) { throw 'Game already running' }
$peers = @()
try {
    foreach ($role in 'host','guest') {
        $Game = Join-Path $Pair "$role\Mewgenics.exe"
        $profileDir = if ($role -eq 'host') { $HostProfile } else { $GuestProfile }
        $log = Join-Path $profileDir 'logs\debug.log'
        $started = [DateTime]::UtcNow
        $peer = Start-Process -FilePath $Game -WorkingDirectory (Split-Path -Parent $Game) -PassThru -WindowStyle Hidden
        $peers += $peer
        $deadline = [DateTime]::UtcNow.AddSeconds(40)
        do {
            Start-Sleep -Milliseconds 500
            $peer.Refresh()
            if ($peer.HasExited) { throw "$role exited before the title window" }
            if ([DateTime]::UtcNow -ge $deadline) { throw "$role window timed out" }
        } until ($peer.MainWindowHandle -and $peer.MainWindowTitle -eq 'Mewgenics!' -and $peer.Responding -and
                 (Test-Path -LiteralPath $log) -and (Get-Item -LiteralPath $log).LastWriteTimeUtc -ge $started)
        if ($peer.Path -ne $Game) { throw 'Game path mismatch' }
    }

    foreach ($sample in 1..3) {
        Start-Sleep -Seconds 2
        $windows = foreach ($peer in $peers) {
            $peer.Refresh()
            if ($peer.HasExited -or !$peer.Responding -or !$peer.MainWindowHandle) {
                throw 'Game window lost'
            }
            if ($peer.Modules | Where-Object ModuleName -eq 'mgmp.dll') { throw 'Unexpected mod' }
            $peer.MainWindowHandle
        }
        if ($windows[0] -eq $windows[1]) { throw 'Expected two distinct windows' }
        Write-Output "Sample $sample OK"
    }
    if ($Interactive) {
        foreach ($peer in $peers) { $peer.WaitForExit() }
    }
} finally {
    [array]::Reverse($peers)
    foreach ($peer in $peers) {
        try {
            if (!$peer.HasExited) {
                $peer.Refresh()
                if (!$peer.CloseMainWindow() -or !$peer.WaitForExit(10000)) {
                    Write-Warning 'Game still open. No process was killed.'
                }
            }
        } catch {
            Write-Warning 'Could not confirm window closure.'
        }
    }
}
if ($peers | Where-Object { !$_.HasExited }) { throw 'Close unconfirmed' }
Write-Output 'PAIR_OK'
