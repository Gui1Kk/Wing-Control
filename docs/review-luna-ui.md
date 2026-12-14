# Revisão final da interface e seleção manual — WingControl

Data: 2026-10-03
Escopo: leitura estática do delta em `src/app_main.cpp` para seleção de perfil, manutenção da baseline de automação, regras e posicionamento; conferência dos artefatos de smoke já existentes. Não alterei código, não compilei nem executei testes, e não enviei comandos de escrita ao monitor.

## Delta confirmado estaticamente

- Selecionar outro item da lista pausa a automação e troca o texto do botão para “Retomar automação” quando ela está configurada (`src/app_main.cpp:256`). Seleção sozinha não aplica o perfil.
- Uma aplicação manual suspende a automação, mas mantém `auto_snapshot` e `automation-session.json` enquanto o resultado não estiver confirmado. A resposta do worker carrega `manual_selection`; falha de aplicação não chama `commit_manual_selection()` (`src/app_main.cpp:119-137`, `159-180`).
- A baseline só é descartada após aplicação manual verificada sem confirmação pendente ou após confirmação válida. Reversão não confirma a escolha manual, então mantém a baseline de sessão (`src/app_main.cpp:144`, `167-180`). Essa é a leitura estática do fluxo; não foi exercitada com aplicação física.
- `Rules::refresh()` agora aceita o índice a restaurar; Subir/Descer atualizam esse índice, e alternar/remover mantêm uma seleção útil após redesenhar a lista (`src/app_main.cpp:199-200`).
- Não encontrei colisão entre IDs dos controles e `IDOK`/`IDCANCEL` nem roteamento conflitante nos `WM_COMMAND` revisados. Os controles editoriais usam IDs próprios a partir de 201; os botões Salvar/Cancelar mantêm os IDs padrão 1/2.

## Limitação de posicionamento

**P2, restrita a áreas de trabalho estreitas com escala alta:** `fit_window()` pode reduzir a largura da janela ao limite da área de trabalho (`src/app_main.cpp:39`), mas os controles do Editor, Regras e Mapeamento conservam larguras/coordenadas horizontais fixas; os layouts adaptam principalmente a altura (`src/app_main.cpp:42-43`, `194`, `200`, `221`). Em uma área útil de aproximadamente 1024 px a 150% de escala, alguns controles ultrapassam a largura disponível depois que a janela é reduzida. Esta revisão registra isso como limitação para áreas úteis nessa faixa ou menores; a verificação runtime existente é em janela de 1920 px, compatível com o alvo FHD ou superior informado pelo integrador.

## Evidência runtime disponível e limites

O registro existente [`ui-release.json`](ui-release.json), datado de 2026-10-03 05:47:51 UTC, informa DPI 168 (175%), `native_window`, `compact_window_controls`, `tab_focus`, `profile_editor_dialog`, `rules_cancel` e `mapping_cancel` como verdadeiros, e `hardware_writes` como falso. O smoke nessa versão também verifica edição de nome, preservação de frequência fracionária, BPC 6 e vínculo do monitor (`src/app_main.cpp:246`). A captura [`ui-release.png`](ui-release.png) mostra a janela principal, a marca Superframe e os três perfis.

Esse smoke dá evidência da interface principal e dos fluxos de abrir/salvar/Cancelar em ambiente de 168 DPI; ele não prova o novo comportamento de pausa/retomada, a seleção contínua após reordenação, aplicação manual real, confirmação, reversão nem preservação da baseline após falha do hardware. O smoke de janela compacta limita o tamanho do app a 1920 × 1040 px, portanto não valida a limitação estreita de 1024 px a 150% descrita acima. Não há, neste parecer, validação runtime do delta mais recente.

## Risco estático residual em falha de persistência

`commit_manual_selection()` persiste o marcador inativo antes de limpar a baseline em memória, o que mantém a baseline disponível se a gravação falhar (`src/app_main.cpp:144`). Porém, a exceção dessa gravação não é tratada localmente: no caminho sem confirmação, `pending_transaction` já foi limpo antes da chamada; no caminho com confirmação, o diário do motor já pode estar confirmado enquanto a interface ainda mantém a transação pendente (`src/app_main.cpp:169`, `180`). O estado não foi testado com falha de disco. Recomendo tratar essa falha como erro de sincronização da sessão e atualizar o estado pendente de forma explícita, evitando que uma confirmação já registrada provoque tentativa de reversão sem efeito no timeout.

## Nota do integrador depois deste parecer

O achado de persistência foi tratado localmente: `commit_manual_selection()` retorna sucesso/falha, mantém a baseline em erro, suspende a sessão e avisa o usuário. O diário já confirmado deixa de permanecer como transação pendente na interface; o flag de falha não é sobrescrito. A compilação passou; não foi injetada falha de disco nesse fluxo de UI, portanto o caso continua sem prova runtime.

Também se corrigiu a primeira Captura A do assistente, que tentava consultar `.value()` nos snapshots JSON ainda null. O caminho ignora snapshots vazios e o novo smoke exercita Capturar A real somente leitura antes de fechar o diálogo (`mapping_capture_read=true`). Nenhuma configuração do monitor foi alterada.
