# Histórico

## 2026-10-03 — início de implementação

Plano aprovado pelo usuário e meta registrada. Inventário confirmou toolchain C++ e AntiGravity com modelo exato pedido. Projeto inicializado localmente e módulos separados para execução paralela. Instalação de NSIS concluída; testes de integração e hardware ainda pendentes.

## 2026-10-03 — candidato de desenvolvimento integrado

Implementados perfis atômicos, diagnóstico nativo, backends CCD/HDR/NVAPI/DDC, preflight/transações/watchdog/mapeamento e GUI nativa. Revisões Luna6 MAX e Gemini3.8 Flash High; verificação Jev baseada em evidências. Suíte nativa: 21 grupos PASS. Corrigidos COM teardown, perda de transação, guard busy, baseline inválida, recovery de diário, bindings alterados, exceções de SET, IDs de diálogos, associação silenciosa de monitor, BPC e frequência racional. Smoke isolado passou e captura própria revisada. NSIS e pacotes portátil/fonte com licenças, cobertura e matriz de aceite. Instalação/update/uninstall testados com dados isolados e efeitos de registro/atalhos omitidos no modo TEST.

Usuário alterou brilho para52 usando HDR; restaurou Display HDR e confirmou imagem normal. Probes reais somente leitura, nenhuma escrita de hardware pelo aplicativo. USB upstream ausente; modos atuais FHD≤160Hz. Todos os controles físicos, FHD320, entrada/KVM e conflitos permanecem pendentes. Meta ativa, entrega completa não aprovada.

QA final do Setup265A2791 passou nas seis etapas, com GUI exit0 e três defaults preservados. Corrigida reentrada do timer durante Capturar A demorado; guard modal precede qualquer tick e cleanup da fixture usa ID fixo. Fontes e relatórios finais empacotados; Setup/portátil não foram alterados depois da aprovação do pacote. Nenhum push, publicação ou SET físico.

## 2026-12-14 — Claude Code
Alinhamento ao padrão (AGENTS.md/CLAUDE.md, memória), pesquisa de opções de UI
moderna e instalador, registro da conexão USB-B upstream. Sem mudança de código.

## 2026-12-14 — Claude Code: WinUI 3 + Inno Setup
Port completo da UI para WinUI 3 (janela, diálogos, bandeja, atalhos, regras, mapeamento, watchdog, smoke). Corrigido botão Excluir cortado no painel de perfis (largura compacta + checagem no smoke). Instalador Inno Setup, package.ps1 com staging, qa-install.ps1 adaptado (args Inno, unins000, PNG, payload = stage) e salvo com BOM UTF-8. Build, smoke, QA de instalação e as duas suítes passaram. Nenhum SET de hardware.
