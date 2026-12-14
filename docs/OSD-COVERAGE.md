# Cobertura física dos controles cotidianos

Somente valores comprovados por observações independentes e teste guiado podem liberar escrita. A presença do campo na interface não comprova implementação física. A sequência inicial mudou brilho e HDR; não libera uma associação de código para HDR.

| Menu | Controle | Estado de efeito físico pelo software | Observação |
|---|---|---|---|
| Display | Brilho | NÃO VERIFICADO | GET 0x10 confirmou alteração física 50→52; SET/retorno ainda pendentes |
| Display | Contraste | NÃO VERIFICADO | GET 0x12 = 50/100; respostas intermitentes |
| Display | Equalizador preto | NÃO VERIFICADO | Código e escala pendentes |
| Display | Predefinição | NÃO VERIFICADO | Código e enumeração pendentes |
| Display | Proporção de tela | NÃO VERIFICADO | Código e enumeração pendentes |
| Display | Nitidez | NÃO VERIFICADO | Código e escala pendentes |
| Display | Modos profissionais | NÃO VERIFICADO | Código e enumeração pendentes |
| Cor | Temperatura | NÃO VERIFICADO | 0x14 não foi associado com segurança; mudanças também acompanham HDR |
| Cor | Gama | NÃO VERIFICADO | Código e enumeração pendentes |
| Cor | Matiz | NÃO VERIFICADO | Código e escala pendentes |
| Cor | Saturação | NÃO VERIFICADO | Código e escala pendentes |
| Cor | Filtro azul | NÃO VERIFICADO | Código e escala pendentes |
| Gaming | Adaptive Sync | NÃO VERIFICADO | Controle OSD e conflitos pendentes |
| Gaming | Modo duplo | NÃO VERIFICADO | Sem FHD320 no modo atual; protocolo e reenumeração pendentes |
| Gaming | Overdrive | NÃO VERIFICADO | Opção normal comprovada pendente; nível máximo não selecionado automaticamente |
| Gaming | Assistência de jogo | NÃO VERIFICADO | Subopções do menu precisam ser inventariadas |
| Gaming | MPRT | NÃO VERIFICADO | Código, enumeração e conflitos pendentes |
| Avançado | HDR do monitor | NÃO VERIFICADO | Usuário restaurou Display HDR e imagem normal; escrita e associação exata pendentes |
| Avançado | RGB Light | NÃO VERIFICADO | Código e enumeração pendentes |
| Avançado | Escurecimento local | NÃO VERIFICADO | Código, enumeração e conflitos pendentes |
| Avançado | KVM | NÃO VERIFICADO | Ação separada ainda não habilitada; recuperação não comprovada |
| Entrada | Auto/Type-C/DP/HDMI1/HDMI2 | NÃO VERIFICADO | 0x60 retorna 0; ação separada ainda não habilitada |
| Sistema | Idioma | NÃO VERIFICADO | Código e enumeração pendentes |
| Sistema | Posição OSD | NÃO VERIFICADO | Subopções e código pendentes |
| Sistema | Tempo OSD | NÃO VERIFICADO | Código e escala pendentes |
| Sistema | Transparência OSD | NÃO VERIFICADO | Código e escala pendentes |
| Sistema | Volume | NÃO VERIFICADO | Código e escala pendentes |
| Sistema | Mudo | NÃO VERIFICADO | Código e enumeração pendentes |

Firmware e reset de fábrica estão fora do escopo. DDC/CI ligado permanece um pré-requisito.
