# Legacy standalone installation/rollback for pre-2.0.0.2 packages.
# Integrated packages install the service from tfa9894.inf.
param([Parameter(Mandatory)][string]$Binary, [Parameter(Mandatory)][string]$Sha256)
$ErrorActionPreference = 'Stop'
$serviceName = 'TfaVolumeService'
$installDir = Join-Path $env:ProgramFiles 'FajitaAudio'
$exe = Join-Path $installDir 'tfa-volume-svc.exe'
$log = Join-Path $env:DriverData 'FajitaAudio\volume-service.log'
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $Binary).Hash -ne $Sha256) { throw 'Binary hash mismatch' }
if (Get-Service $serviceName -ErrorAction SilentlyContinue) { throw 'Service already installed; stop and remove the existing service before upgrading' }
$task = Get-ScheduledTask -TaskName VolumeBridge -ErrorAction SilentlyContinue
$taskEnabled = $task -and $task.State -ne 'Disabled'
New-Item -ItemType Directory -Force -Path $installDir | Out-Null
Copy-Item -LiteralPath $Binary -Destination $exe -Force
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $exe).Hash -ne $Sha256) { throw 'Installed hash mismatch' }
if ($task) {
    Export-ScheduledTask -TaskName VolumeBridge | Set-Content -LiteralPath (Join-Path $installDir 'VolumeBridge-backup.xml') -Encoding Unicode
}
try {
    New-Service -Name $serviceName -DisplayName 'Fajita Speaker Volume' -BinaryPathName ('"' + $exe + '"') -StartupType Manual -DependsOn AudioSrv,AudioEndpointBuilder | Out-Null
    # Prevent two clients from writing the amplifier at the same time.
    if ($task) {
        Disable-ScheduledTask -TaskName VolumeBridge | Out-Null
        Stop-ScheduledTask -TaskName VolumeBridge
        for ($i=0; $i -lt 15 -and (Get-ScheduledTask -TaskName VolumeBridge).State -eq 'Running'; $i++) {
            Start-Sleep -Seconds 1
        }
        if ((Get-ScheduledTask -TaskName VolumeBridge).State -eq 'Running') { throw 'Legacy task did not stop' }
    }
    if (Test-Path -LiteralPath $log) {
        Move-Item -LiteralPath $log -Destination (Join-Path (Split-Path $log) ('volume-service-' + (Get-Date -Format yyyyMMddHHmmss) + '.log'))
    }
    Start-Service $serviceName
    # Require actual endpoint and amplifier synchronization before committing cutover.
    $synced = $false
    for ($i=0; $i -lt 45; $i++) {
        if ((Get-Service $serviceName).Status -ne 'Running') { throw 'Service did not remain running' }
        if ((Test-Path -LiteralPath $log) -and (Select-String -LiteralPath $log -Pattern 'volume synchronized' -Quiet)) {
            $synced = $true
            break
        }
        Start-Sleep -Seconds 1
    }
    if (!$synced) { throw 'No successful hardware volume synchronization' }
    Set-Service -Name $serviceName -StartupType Automatic
    & sc.exe failure $serviceName reset= 86400 actions= restart/1000/restart/5000/restart/15000
    if ($LASTEXITCODE -ne 0) { throw 'Could not configure recovery actions' }
    Get-Service $serviceName | Select-Object Name,Status,StartType
    Get-Content -LiteralPath $log
} catch {
    # Restore exactly the previous startup policy on an unsuccessful cutover.
    $problem = $_
    if (Get-Service $serviceName -ErrorAction SilentlyContinue) {
        Set-Service $serviceName -StartupType Disabled -ErrorAction SilentlyContinue
        Stop-Service $serviceName -ErrorAction SilentlyContinue
        & sc.exe delete $serviceName | Out-Null
    }
    if ($taskEnabled) {
        Enable-ScheduledTask -TaskName VolumeBridge | Out-Null
        Start-ScheduledTask -TaskName VolumeBridge
    }
    throw $problem
}
