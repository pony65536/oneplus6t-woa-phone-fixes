#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Uninstall the OnePlus 6T (fajita) custom audio stack locally on the phone.
#>
[CmdletBinding()]
param(
    [switch]$Reboot
)

$ErrorActionPreference = 'Stop'

$targetInfs = @(
    'qcauddev850_eartest6_slotfix2.inf',
    'qcaudminiport_fajita_speaker_trimwave2.inf',
    'qcaudminiport_fajita_speaker_trimwave.inf',
    'qcaudminiport_base850_fajita_nobthsco_micfix6.inf',
    'qcaudminiport_base850_fajita_nobthsco.inf',
    'qcacsp_mtp850_winref_i2s.inf',
    'qcacsp_mtp850_winref_i2s_mic1adc4.inf',
    'tfadiag.inf',
    'tfa9894.inf',
    'qcaudminiport_fajita_micin.inf',
    'qcaudminiport_fajita_micin2.inf',
    'qcaudminiport_fajita_micin3.inf',
    'qcaudminiport_fajita_micin4.inf'
)

Write-Host '=== Uninstalling Fajita Audio Stack ===' -ForegroundColor Cyan

$svc = Get-Service TfaVolumeService -ErrorAction SilentlyContinue
if ($svc) {
    Set-Service TfaVolumeService -StartupType Disabled -ErrorAction SilentlyContinue
    Stop-Service TfaVolumeService -Force -ErrorAction SilentlyContinue
    & sc.exe delete TfaVolumeService | Out-Null
    Write-Host 'Removed service: TfaVolumeService'
}

foreach ($task in @('SpeakerBoot', 'VolumeBridge', 'FajitaAudioPostBoot')) {
    & schtasks.exe /end /tn $task 2>$null | Out-Null
    & schtasks.exe /delete /tn $task /f 2>$null | Out-Null
}

$pnpRaw = (& pnputil.exe /enum-drivers) -join "`n"
$blocks = $pnpRaw -split "(?m)^Published Name:\s+"
foreach ($b in $blocks) {
    if ($b -match '^(\S+).*?Original Name:\s+(\S+)' -or $b -match '(?s)^(\S+).*?Original Name:\s+(\S+)') {
        $pub = $matches[1].Trim()
        $orig = $matches[2].Trim().ToLowerInvariant()
        if ($targetInfs -contains $orig -or $orig -like 'qcacsp_mtp850_winref_i2s_micin*.inf') {
            Write-Host "Deleting driver $pub ($orig)..."
            & pnputil.exe /delete-driver $pub /uninstall /force | Out-Null
        }
    }
}

Remove-Item 'C:\WOA\tfadiag','C:\WOA\tfa9894_pkg','C:\WOA\tfadiag_v3_bak' -Recurse -Force -ErrorAction SilentlyContinue
$svcDir = Join-Path $env:ProgramFiles 'FajitaAudio'
foreach ($f in @('tfa-volume-svc.exe','tfa-volume-svc.previous.exe','VolumeBridge-backup.xml')) {
    Remove-Item -LiteralPath (Join-Path $svcDir $f) -Force -ErrorAction SilentlyContinue
}

$qk = 'HKLM:\SYSTEM\CurrentControlSet\Enum\AUDD\VEN_SAMM&DEV_0801&SUBSYS_RENEGA0E\6&9139bb1&0&1\Device Parameters\QCAUD'
foreach ($k in @('TopologySpeaker','WaveSpeaker')) {
    $p = Join-Path $qk $k
    if (Test-Path -LiteralPath $p) {
        Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host 'Done. Please reboot to reload the stock audio stack.' -ForegroundColor Green
if ($Reboot) {
    Restart-Computer -Force
}
