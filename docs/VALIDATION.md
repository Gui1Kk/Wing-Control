# Matriz de validação — 2026-10-03

Versão de desenvolvimento 0.1.0. Código, campos na interface, respostas DDC e testes com hardware simulado não comprovam efeitos físicos no monitor. Nenhuma escrita de configuração no equipamento foi executada nesta etapa.

| Requisito e escopo exato | Estado | Evidência |
|---|---|---|
| Compilar C++20/Release/x64 | TESTADO E PASSOU | MSVC v143/SDK 26100; `build-and-tests.txt`; executáveis nativos com runtime C++ estático |
| Exatamente três perfis iniciais e CRUD | TESTADO E PASSOU | 8 grupos do núcleo de perfis; HDR, SDR e Competitivo; adicionar/duplicar/editar/excluir |
| Pelo menos 1.000 perfis persistidos/reabertos | TESTADO E PASSOU | `thousand_profile_roundtrip`, sem limite artificial de quantidade |
| Importação inválida sem mutação e recuperação por backup | TESTADO E PASSOU | `invalid_import_is_transactional`, `corrupt_file_uses_backup`, validação estrita de campos |
| Prioridade de regras/caminhos e limpeza após excluir perfil | TESTADO E PASSOU | Testes do núcleo; não é prova de execução de jogos reais |
| Preflight, valores/modos incompatíveis e binding por monitor | TESTADO E PASSOU | Hardware simulado; nenhuma escrita antes do bloqueio; combinações legadas exigem revalidação |
| Falha parcial/exceção após SET, readback divergente e restauração | TESTADO E PASSOU | Hardware simulado; `partial_write_rollback`, `readback_mismatch_rollback`, `setter_exception_rollback` |
| Modo duplo exige reenumeração do modo antes de DisplayConfig | TESTADO E PASSOU | Hardware simulado; ausência do modo impede SET de vídeo e dispara restauração |
| Journal abandonado, alvo desconectado e proprietário estrangeiro ativo | TESTADO E PASSOU | Hardware simulado; identidade e creation time verificados; nenhuma escrita em outro alvo |
| Confirmação/expiração, teste guiado ida/volta e mutex com espera longa | TESTADO E PASSOU | 13 grupos do motor; retorno ao original antes de validar mapeamento |
| Watchdog abre em processo separado e encerra diário terminal | TESTADO E PASSOU | `watchdog-launch.json`; prova limitada a launch/exit, sem SET |
| Watchdog recupera queda da GUI/driver no equipamento real | NÃO VERIFICADO | Testes simulados não comprovam esse caso; chamada DDC bloqueada no driver ainda é limitação |
| EDID, estado Windows HDR e cor NVAPI no monitor real | TESTADO E PASSOU | Probe somente leitura: SFWGFB27160, 3840×2160/160 Hz, HDR ligado, RGB Full/10 bpc |
| Brilho/contraste DDC GET | TESTADO E PASSOU | Leituras válidas 52/100 e 50/100; também ocorreram falhas de comunicação |
| Capabilities DDC confiável em consultas repetidas | TESTADO E FALHOU | Respostas válidas intercaladas com comando/checksum inválido; não usar cache como prova atual |
| Edição nativa do nome, Hz fracionário, BPC importado, Cancelar diálogos | TESTADO E PASSOU | `ui-release.json`; 60000/1001 e 6 bpc preservados sem aplicar; regras/mapeamento fechados |
| Capturar A inicial no assistente OSD | TESTADO E PASSOU | `mapping_capture_read=true`; consulta real somente leitura e identidade não vazia; não comprova escrita ou correlação física |
| Timers durante leitura demorada no diálogo | TESTADO E PASSOU | Smoke força 1,4 s extra no worker de leitura; `modal_timer_reentrancy_guard=true`; três defaults preservados e perfil temporário removido por ID fixo |
| Busca, foco lista e fechar/abrir pela bandeja | TESTADO E PASSOU | Smoke nativo isolado; três perfis ao final; exit code 0; sem escritas de hardware |
| Visual em tema escuro/DPI 175% e controles em janela até 1920×1040 | TESTADO E PASSOU | `ui-release.png`; captura da própria janela revisada; teste geométrico nos diálogos |
| Todos os temas/DPI/teclas/acessibilidade e telas pequenas | NÃO VERIFICADO | Não foi realizada matriz completa; diálogos podem cortar campos abaixo da largura mínima com escala alta |
| Instalar, atualizar preservando JSON e desinstalar preservando dados | TESTADO E PASSOU | `installer-test.json`; payload em destino isolado `/TEST=1`; relatório registra SHA256 do pacote testado |
| Atalhos Start Menu/registro HKCU no modo normal do instalador | NÃO VERIFICADO | `/TEST=1` omite esses efeitos; código foi revisado |
| Atalhos globais, jogos simultâneos e ciclo automático no equipamento | NÃO VERIFICADO | Regras implementadas; execução real e suspensão/restauração precisam de teste guiado |
| HDR ↔ SDR ↔ Competitivo e FHD 320 Hz reais | NÃO VERIFICADO | Modos atuais anunciam FHD somente até 160 Hz; modo duplo não está mapeado |
| Todos os controles cotidianos e conflitos HDR/MPRT/VRR/local dimming | NÃO VERIFICADO | Matriz detalhada em `OSD-COVERAGE.md`; presença dos campos não equivale a suporte |
| Entrada e KVM como ações avançadas separadas | NÃO VERIFICADO | Ainda não habilitadas; bloqueadas em perfis comuns; recuperação não comprovada |
| USB/HID para controles proprietários | NÃO VERIFICADO | Cabo upstream ausente; inventário somente leitura, sem abrir interfaces ou emitir reports |

Os 21 grupos de testes C++ passaram com `TOTAL FAILURES=0`. O produto funciona localmente, sem Python, .NET, webview ou API de IA. Revisões Luna, Gemini 3.8 Flash High e TypeSafe/Jev auxiliam desenvolvimento; não substituem o aceite físico.

O watchdog não consegue cancelar uma chamada síncrona DDC travada no driver enquanto o dono continua vivo segurando o mutex. Não foi comprovada recuperação após mudança que interrompa a conexão (entrada/KVM/modo duplo). O ICC padrão SDR não consultável em HDR não significa ausência de todas as associações; o aplicativo preserva os perfis ICC existentes.

**Critério integral ainda não satisfeito.** A meta continua ativa. Os controles sem suporte comprovado e os testes reais pendentes impedem declarar entrega completa.
