# Builds the test host for embedding (see docs/embedding.md) and lets it go through its checks with
# the qView that has been deployed to bin. Expects to be run from the repository root.

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

dist/scripts/vcvars.ps1

$buildDir = New-Item -ItemType Directory -Path "build-embedhost" -Force
Push-Location $buildDir
qmake ..\tests\embedhost\embedhost.pro
nmake
Pop-Location

# It uses the same Qt libraries as qView, so it can be put right next to it
New-Item -ItemType Directory -Path "embedhost" -Force | Out-Null
$hostPath = Get-ChildItem -Path $buildDir -Recurse -Filter "embedhost.exe" | Select-Object -First 1
Copy-Item $hostPath "embedhost"
Copy-Item "docs\embedding.md" "embedhost"

$comments = (Get-Item "bin\qView.exe").VersionInfo.Comments
Write-Output "Comments: $comments"

$report = "$PWD\embedhost\report.txt"
$process = Start-Process -FilePath "embedhost\embedhost.exe" -ArgumentList '--auto', '--report', "`"$report`"", "`"$PWD\bin\qView.exe`"" -PassThru
if (-not $process.WaitForExit(900000)) {
    $process.Kill()
    Write-Output "Timed out"
}
if (Test-Path $report) {
    $text = Get-Content -Path $report -Raw -Encoding utf8
    Write-Output $text
    if ($env:GITHUB_STEP_SUMMARY) {
        Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value "``````text`n$text`n``````" -Encoding utf8
    }
}
exit $process.ExitCode
