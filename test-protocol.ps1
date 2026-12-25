param([Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference='Stop'
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'Run from an x64 Visual Studio Developer PowerShell.' }
$out=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $out) { throw 'Choose a new, empty output path.' }
$null=New-Item -ItemType Directory -Path $out
$inc=Join-Path $PSScriptRoot 'driver'
Push-Location -LiteralPath $out
try {
    foreach ($name in 'protocol_test','recovery_test') {
        $source=Join-Path $PSScriptRoot "tests\$name.c"
        & cl.exe /nologo /std:c17 /W4 /WX /wd4127 /O2 /utf-8 "/I$inc" "/Fe$out\$name.exe" $source
        if ($LASTEXITCODE -ne 0) { throw "Compilation failed for $name." }
        & "$out\$name.exe"
        if ($LASTEXITCODE -ne 0) { throw "$name failed." }
    }
} finally { Pop-Location }
