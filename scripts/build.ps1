param([switch]$Test)
$ErrorActionPreference='Stop'
$wingRoot=Split-Path -Parent $PSScriptRoot
$wingVswhere='C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$wingVs=& $wingVswhere -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if(-not $wingVs){throw 'Visual Studio C++ nao encontrado'}
$wingMSBuild=Join-Path $wingVs 'MSBuild\Current\Bin\MSBuild.exe'
foreach($wingProject in @('WingCommon','WingControl','WingProbe','WingTests')){
 & $wingMSBuild (Join-Path $wingRoot "$wingProject.vcxproj") /m /nologo /v:minimal /p:Configuration=Release /p:Platform=x64
 if($LASTEXITCODE -ne 0){throw "Falha no build $wingProject"}
}
New-Item -ItemType Directory -Force (Join-Path $wingRoot 'dist') | Out-Null
foreach($wingBinary in @('WingProbe.exe','WingTests.exe')){Copy-Item -LiteralPath (Join-Path $wingRoot "build\Release\$wingBinary") -Destination (Join-Path $wingRoot "dist\$wingBinary")}
if($Test){& (Join-Path $wingRoot 'dist\WingTests.exe');if($LASTEXITCODE -ne 0){throw 'Testes falharam'}}
