# Revisão independente — WingControl

Data da inspeção: 2026-10-03
Escopo: fluxo de automação e ciclo de vida da interface em `src/app_main.cpp`, regras e processos em `src/profiles.cpp`, e rechecagem dos pontos do motor previamente encaminhados ao integrador. Revisão estática; não executei escritas DDC/CI nem testes de hardware.

## Estado das correções rechecadas

- A automação agora exige que o snapshot de sessão retorne `ok=true` e `complete=true` antes de chamar `engine.apply()` (`src/app_main.cpp:123-125`). A captura é persistida antes da mudança e carregada como recuperação pendente no próximo início (`src/app_main.cpp:50`, `123-125`, `218`). Ao sair pela bandeja, o caminho solicita reversão da transação e depois restauração do snapshot (`src/app_main.cpp:176-177`).
- A seleção automática agora filtra regras cujo perfil não existe e suspende automação se a enumeração de processos falhar (`src/app_main.cpp:221`).
- Na exclusão do perfil, `ProfileStore::erase()` agora também remove as regras correspondentes. O teste `deleting_profile_removes_its_rules` confirma que regras independentes e entradas sem `profile_id` sobrevivem e que o resultado é persistido.
- `prepare_apply()` aceita `icc` na lista de chaves do topo, permitindo `icc: null` usado nos três perfis padrão (`src/engine.cpp:488-490`, `src/profiles.cpp:337-343`).
- O watchdog continua aguardando o mutex em ciclos se ele não estiver disponível, e `restore_snapshot()` agora também adquire o bloqueio (`src/engine.cpp:1803-1808`, `1792-1796`).
- O contrato do envelope de `Hardware::probe()` segue normalizado por `monitors_from_probe()` antes do uso em `capture_snapshot()` e `apply()`.
- A seleção manual persiste o marcador de sessão inativo antes de descartar a baseline em memória (`src/app_main.cpp:118`). Se a gravação que marca a restauração como concluída falhar, o caminho local registra `restore_failed`, suspende a automação e suprime tentativas automáticas repetidas (`src/app_main.cpp:162-164`, `219-221`).

## Achados restantes

Após rechecagem, não encontrei outro achado concreto aberto no fluxo de automação da interface além da limitação de que não foi possível validar reversões fisicamente neste relatório.

## Correção de regras ao excluir perfil

`ProfileStore::erase()` agora remove todas as regras com `profile_id` igual ao ID excluído, preserva regras de outros perfis e entradas malformadas sem essa referência, persiste perfis/configuração e tenta restaurar `profiles.json` se falhar a gravação de `config.json` (`src/profiles.cpp:434-466`). O teste `deleting_profile_removes_its_rules` verifica as remoções, preservação e recarga após reiniciar o store (`tests/profile_tests.cpp`).

## Validação

O teste de regressão falhou antes da implementação no assert de limpeza das regras. Depois da alteração, `WingProfileTests.vcxproj` compilou em Release x64 sem erros, e os oito grupos passaram (`PROFILE FAILURES=0`). Nenhuma escrita no monitor foi executada; este relatório não atesta aplicação física.
