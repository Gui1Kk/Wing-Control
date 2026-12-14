[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$wingWorkspace = [System.IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot)).TrimEnd('\')
$wingInstallRoot = [System.IO.Path]::GetFullPath((Join-Path $wingWorkspace 'build\qa-install-v2'))
$wingLegacyInstallRoot = [System.IO.Path]::GetFullPath((Join-Path $wingWorkspace 'build\qa-install'))
$wingResidueRoot = [System.IO.Path]::GetFullPath((Join-Path $wingWorkspace 'build\qa-residue'))
$wingDataParent = [System.IO.Path]::GetFullPath((Join-Path $wingWorkspace 'build\qa-data'))
$wingRunId = [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)
$wingDataRoot = [System.IO.Path]::GetFullPath((Join-Path $wingDataParent ('run-' + $wingRunId)))
$wingResiduePath = [System.IO.Path]::GetFullPath((Join-Path $wingResidueRoot ('Uninstall-' + $wingRunId + '.exe')))
$wingReportPath = [System.IO.Path]::GetFullPath((Join-Path $wingWorkspace 'docs\installer-test.json'))
$wingSetupPath = [System.IO.Path]::GetFullPath((Join-Path $wingWorkspace 'dist\WingControl-Setup.exe'))
$wingProbePath = Join-Path $wingInstallRoot 'WingProbe.exe'
$wingControlPath = Join-Path $wingInstallRoot 'WingControl.exe'
$wingUninstallerPath = Join-Path $wingInstallRoot 'unins000.exe'
$wingSmokePath = Join-Path $wingDataRoot 'smoke.json'
$wingCurrentStep = 'Preparação'
$wingInstallAttempted = $false
$wingUninstallInvoked = $false
$wingSteps = [System.Collections.ArrayList]::new()
$wingReport = [ordered]@{
    schema_version = 1
    status = 'NOT_RUN'
    run_id = $wingRunId
    started_at_utc = [DateTime]::UtcNow.ToString('o')
    workspace = $wingWorkspace
    setup = [ordered]@{ path = $wingSetupPath }
    install_directory = $wingInstallRoot
    separate_data_directory = $wingDataRoot
    steps = @()
}

function Assert-WorkspacePath {
    param([Parameter(Mandatory)][string]$Path)

    $wingFullPath = [System.IO.Path]::GetFullPath($Path)
    $wingWorkspacePrefix = $wingWorkspace.TrimEnd([char]'\', [char]'/') + [System.IO.Path]::DirectorySeparatorChar
    if (-not $wingFullPath.StartsWith($wingWorkspacePrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Caminho de QA fora do workspace: $wingFullPath"
    }
    return $wingFullPath
}

function Assert-NoReparsePoint {
    param([Parameter(Mandatory)][string]$Path)

    if (-not (Test-Path -LiteralPath $Path)) { return }
    $wingItem = Get-Item -LiteralPath $Path -Force
    if (($wingItem.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        throw "Caminho de QA não pode ser junction/symlink: $Path"
    }
}

function Add-QaStep {
    param(
        [Parameter(Mandatory)][string]$Name,
        [Parameter(Mandatory)][string]$Status,
        [Parameter()][object]$Details = $null
    )

    [void]$wingSteps.Add([ordered]@{ name = $Name; status = $Status; details = $Details })
}

function Invoke-WaitingProcess {
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [Parameter(Mandatory)][string[]]$ArgumentList,
        [Parameter(Mandatory)][int]$TimeoutSeconds,
        [Parameter()][ValidateSet('Normal', 'Hidden')][string]$WindowStyle = 'Hidden'
    )

    $wingProcess = Start-Process -FilePath $FilePath -ArgumentList $ArgumentList -PassThru -WindowStyle $WindowStyle -WorkingDirectory (Split-Path -Parent $FilePath)
    if (-not $wingProcess.WaitForExit($TimeoutSeconds * 1000)) {
        Stop-Process -Id $wingProcess.Id -Force -ErrorAction SilentlyContinue
        throw "Processo excedeu o limite de ${TimeoutSeconds}s: $FilePath"
    }
    $wingProcess.Refresh()
    return [pscustomobject]@{ id = $wingProcess.Id; exit_code = $wingProcess.ExitCode }
}

function Get-Sha256 {
    param([Parameter(Mandatory)][string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Read-ProfileState {
    param([Parameter(Mandatory)][string]$DataDirectory)

    $wingProfilesPath = Join-Path $DataDirectory 'profiles.json'
    $wingConfigPath = Join-Path $DataDirectory 'config.json'
    if (-not (Test-Path -LiteralPath $wingProfilesPath)) { throw 'profiles.json não foi criado pelo aplicativo.' }
    if (-not (Test-Path -LiteralPath $wingConfigPath)) { throw 'config.json não foi criado pelo aplicativo.' }
    $wingProfilesDocument = Get-Content -LiteralPath $wingProfilesPath -Raw | ConvertFrom-Json
    $wingConfigDocument = Get-Content -LiteralPath $wingConfigPath -Raw | ConvertFrom-Json
    $wingNames = @($wingProfilesDocument.profiles | ForEach-Object { $_.name })
    if ($wingProfilesDocument.schema_version -ne 1 -or $wingNames.Count -ne 3 -or ($wingNames -join '|') -ne 'HDR|SDR|Competitivo') {
        throw 'O datadir QA não contém exatamente os três perfis padrão HDR, SDR e Competitivo.'
    }
    if ($wingConfigDocument.schema_version -ne 1 -or $wingConfigDocument.automation -ne $false) {
        throw 'config.json de QA não corresponde ao padrão com automação desligada.'
    }
    return [pscustomobject]@{
        profiles_path = $wingProfilesPath
        config_path = $wingConfigPath
        profile_count = $wingNames.Count
        profile_names = $wingNames
        profiles_sha256 = Get-Sha256 -Path $wingProfilesPath
        config_sha256 = Get-Sha256 -Path $wingConfigPath
    }
}

function Invoke-QaUninstall {
    if (-not (Test-Path -LiteralPath $wingUninstallerPath -PathType Leaf)) {
        throw 'unins000.exe não existe no diretório de instalação QA.'
    }
    $null = Assert-WorkspacePath -Path $wingUninstallerPath
    $wingUninstallerHash = Get-Sha256 -Path $wingUninstallerPath
    $wingResult = Invoke-WaitingProcess -FilePath $wingUninstallerPath -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') -TimeoutSeconds 180
    if ($wingResult.exit_code -ne 0) { throw "Desinstalador Inno Setup retornou $($wingResult.exit_code)." }
    $wingRemovalDeadline = [DateTime]::UtcNow.AddSeconds(30)
    while ((Test-Path -LiteralPath $wingInstallRoot) -and [DateTime]::UtcNow -lt $wingRemovalDeadline) {
        Start-Sleep -Milliseconds 250
    }
    if (Test-Path -LiteralPath $wingInstallRoot) { throw 'O desinstalador Inno Setup retornou sucesso, mas não removeu o diretório de instalação em 30 segundos.' }
    return [pscustomobject]@{ exit_code = $wingResult.exit_code; executable_sha256 = $wingUninstallerHash; used_standard_silent_self_cleanup = $true }
}

function Invoke-ProbeHelp {
    param([Parameter(Mandatory)][string]$ProbeExecutable)

    $wingOutput = @(& $ProbeExecutable '--help' 2>&1)
    $wingExitCode = $LASTEXITCODE
    $wingText = ($wingOutput | ForEach-Object { [string]$_ }) -join "`n"
    if ($wingExitCode -ne 0) { throw "WingProbe --help retornou $wingExitCode." }
    if ($wingText -notmatch 'WingProbe' -or $wingText -notmatch 'Uso:') { throw 'A saída de WingProbe --help está incompleta.' }
    return [pscustomobject]@{ exit_code = $wingExitCode; output = $wingText }
}

$wingPrimaryError = $null
try {
    $wingInstallRoot = Assert-WorkspacePath -Path $wingInstallRoot
    $wingLegacyInstallRoot = Assert-WorkspacePath -Path $wingLegacyInstallRoot
    $wingResidueRoot = Assert-WorkspacePath -Path $wingResidueRoot
    $wingResiduePath = Assert-WorkspacePath -Path $wingResiduePath
    $wingDataParent = Assert-WorkspacePath -Path $wingDataParent
    $wingDataRoot = Assert-WorkspacePath -Path $wingDataRoot
    $wingReportPath = Assert-WorkspacePath -Path $wingReportPath
    if ($wingDataRoot.StartsWith($wingInstallRoot.TrimEnd([char]'\') + '\', [StringComparison]::OrdinalIgnoreCase) -or
        $wingInstallRoot.StartsWith($wingDataRoot.TrimEnd([char]'\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw 'O diretório de dados precisa permanecer separado do diretório de instalação.'
    }

    $wingCurrentStep = 'Validar o setup e os caminhos isolados'
    if (-not (Test-Path -LiteralPath $wingSetupPath -PathType Leaf)) { throw "Setup ainda não encontrado: $wingSetupPath" }
    $wingSetupPath = Assert-WorkspacePath -Path $wingSetupPath
    $wingRegistryPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{8C2F5B1E-4A7D-4E39-9B61-3F0D2C7A9E15}_is1'
    if (Test-Path -LiteralPath $wingRegistryPath) {
        $wingRegisteredLocation = (Get-ItemProperty -LiteralPath $wingRegistryPath -Name InstallLocation -ErrorAction SilentlyContinue).InstallLocation
        if ($wingRegisteredLocation -and [System.IO.Path]::GetFullPath($wingRegisteredLocation).TrimEnd([char]'\') -ieq $wingInstallRoot.TrimEnd([char]'\')) {
            throw 'O caminho QA consta como instalação registrada. Para proteger a instalação registrada, o teste foi cancelado.'
        }
    }

    Assert-NoReparsePoint -Path (Join-Path $wingWorkspace 'build')
    Assert-NoReparsePoint -Path $wingLegacyInstallRoot
    Assert-NoReparsePoint -Path $wingInstallRoot
    Assert-NoReparsePoint -Path $wingResidueRoot
    if (Test-Path -LiteralPath $wingLegacyInstallRoot) {
        $wingLegacyItems = @(Get-ChildItem -LiteralPath $wingLegacyInstallRoot -Force)
        if ($wingLegacyItems.Count -eq 1 -and $wingLegacyItems[0].Name -eq 'Uninstall.exe' -and -not $wingLegacyItems[0].PSIsContainer) {
            if (Test-Path -LiteralPath $wingResiduePath) { throw "O destino de preservação já existe: $wingResiduePath" }
            New-Item -ItemType Directory -Path $wingResidueRoot -Force | Out-Null
            Move-Item -LiteralPath (Assert-WorkspacePath -Path (Join-Path $wingLegacyInstallRoot 'Uninstall.exe')) -Destination $wingResiduePath
        } elseif ($wingLegacyItems.Count -ne 0) {
            throw 'O destino QA legado não contém somente o Uninstall.exe residual esperado; nenhum arquivo foi movido.'
        }
    }
    if (Test-Path -LiteralPath $wingInstallRoot) { throw "O destino de instalação QA precisa estar novo e vazio: $wingInstallRoot" }
    if (Test-Path -LiteralPath $wingDataRoot) { throw "Colisão no diretório de dados exclusivo: $wingDataRoot" }
    New-Item -ItemType Directory -Path $wingDataRoot -Force | Out-Null
    $wingPreservedResidues = @()
    if (Test-Path -LiteralPath $wingResidueRoot) {
        $wingPreservedResidues = @(Get-ChildItem -LiteralPath $wingResidueRoot -File -Filter 'Uninstall-*.exe' | ForEach-Object FullName)
    }
    Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ setup_exists = $true; install_and_data_paths_inside_workspace = $true; data_separate = $true; install_target_fresh = $true; legacy_uninstaller_preserved = ($wingPreservedResidues.Count -gt 0); legacy_residue_files = $wingPreservedResidues }

    $wingCurrentStep = 'Instalação silenciosa /TEST=1'
    $wingInstallAttempted = $true
    $wingInstall = Invoke-WaitingProcess -FilePath $wingSetupPath -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TEST=1', "/DIR=$wingInstallRoot") -TimeoutSeconds 180
    if ($wingInstall.exit_code -ne 0) { throw "Instalador retornou $($wingInstall.exit_code)." }
    $wingExpectedFiles = @('WingControl.exe', 'WingProbe.exe', 'WingControl.pri', 'Microsoft.ui.xaml.dll', 'Microsoft.WindowsAppRuntime.dll', 'README.md', 'THIRD-PARTY-NOTICES.md', 'JSON-LICENSE.txt', 'NVAPI-LICENSE.txt', 'unins000.exe', 'unins000.dat')
    $wingExpectedDocs = @('VALIDATION.md', 'OSD-COVERAGE.md')
    foreach ($wingName in $wingExpectedFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $wingInstallRoot $wingName) -PathType Leaf)) { throw "Arquivo instalado ausente: $wingName" }
    }
    # The self-contained WinUI payload must match build\stage exactly, plus the Inno uninstaller pair.
    $wingStageRoot = Join-Path $wingWorkspace 'build\stage'
    $wingInstalledEntries = @(Get-ChildItem -LiteralPath $wingInstallRoot -Force | ForEach-Object Name | Sort-Object)
    $wingExpectedEntries = @(Get-ChildItem -LiteralPath $wingStageRoot -Force | ForEach-Object Name) + @('unins000.exe', 'unins000.dat') | Sort-Object
    if (($wingInstalledEntries -join '|') -ne ($wingExpectedEntries -join '|')) {
        throw "Entradas no diretório de instalação diferem do esperado: $($wingInstalledEntries -join ', ')"
    }
    $wingInstalledNames = @(Get-ChildItem -LiteralPath $wingInstallRoot -File | ForEach-Object Name | Sort-Object)
    $wingInstalledDocsRoot = Join-Path $wingInstallRoot 'docs'
    $wingSourceDocsRoot = Join-Path $wingWorkspace 'docs'
    $wingInstalledDocs = @(Get-ChildItem -LiteralPath $wingInstalledDocsRoot -File | ForEach-Object Name | Sort-Object)
    if (($wingInstalledDocs -join '|') -ne (($wingExpectedDocs | Sort-Object) -join '|')) {
        throw "Documentos instalados diferem do esperado: $($wingInstalledDocs -join ', ')"
    }
    $wingDocsHashes = [ordered]@{}
    foreach ($wingDocName in $wingExpectedDocs) {
        $wingSourceDoc = Join-Path $wingSourceDocsRoot $wingDocName
        $wingInstalledDoc = Join-Path $wingInstalledDocsRoot $wingDocName
        if (-not (Test-Path -LiteralPath $wingSourceDoc -PathType Leaf)) { throw "Documento fonte ausente: $wingSourceDoc" }
        $wingSourceDocHash = Get-Sha256 -Path $wingSourceDoc
        $wingInstalledDocHash = Get-Sha256 -Path $wingInstalledDoc
        if ($wingInstalledDocHash -ne $wingSourceDocHash) { throw "Hash instalado de $wingDocName não corresponde ao documento fonte." }
        $wingDocsHashes[$wingDocName] = [ordered]@{ sha256 = $wingInstalledDocHash; matches_source = $true }
    }
    Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ exit_code = $wingInstall.exit_code; installed_files = $wingInstalledNames; installed_docs = $wingInstalledDocs; docs_sha256 = $wingDocsHashes }

    $wingCurrentStep = 'Abrir WingProbe --help'
    $wingProbeResult = Invoke-ProbeHelp -ProbeExecutable $wingProbePath
    Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ exit_code = $wingProbeResult.exit_code; usage_present = $true }

    $wingCurrentStep = 'Abrir WingControl --smoke-test com datadir isolado'
    $wingSmokeArguments = '--smoke-test "{0}" --data-dir "{1}"' -f $wingSmokePath, $wingDataRoot
    $wingSmokeProcess = Invoke-WaitingProcess -FilePath $wingControlPath -ArgumentList @($wingSmokeArguments) -TimeoutSeconds 180 -WindowStyle Normal
    $wingReport.smoke = [ordered]@{ exit_code = $wingSmokeProcess.exit_code; evidence_path = $wingSmokePath; screenshot_path = [System.IO.Path]::ChangeExtension($wingSmokePath, '.png') }
    if (-not (Test-Path -LiteralPath $wingSmokePath -PathType Leaf)) { throw "WingControl não criou o JSON de smoke test (exit code $($wingSmokeProcess.exit_code))." }
    $wingSmokeEvidence = Get-Content -LiteralPath $wingSmokePath -Raw | ConvertFrom-Json
    $wingReport.smoke.native_window = $wingSmokeEvidence.native_window
    $wingReport.smoke.crud_search_ui = $wingSmokeEvidence.crud_search_ui
    $wingReport.smoke.profile_count = $wingSmokeEvidence.profile_count
    $wingReport.smoke.hardware_writes = $wingSmokeEvidence.hardware_writes
    $wingReport.smoke.screenshot_exists = Test-Path -LiteralPath ([System.IO.Path]::ChangeExtension($wingSmokePath, '.png')) -PathType Leaf
    $wingSmokeFlags = [ordered]@{
        profile_editor_dialog = $wingSmokeEvidence.profile_editor_dialog
        rules_cancel = $wingSmokeEvidence.rules_cancel
        mapping_cancel = $wingSmokeEvidence.mapping_cancel
        mapping_capture_read = $wingSmokeEvidence.mapping_capture_read
        fractional_refresh_preserved = $wingSmokeEvidence.fractional_refresh_preserved
        imported_bpc_preserved = $wingSmokeEvidence.imported_bpc_preserved
        compact_window_controls = $wingSmokeEvidence.compact_window_controls
        modal_timer_reentrancy_guard = $wingSmokeEvidence.modal_timer_reentrancy_guard
    }
    $wingReport.smoke.ui_flags = $wingSmokeFlags
    if ($wingSmokeEvidence.error) {
        $wingReport.smoke.error = $wingSmokeEvidence.error
        throw "Smoke test reportou erro: $($wingSmokeEvidence.error)"
    }
    if ($wingSmokeProcess.exit_code -ne 0) { throw "WingControl --smoke-test retornou $($wingSmokeProcess.exit_code); evidência foi preservada no relatório." }
    $wingActiveMonitors = @()
    if ($wingSmokeEvidence.probe -and $wingSmokeEvidence.probe.monitors) {
        $wingActiveMonitors = @($wingSmokeEvidence.probe.monitors | Where-Object { $_.active -eq $true })
    }
    foreach ($wingFlagName in @('profile_editor_dialog', 'rules_cancel', 'fractional_refresh_preserved', 'imported_bpc_preserved', 'compact_window_controls', 'modal_timer_reentrancy_guard')) {
        if ($wingSmokeFlags[$wingFlagName] -ne $true) { throw "Smoke test não confirmou o controle $wingFlagName." }
    }
    if ($wingActiveMonitors.Count -gt 0 -and ($wingSmokeFlags.mapping_cancel -ne $true -or $wingSmokeFlags.mapping_capture_read -ne $true)) {
        throw 'Monitor ativo foi detectado, mas o smoke não confirmou o cancelamento e a captura somente de leitura do diálogo de mapeamento.'
    }
    if ($wingSmokeEvidence.hardware_writes -ne $false -or $wingSmokeEvidence.native_window -ne $true -or $wingSmokeEvidence.crud_search_ui -ne $true) {
        throw 'Evidência do smoke test não confirma janela nativa, CRUD/busca e ausência de escritas de hardware.'
    }
    $wingDataState = Read-ProfileState -DataDirectory $wingDataRoot
    $wingScreenshotPath = [System.IO.Path]::ChangeExtension($wingSmokePath, '.png')
    if (-not (Test-Path -LiteralPath $wingScreenshotPath -PathType Leaf)) { throw 'Captura PNG da interface não foi criada.' }
    Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ exit_code = $wingSmokeProcess.exit_code; native_window = $wingSmokeEvidence.native_window; crud_search_ui = $wingSmokeEvidence.crud_search_ui; ui_flags = $wingSmokeFlags; active_monitor_count = $wingActiveMonitors.Count; profile_count = $wingDataState.profile_count; profile_names = $wingDataState.profile_names; hardware_writes = $wingSmokeEvidence.hardware_writes; screenshot_exists = $true; screenshot = $wingScreenshotPath }

    $wingCurrentStep = 'Atualização silenciosa pelo mesmo setup e mesmo destino'
    $wingUpdate = Invoke-WaitingProcess -FilePath $wingSetupPath -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/TEST=1', "/DIR=$wingInstallRoot") -TimeoutSeconds 180
    if ($wingUpdate.exit_code -ne 0) { throw "Atualização retornou $($wingUpdate.exit_code)." }
    foreach ($wingName in @('WingControl.exe', 'WingProbe.exe', 'unins000.exe')) {
        if (-not (Test-Path -LiteralPath (Join-Path $wingInstallRoot $wingName) -PathType Leaf)) { throw "Arquivo desapareceu após atualização: $wingName" }
    }
    $wingUpdateHashes = [ordered]@{
        setup_sha256 = Get-Sha256 -Path $wingSetupPath
        control_sha256 = Get-Sha256 -Path (Join-Path $wingInstallRoot 'WingControl.exe')
        probe_sha256 = Get-Sha256 -Path (Join-Path $wingInstallRoot 'WingProbe.exe')
    }
    $wingDataAfterUpdate = Read-ProfileState -DataDirectory $wingDataRoot
    if ($wingDataAfterUpdate.profiles_sha256 -ne $wingDataState.profiles_sha256 -or $wingDataAfterUpdate.config_sha256 -ne $wingDataState.config_sha256) {
        throw 'A atualização do mesmo setup alterou os perfis/configuração do datadir separado.'
    }
    Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ exit_code = $wingUpdate.exit_code; destination_unchanged = $true; setup_and_payload_sha256 = $wingUpdateHashes; profile_data_unchanged = $true }

    $wingCurrentStep = 'Desinstalação silenciosa Inno Setup e validação de preservação de dados'
    $wingUninstallInvoked = $true
    $wingUninstall = Invoke-QaUninstall
    $wingStillInstalled = @(foreach ($wingName in $wingExpectedFiles) { if (Test-Path -LiteralPath (Join-Path $wingInstallRoot $wingName)) { $wingName } })
    if ($wingStillInstalled.Count -gt 0) { throw "Arquivos não removidos pelo desinstalador: $($wingStillInstalled -join ', ')" }
    if (Test-Path -LiteralPath $wingInstallRoot) { throw 'O diretório de instalação QA ainda existe após a desinstalação.' }
    $wingDataAfterUninstall = Read-ProfileState -DataDirectory $wingDataRoot
    if ($wingDataAfterUninstall.profiles_sha256 -ne $wingDataState.profiles_sha256 -or $wingDataAfterUninstall.config_sha256 -ne $wingDataState.config_sha256) {
        throw 'Perfis/configuração no datadir separado foram removidos ou alterados pela desinstalação.'
    }
    Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ exit_code = $wingUninstall.exit_code; used_standard_silent_self_cleanup = $wingUninstall.used_standard_silent_self_cleanup; install_files_removed = $true; docs_removed = $true; install_directory_removed = $true; profile_data_preserved = $true }

    $wingReport.status = 'PASS'
    $wingReport.setup.sha256 = Get-Sha256 -Path $wingSetupPath
    $wingReport.probe = [ordered]@{ help_exit_code = $wingProbeResult.exit_code; usage_present = $true }
    $wingReport.smoke = [ordered]@{ exit_code = $wingSmokeProcess.exit_code; evidence_path = $wingSmokePath; screenshot_path = $wingScreenshotPath; screenshot_exists = $true; native_window = $wingSmokeEvidence.native_window; crud_search_ui = $wingSmokeEvidence.crud_search_ui; ui_flags = $wingSmokeFlags; active_monitor_count = $wingActiveMonitors.Count; profile_count = $wingDataState.profile_count; profile_names = $wingDataState.profile_names; hardware_writes = $wingSmokeEvidence.hardware_writes }
    $wingReport.documentation = [ordered]@{ directory = $wingInstalledDocsRoot; files = $wingDocsHashes }
    $wingReport.upgrade = [ordered]@{ same_setup = $true; exit_code = $wingUpdate.exit_code; payload_sha256 = $wingUpdateHashes; docs_sha256 = $wingDocsHashes }
    $wingReport.uninstall = [ordered]@{ exit_code = $wingUninstall.exit_code; install_files_removed = $true; installed_docs_removed = $true; separate_profile_data_preserved = $true }
} catch {
    $wingPrimaryError = $_.Exception.Message
    $wingReport.status = 'FAIL'
    $wingReport.error = $wingPrimaryError
    Add-QaStep -Name $wingCurrentStep -Status 'FAIL' -Details @{ error = $wingPrimaryError }
} finally {
    if ($wingInstallAttempted -and -not $wingUninstallInvoked -and (Test-Path -LiteralPath $wingUninstallerPath -PathType Leaf)) {
        try {
            $wingCurrentStep = 'Limpeza de segurança após falha'
            $wingCleanup = Invoke-QaUninstall
            $wingUninstallInvoked = $true
            Add-QaStep -Name $wingCurrentStep -Status 'PASS' -Details @{ exit_code = $wingCleanup.exit_code; executable_sha256 = $wingCleanup.executable_sha256; used_standard_silent_self_cleanup = $wingCleanup.used_standard_silent_self_cleanup }
        } catch {
            Add-QaStep -Name $wingCurrentStep -Status 'FAIL' -Details @{ error = $_.Exception.Message }
            if (-not $wingPrimaryError) { $wingPrimaryError = $_.Exception.Message; $wingReport.status = 'FAIL'; $wingReport.error = $wingPrimaryError }
        }
    }
    $wingReport.finished_at_utc = [DateTime]::UtcNow.ToString('o')
    $wingReport.steps = @($wingSteps.ToArray())
    $wingReport.data_files_preserved = (Test-Path -LiteralPath (Join-Path $wingDataRoot 'profiles.json') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $wingDataRoot 'config.json') -PathType Leaf)
    try {
        $wingReportJson = ConvertTo-Json -InputObject $wingReport -Depth 12
        [System.IO.File]::WriteAllText($wingReportPath, $wingReportJson + [Environment]::NewLine, [System.Text.UTF8Encoding]::new($false))
    } catch {
        if (-not $wingPrimaryError) { $wingPrimaryError = "Falha ao salvar $wingReportPath : $($_.Exception.Message)" }
    }
}

if ($wingPrimaryError) { throw $wingPrimaryError }
Write-Output "QA de instalação passou. Evidência: $wingReportPath"
