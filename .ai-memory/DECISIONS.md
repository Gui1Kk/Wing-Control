# Decisões

## 2026-10-03 — arquitetura e fronteiras

O plano aprovado substitui a sugestão C# do esboço por C++20/Win32/Direct2D. Aproveitar MSVC/MSBuild/SDK existentes; instalar NSIS oficial para distribuição.

Exatamente três perfis iniciais; configurações não comprovadas bloqueiam aplicação. Mapeamentos ficam associados à identidade real reportada pelo monitor, nunca a um SKU presumido. Campos null preservam o estado atual.

Não escrever valores VCP desconhecidos. Observações A/B não equivalem a comandos validados. Qualquer restauração depende de a comunicação necessária continuar disponível; entrada/KVM ficam fora dos perfis automáticos.

Primeira validação de combinação exige confirmação em 20 segundos e watchdog separado. Automação desativada inicialmente, primeira regra ativa prioritária, seleção manual suspende automação.

Não alterar calibração ICC por padrão. Firmware/reset/drivers/RTX HDR/Auto HDR não integram esta versão.

## 2026-10-03 — integração e recuperação

A identidade usa interface física + fabricante/produto/serial EDID, preservando timings e extensões mutáveis fora do hash. Como não há serial real, a porta desambigua este equipamento. Mover de porta exige nova vinculação; recuperação após modo duplo precisa de teste físico.

Automação persiste a baseline antes de escrever, tenta restaurar ao sair e ao reabrir, bloqueia mudança de monitor durante a sessão e suspende após falhas. Seleção manual encerra a sessão automática anterior e preserva a escolha manual. Journals ativos são carregados para recuperação no próximo início.

O teste guiado exige duas observações A/B independentes, confirmação física explícita, escrita de valor observado e retorno ao original confirmado por leitura. Só então valida os valores. Entrada/KVM permanecem bloqueados nas aplicações de perfis; a ação avançada ainda é uma pendência.

COM da interface termina depois dos recursos gráficos. O smoke interno falha com código não zero em erro, usa datadir isolado e não escreve hardware. As evidências visuais são capturas da própria janela, não prova de scanout físico.

## 2026-10-03 — revisão final do candidato

Validar automação contra os bindings efetivamente usados (código VCP + valor resolvido), não somente contra aliases do perfil. Extensões de opções não usadas não invalidam a combinação; mudanças no binding usado e registros legados exigem reconfirmação.

Edição preserva a associação do monitor e Hz numéricos/racionais. Controles dos diálogos têm IDs separados de IDOK/IDCANCEL. Seleção manual suspende automação; tentativa manual que falha mantém a baseline automática recuperável. Somente aplicação manual bem sucedida/confirmada encerra essa sessão duravelmente. Cancelar uma edição não suspende a automação por si; o modal bloqueia timers durante sua presença.

Janelas ajustam altura à área de trabalho; smoke testa controles em até1920×1040 em175%, sem modificar o modo físico. Não declarar suporte integral a telas pequenas/temas/DPI distintos. Pacotes incluem matriz de validação e cobertura, mantendo a versão explicitamente de desenvolvimento até o aceite físico.

Bloquear `tick()` antes de qualquer ação quando existe modal; aplicar o mesmo guard a comandos/hotkeys e common dialogs. QA injeta atraso de1,4s no worker de Capturar A para exercitar reentrada do timer. Cleanup de fixture usa ID imutável, preservando HDR/SDR/Competitivo. Captura A ignora snapshots JSON ainda null. Nenhum desses testes escreve hardware.

## 2026-12-14 — alinhamento ao padrão e liderança

Claude Code assume a liderança no lugar do GPT; GPT e Antigravity revisam depois.
Projeto alinhado ao padrão comum: `AGENTS.md` canônico entre hosts e `CLAUDE.md`
importando-o; `.ai-memory/` segue fonte canônica. Política de cota: sem loops de
teste/revisão. Pendente decisão do usuário: stack da nova UI e do instalador
(recomendação: WinUI 3 C++/WinRT self-contained + Inno Setup 6.6 dynamic dark).

## 2026-12-14 — stack da UI e do instalador (aprovado: "Seguir com ambos")

- UI: WinUI 3 C++/WinRT, Windows App SDK 2.7.2 unpackaged self-contained (sem runtime instalado no sistema). Layout em XAML carregado por `XamlReader`, Mica, title bar estendida, ContentDialogs (um por vez, guard `modal_depth`). Pacotes NuGet fixados em `packages.config`, restaurados por `scripts/bootstrap.ps1` em `packages/` (gitignored).
- Este VS não tem Roslyn csc: a tarefa inline do Windows App SDK falha (MSB4036). O vcxproj sobrescreve o target `CreateWinRTRegistration` chamando `scripts/winrt-manifest.ps1` (somente build).
- Instalador: Inno Setup 6.6+ (`scripts/installer.iss`), por usuário, sem admin, `WizardStyle=modern dynamic` (claro/escuro conforme o Windows). Payload = `build/stage` (exe, DLLs/pri do runtime, pastas de idioma, docs, licenças). Desinstalação preserva `%LOCALAPPDATA%\WingControl`. NSIS aposentado; chave de desinstalação NSIS antiga (`...\Uninstall\WingControl`) não é migrada.
- `dist/` não recebe mais `WingControl.exe` solto (não roda sem o runtime); usar Setup ou o zip portátil.
