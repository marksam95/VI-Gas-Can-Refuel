param(
    [Parameter(Mandatory = $true)]
    [string]$TargetFile
)

Add-Type -AssemblyName Microsoft.VisualBasic
$ver = [Microsoft.VisualBasic.Interaction]::InputBox(
    'Enter the version number for the ZIP archive (e.g. 0.1.4):',
    'GasCanRefuel Release Package', ''
)

if ([string]::IsNullOrWhiteSpace($ver)) {
    Write-Host 'Release packaging canceled.'
    exit 0
}

$ver = $ver.Trim()
$outDir = Split-Path -Parent $TargetFile
$rootOutDir = [System.IO.Path]::GetFullPath((Join-Path $outDir "..\..\.."))
$zipPath = Join-Path $rootOutDir ("VI_GasCanRefuel_v{0}.zip" -f $ver)

if (Test-Path $zipPath) {
    Remove-Item $zipPath -Force
}

Compress-Archive -Path $TargetFile -DestinationPath $zipPath -Force
Write-Host ("Created: {0}" -f $zipPath)
