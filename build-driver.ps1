param(
    [Parameter(Mandatory=$true)][string]$WdkContent,
    [Parameter(Mandatory=$true)][string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
$k = (Resolve-Path -LiteralPath $WdkContent).Path
$out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'Run from an x64 Visual Studio Developer PowerShell.' }
if (Test-Path -LiteralPath $out) { throw 'Choose a new, empty output path.' }
$null = New-Item -ItemType Directory -Path $out
Push-Location -LiteralPath (Join-Path $PSScriptRoot 'driver')
try {
    $homeDir = $PWD.Path
    $v = '10.0.26100.0'
    $argsC=@('/nologo','/std:c17','/utf-8','/W3','/O2','/GS','/guard:cf','/MT','/D_WIN32_WINNT=0x0A00',
        '/DUMDF_VERSION_MAJOR=2','/DUMDF_VERSION_MINOR=33','/DUMDF_USING_NTSTATUS','/D_UNICODE','/DUNICODE',
        '/DWIN32_LEAN_AND_MEAN','/D_WIN64','/D_AMD64_','/D_WIN32','/DAMD64','/DNTDDI_VERSION=0x0A00000C',
        "/I$k\Include\wdf\umdf\2.33","/I$k\Include\$v\um","/I$k\Include\$v\shared","/I$k\Include\$v\km",
        "/Fo$out\RFDefender.obj","/Fd$out\vc.pdb",'/LD','RFDefender.c','/link','/SUBSYSTEM:WINDOWS','/DYNAMICBASE','/NXCOMPAT','/guard:cf',
        '/INCLUDE:FxDriverEntryUm',"$k\Lib\wdf\umdf\x64\2.33\WdfDriverStubUm.lib",'ntdll.lib',"/OUT:$out\RFDefender.dll","/IMPLIB:$out\RFDefender.lib")
    & cl.exe @argsC
    if($LASTEXITCODE -ne 0){throw 'Driver compilation failed'}
    $inf=[IO.File]::ReadAllText((Join-Path $homeDir 'RFDefender.inf')).Replace("`r`n","`n").Replace("`n","`r`n")
    [IO.File]::WriteAllText((Join-Path $out 'RFDefender.inf'),$inf,[Text.Encoding]::Unicode)
    & "$k\tools\$v\x64\infverif.exe" /w "$out\RFDefender.inf"
    if($LASTEXITCODE -ne 0){throw 'INF validation failed'}
    & "$k\bin\$v\x86\Inf2Cat.exe" "/driver:$out" '/os:10_NI_X64,10_GE_X64' /uselocaltime
    if($LASTEXITCODE -ne 0){throw 'Catalog creation failed'}
} finally { Pop-Location }
