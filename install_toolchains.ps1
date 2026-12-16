$ErrorActionPreference = 'Continue'
$log = Join-Path $PSScriptRoot 'install_toolchains.log'
$done = Join-Path $PSScriptRoot 'install_toolchains.done'
if (Test-Path $done) { Remove-Item $done -Force -ErrorAction SilentlyContinue }
Start-Transcript -Path $log -Force

Write-Output "=== Start: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
Write-Output "=== Step 1: Installing Microsoft.DotNet.SDK.10 ==="
& winget install --id Microsoft.DotNet.SDK.10 --exact --accept-package-agreements --accept-source-agreements --silent
$ecDotnet = $LASTEXITCODE
Write-Output "DotNet SDK 10 exit code: $ecDotnet"

Write-Output "=== Step 2: Installing Microsoft.VisualStudio.2022.BuildTools (VCTools + Win11 SDK 26100) ==="
$vsArgs = '--wait --quiet --norestart --nocache --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.Windows11SDK.26100 --includeRecommended'
& winget install --id Microsoft.VisualStudio.2022.BuildTools --exact --accept-package-agreements --accept-source-agreements --override $vsArgs
$ecVs = $LASTEXITCODE
Write-Output "VS 2022 BuildTools exit code: $ecVs"

Write-Output "=== Done: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') ==="
"dotnet=$ecDotnet`nvs=$ecVs`nfinished=$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')" | Set-Content -Path $done -Encoding UTF8
Stop-Transcript
