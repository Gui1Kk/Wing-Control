# Índice de evidências — candidato 0.1.0

A referência de aceite é `VALIDATION.md`, acompanhada de `OSD-COVERAGE.md`. Todos os controles físicos e transições reais continuam não verificados. Nenhuma escrita no monitor ocorreu durante esta etapa.

Evidências atuais:

- `build-and-tests.txt`: suíte nativa de perfis/motor, 21 grupos PASS. O motor usa hardware simulado nesses testes.
- `ui-release.json` / `ui-release.png`: smoke nativo de interface, datadir isolado, diálogos/CRUD/busca/foco, Capturar A somente leitura e captura própria em 175%. `installer-test.json` identifica pelo SHA256 o executável de fato extraído do pacote e testado.
- `installer-test.json`: instalação, execução do probe/GUI, atualização e desinstalação em destino isolado. Os JSON/PNG completos do smoke ficam no `build/qa-data/run-...` apontado no relatório. `/TEST=1` omite atalhos e registro HKCU.
- `watchdog-launch.json`: processo separado do executável final, saída em diário já committed, sem SET. Não comprova recuperação física.
- `typesafe-final.json`: verificação das afirmações contra evidências fornecidas; não faz teste de hardware nem confirma suporte proprietário.
- `hardware-observations.md` e `probe-hdr-restored.json`: sequência feita pelo usuário e inventário somente leitura. O algoritmo de identidade foi estabilizado depois dos primeiros snapshots; o ID atual é o mostrado no smoke mais recente.
- `backend-research.md`: APIs oficiais, limites da documentação e identidade de produto. A página comercial encontrada não foi tratada como manual exato do equipamento.
- `review-luna-ui.md`: revisão estática final da interface e limitações restantes. `review-gemini-assessment.md` registra avaliação dos achados Gemini.

Registros históricos preservados:

`ui-smoke*.json`, `ui-final.json`, `ui-focus.json` e `ui-exit.json` incluem falhas que motivaram correções; não constituem a evidência de aprovação atual. `profile-test-output.txt` registra a suíte isolada inicial. `typesafe-verification.json` e `review-luna.md` refletem a árvore da inspeção anterior; números de linha e algumas decisões foram substituídos pelas correções finais registradas em `.ai-memory/DECISIONS.md` e no novo parecer. Em especial, uma tentativa manual que falha agora conserva a baseline automática; o encerramento durável só acontece depois do sucesso/confirm.

O candidato BF91946E falhou no smoke do instalador: timer reentrante durante Capturar A demorado mudou a seleção usada pelo cleanup do teste. O erro foi preservado em evidência de candidato; o código final bloqueia timers no início de `tick()` durante qualquer modal e remove a fixture por ID fixo. O smoke final força atraso maior que um período de timer no worker para exercer esse caso, sem SET.

Captura da janela comprova renderização do aplicativo; não comprova a imagem após GPU/cabo/monitor. Leitura de retorno e mensagem de sucesso também não substituem conferência física.
