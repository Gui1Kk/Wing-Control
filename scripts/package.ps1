param([switch]$SourceOnly)
$ErrorActionPreference='Stop'
$wingRoot=Split-Path -Parent $PSScriptRoot
if(-not $SourceOnly){
$wingIscc=@("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe","${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe")|Where-Object {Test-Path $_}|Select-Object -First 1
if(-not $wingIscc){throw 'Inno Setup 6.6+ indisponivel. Instale JRSoftware.InnoSetup pelo winget.'}
# Stage the self-contained WinUI payload: app binaries, Windows App SDK runtime, .pri, language folders and docs.
$wingRelease=Join-Path $wingRoot 'build\Release'
$wingStage=Join-Path $wingRoot 'build\stage'
if(Test-Path $wingStage){Remove-Item -LiteralPath $wingStage -Recurse -Force}
New-Item -ItemType Directory -Force (Join-Path $wingStage 'docs') | Out-Null
Get-ChildItem -LiteralPath $wingRelease -File | Where-Object {$_.Extension -in '.dll','.pri','.exe' -and $_.Name -notin 'WingTests.exe','WingProfileTests.exe'} | Copy-Item -Destination $wingStage
Get-ChildItem -LiteralPath $wingRelease -Directory | Copy-Item -Destination $wingStage -Recurse
foreach($wingDoc in @('README.md','THIRD-PARTY-NOTICES.md')){Copy-Item -LiteralPath (Join-Path $wingRoot $wingDoc) -Destination $wingStage}
foreach($wingLicense in @('JSON-LICENSE.txt','NVAPI-LICENSE.txt')){Copy-Item -LiteralPath (Join-Path $wingRoot "third_party\$wingLicense") -Destination $wingStage}
foreach($wingDoc in @('VALIDATION.md','OSD-COVERAGE.md')){Copy-Item -LiteralPath (Join-Path $wingRoot "docs\$wingDoc") -Destination (Join-Path $wingStage 'docs')}
New-Item -ItemType Directory -Force (Join-Path $wingRoot 'dist') | Out-Null
& $wingIscc /Q (Join-Path $PSScriptRoot 'installer.iss');if($LASTEXITCODE -ne 0){throw 'Falha no instalador'}
Compress-Archive -Path (Join-Path $wingStage '*') -DestinationPath (Join-Path $wingRoot 'dist\WingControl-Portable.zip') -Force
}
$wingSourceStage=Join-Path $wingRoot 'build\source-package'
New-Item -ItemType Directory -Force $wingSourceStage | Out-Null
$wingSourceFiles=& git -C $wingRoot ls-files
if($LASTEXITCODE -ne 0){throw 'Falha ao listar arquivos-fonte'}
foreach($wingRelative in $wingSourceFiles){
 if($wingRelative -match '\.(bmp|bak)$'){continue}
 $wingSource=Join-Path $wingRoot $wingRelative
 if(-not(Test-Path -LiteralPath $wingSource -PathType Leaf)){continue}
 $wingDestination=Join-Path $wingSourceStage $wingRelative
 New-Item -ItemType Directory -Force (Split-Path -Parent $wingDestination) | Out-Null
 Copy-Item -LiteralPath $wingSource -Destination $wingDestination
}
Compress-Archive -Path (Join-Path $wingSourceStage '*') -DestinationPath (Join-Path $wingRoot 'dist\WingControl-Source.zip') -Force
Get-ChildItem (Join-Path $wingRoot 'dist') -File | Where-Object {$_.Extension -in '.exe','.zip'} | Get-FileHash -Algorithm SHA256 | Select-Object @{N='file';E={Split-Path -Leaf $_.Path}},Hash | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $wingRoot 'dist\SHA256.json') -Encoding utf8
