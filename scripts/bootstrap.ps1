$ErrorActionPreference='Stop'
$wingRoot=Split-Path -Parent $PSScriptRoot
$wingNvapi=Join-Path $wingRoot 'third_party\nvapi'
$wingCommit='70d337db9186e968eab622f7e786de7e437faf3d'
if(-not(Test-Path (Join-Path $wingNvapi 'nvapi.h'))){
 & git clone https://github.com/NVIDIA/nvapi.git $wingNvapi
 if($LASTEXITCODE -ne 0){throw 'Falha ao obter NVAPI oficial'}
 & git -C $wingNvapi checkout --detach $wingCommit
 if($LASTEXITCODE -ne 0){throw 'Falha ao selecionar NVAPI fixada'}
}
$wingJson=Join-Path $wingRoot 'third_party\json.hpp'
if(-not(Test-Path $wingJson)){Invoke-WebRequest -Uri 'https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp' -OutFile $wingJson}
if((Get-FileHash $wingJson -Algorithm SHA256).Hash -ne 'AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63'){throw 'Hash inesperado da biblioteca JSON'}
$wingActual=& git -C $wingNvapi rev-parse HEAD
if($wingActual -ne $wingCommit){throw 'Versao NVAPI diferente da fixada; preserve seus arquivos e corrija a dependencia explicitamente'}
# Windows App SDK / C++/WinRT packages for the WinUI 3 UI (pinned in packages.config).
$wingNuget=Join-Path $wingRoot 'build\tools\nuget.exe'
if(-not(Test-Path $wingNuget)){New-Item -ItemType Directory -Force (Split-Path -Parent $wingNuget) | Out-Null;Invoke-WebRequest -Uri 'https://dist.nuget.org/win-x86-commandline/latest/nuget.exe' -OutFile $wingNuget}
& $wingNuget restore (Join-Path $wingRoot 'packages.config') -PackagesDirectory (Join-Path $wingRoot 'packages') -NonInteractive
if($LASTEXITCODE -ne 0){throw 'Falha ao restaurar pacotes do Windows App SDK'}
