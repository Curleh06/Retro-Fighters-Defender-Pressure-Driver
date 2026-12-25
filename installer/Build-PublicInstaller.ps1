param(
    [Parameter(Mandatory=$true)][string]$SignedDriverDirectory,
    [Parameter(Mandatory=$true)][string]$SignTool,
    [Parameter(Mandatory=$true)][string]$OutFile
)
$ErrorActionPreference='Stop'
$d=(Resolve-Path -LiteralPath $SignedDriverDirectory).Path
$tool=(Resolve-Path -LiteralPath $SignTool).Path
$out=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutFile)
if(Test-Path -LiteralPath $out){throw 'Choose a new output file.'}
$cat=Join-Path $d 'RFDefender.cat'
$inf=Join-Path $d 'RFDefender.inf'
$dll=Join-Path $d 'RFDefender.dll'
foreach($file in $cat,$inf,$dll){if(!(Test-Path -LiteralPath $file -PathType Leaf)){throw "Missing signed package file: $file"}}
$sig=Get-AuthenticodeSignature -LiteralPath $cat
if($sig.Status -ne 'Valid' -or !$sig.SignerCertificate -or $sig.SignerCertificate.Subject -notmatch '(?:^|,\s*)CN=Microsoft Windows Hardware Compatibility Publisher(?:,|$)' -or $sig.SignerCertificate.Subject -eq $sig.SignerCertificate.Issuer){
    throw 'Expected a valid Microsoft Hardware Compatibility Publisher signature. Refusing local test certificates and unsigned packages.'
}
$expectedInfHash='758B197EAEA5F0CE48B5BE7B8625BBC78FA9F8391F3FA330E376683183AB4B64'
if((Get-FileHash -LiteralPath $inf -Algorithm SHA256).Hash -ne $expectedInfHash){throw 'The signed INF does not match the reviewed driver INF. Re-review the new INF first.'}
foreach($file in $inf,$dll){
    & $tool verify /q /pa /c $cat $file
    if($LASTEXITCODE -ne 0){throw "The signed catalog does not verify $file"}
}
$csc=Join-Path $env:windir 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
& $csc /nologo /warn:4 /warnaserror /t:winexe /platform:x64 /optimize+ "/out:$out" "/win32manifest:$PSScriptRoot\setup.manifest" "/res:$inf,RFDefender.inf" "/res:$dll,RFDefender.dll" "/res:$cat,RFDefender.cat" (Join-Path $PSScriptRoot 'Setup.cs')
if($LASTEXITCODE -ne 0){throw 'Release wrapper build failed.'}
Write-Output 'Built wrapper with Microsoft-signed driver payload. Authenticode-sign the installer itself, then test install, rollback, and uninstall before publishing.'
Get-FileHash -LiteralPath $out