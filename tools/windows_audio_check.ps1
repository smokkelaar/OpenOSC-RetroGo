param(
    [ValidateSet('List', 'Probe')][string]$Mode = 'List',
    [ValidateRange(1, 60)][int]$Seconds = 5
)
$ErrorActionPreference = 'Stop'
# Compile in the user's temporary directory. No installation, admin access or NuGet required.
$audioCompiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$audioSource = Join-Path $PSScriptRoot 'windows_audio_check.cs'
$audioBuild = Join-Path $env:TEMP 'OpenOSC-RetroGo-audio-check'
New-Item -ItemType Directory -Force -Path $audioBuild | Out-Null
$audioExe = Join-Path $audioBuild 'windows_audio_check.exe'
if (!(Test-Path -LiteralPath $audioExe) -or
    (Get-Item -LiteralPath $audioSource).LastWriteTimeUtc -gt (Get-Item -LiteralPath $audioExe).LastWriteTimeUtc) {
    & $audioCompiler /nologo /target:exe /platform:x64 /optimize+ /out:$audioExe $audioSource
    if ($LASTEXITCODE -ne 0) { throw 'Audio verifier compilation failed.' }
}
if ($Mode -eq 'Probe') { & $audioExe --probe $Seconds }
else { & $audioExe --list }
exit $LASTEXITCODE
