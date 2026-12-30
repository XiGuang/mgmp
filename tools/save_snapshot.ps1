# save_snapshot.ps1 -- snapshot and restore the campaign save around a capture.
#
# Run D needs the SAME battle captured more than once: a calm baseline and a
# frame-starved one. The replayer already removes the hands from the loop, but
# it cannot rewind the campaign -- a battle you have won is gone, and with it
# any chance of replaying it. So the save has to be snapshotted BEFORE the
# battle is entered, and restored between runs.
#
#   .\tools\save_snapshot.ps1 -Snapshot runE      # before entering the battle
#   .\tools\save_snapshot.ps1 -List
#   .\tools\save_snapshot.ps1 -Restore runE       # between every replay
#
# Use -Save <absolute path> to select a specific slot when several exist.
# Restoring always makes a new, timestamped backup of the existing target.
[CmdletBinding(DefaultParameterSetName = 'List')]
param(
    [Parameter(ParameterSetName = 'Snap', Mandatory)][ValidatePattern('^[\w-][\w.-]{0,99}$')][string]$Snapshot,
    [Parameter(ParameterSetName = 'Rest', Mandatory)][ValidatePattern('^[\w-][\w.-]{0,99}$')][string]$Restore,
    [Parameter(ParameterSetName = 'List')][switch]$List,
    [string]$Save
)

$ErrorActionPreference = 'Stop'
$store = Join-Path $PSScriptRoot '..\build\saves'
New-Item -ItemType Directory -Force -Path $store | Out-Null

# The game rewrites the save on exit, so a restore performed while it is running
# is undone the moment you quit -- silently, and the capture that follows would
# be of the wrong battle. Cheaper to refuse than to debug later.
function Assert-GameClosed {
    if (Get-Process -Name 'Mewgenics' -ErrorAction SilentlyContinue) {
        throw "Mewgenics is running. Close it first -- it rewrites the save on exit, which would undo this."
    }
}

if ($PSCmdlet.ParameterSetName -ne 'List') {
    if (-not $Save) {
        $root = Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'Glaiel Games\Mewgenics'
        $slots = @(Get-ChildItem -Path (Join-Path $root '*\saves\*campaign??.sav') -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^(steam)?campaign[0-9]{2}\.sav$' })
        if ($slots.Count -ne 1) { throw "Found $($slots.Count) campaign slots. Specify -Save <path>." }
        $Save = $slots[0].FullName
    }
    $Save = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Save)
    if ([IO.Path]::GetExtension($Save) -ne '.sav') { throw 'Select a .sav file.' }
    foreach ($suffix in '-wal','-shm','-journal') {
        if (Test-Path -LiteralPath "$Save$suffix") { throw 'Pending SQLite sidecar. Close the game and check this save.' }
    }
}

function Copy-VerifiedSnapshot([string]$Source, [string]$Destination) {
    [IO.File]::Copy($Source, $Destination, $false)
    if ((Get-FileHash -LiteralPath $Source).Hash -ne (Get-FileHash -LiteralPath $Destination).Hash) {
        throw "The copy did not match the original. Check $Destination"
    }
}

switch ($PSCmdlet.ParameterSetName) {
    'Snap' {
        if (-not (Test-Path -LiteralPath $Save -PathType Leaf)) { throw "No save at $Save" }
        $dst = Join-Path $store "$Snapshot.sav"
        Copy-VerifiedSnapshot $Save $dst
        "snapshot -> $dst  ($((Get-Item -LiteralPath $dst).Length) bytes)"
    }
    'Rest' {
        Assert-GameClosed
        $src = Join-Path $store "$Restore.sav"
        if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { throw "No snapshot named '$Restore' in $store" }
        if (Test-Path -LiteralPath $Save) {
            $backup = Join-Path $store ("_overwritten-{0}.sav" -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
            Copy-VerifiedSnapshot $Save $backup
            "previous version saved as $backup"
            $staged = "$Save.$([guid]::NewGuid()).tmp"
            Copy-VerifiedSnapshot $src $staged
            # PowerShell converts ordinary $null to an empty path for this overload.
            [IO.File]::Replace($staged, $Save, [System.Management.Automation.Language.NullString]::Value)
        } else {
            Copy-VerifiedSnapshot $src $Save
        }
        "restored '$Restore' -> $Save"
    }
    default {
        $snaps = Get-ChildItem "$store\*.sav" -ErrorAction SilentlyContinue
        if (-not $snaps) { "no snapshots yet in $store"; break }
        $snaps | Sort-Object LastWriteTime -Descending |
            Format-Table @{n='name';e={$_.BaseName}}, Length, LastWriteTime -AutoSize
    }
}
