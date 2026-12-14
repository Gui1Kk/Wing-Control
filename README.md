# WingControl

Aplicativo nativo em C++20 para Windows 11 x64. Gerencia perfis do monitor Superframe, com interface em português, bandeja, atalhos, regras por executável e ferramenta de diagnóstico. O runtime não usa Python, .NET, navegador ou serviço de IA.

## Usar

Abra `WingControl.exe` ou instale por `WingControl-Setup.exe`. A primeira execução cria HDR, SDR e Competitivo. Crie quantos perfis adicionais precisar. Fechar a janela mantém o aplicativo na bandeja; use **Sair** no menu da bandeja para encerrar.

- **Criar / Editar / Duplicar / Excluir:** gerenciar perfis. Deixe valores opcionais vazios para preservar o estado atual.
- **Capturar:** cria um perfil a partir das configurações legíveis do monitor selecionado.
- **Importar / Exportar:** arquivos JSON versionados; importação inválida não deve substituir seus perfis.
- **Aplicar perfil:** primeiro verifica capacidades e mapeamentos. Um ajuste pendente impede que o perfil seja declarado aplicado.
- **Regras de jogos:** caminhos completos de executáveis; a primeira regra ativa tem prioridade. Automação começa desligada e exige uma combinação previamente validada.
- **Mapear OSD:** capturar A, mudar uma única opção pelo menu físico e capturar B. A observação inicial não libera comandos de escrita.

Os dados ficam em `%LOCALAPPDATA%\WingControl`. Exportações de diagnóstico podem conter identificação do monitor e caminhos de executáveis; revise os arquivos antes de compartilhar.

## Limites desta entrega em desenvolvimento

Os perfis iniciais expressam os objetivos 4K160 HDR/SDR e FHD320 Competitivo. Ter esses perfis cadastrados não prova suporte de todos os comandos. Modo duplo, HDR do monitor, MPRT, escurecimento local e demais controles proprietários dependem de mapeamento e validação física neste equipamento. A cobertura completa permanece pendente até todos os controles cotidianos serem comprovados. Consulte `docs/VALIDATION.md` para os resultados atuais.

DDC/CI precisa permanecer ligado no menu físico. Atualização de firmware, reset de fábrica, modificação de drivers e controle de RTX HDR/Auto HDR por jogo ficam fora desta versão. Associações ICC existentes são preservadas.

## Diagnóstico

`WingProbe.exe --help` documenta as opções disponíveis. O probe lê o estado e salva JSON; não aplica perfis nem escreve VCP. Comparar snapshots ajuda a encontrar mudanças causadas por uma única alteração física no OSD. Leituras corretas não comprovam efeitos visuais.

## Construir

Requisitos: Visual Studio 2022 com C++, Windows SDK 10.0.26100.0 e Git. Execute `scripts/bootstrap.ps1` para obter NVAPI oficial fixada e restaurar os pacotes do Windows App SDK (WinUI 3). `scripts/build.ps1 -Test` compila os executáveis Release e executa a suíte nativa. `scripts/package.ps1` gera o instalador Inno Setup (por usuário, assistente claro/escuro conforme o Windows) e o pacote portátil com o runtime autocontido e licenças.

Não são necessárias credenciais. Bibliotecas e origem da logo constam em `THIRD-PARTY-NOTICES.md`.
