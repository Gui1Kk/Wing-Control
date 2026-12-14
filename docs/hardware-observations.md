# Observações físicas — 2026-10-03

Nenhum comando SET do aplicativo foi enviado nesta sequência. O usuário fez as alterações no OSD.

1. Snapshot inicial: 3840×2160/160 Hz, HDR Windows ligado, RGB Full/10 bpc; brilho VCP 0x10 = 50. `probe-baseline.json`.
2. O usuário informou que alterou brilho para 52 e que a imagem estava cinza. A leitura confirmou 0x10 = 52; Windows HDR e NVIDIA permaneceram no mesmo estado. VCP 0x14 mudou de 1 para 2. `probe-brightness52.json`.
3. O usuário restaurou “Display HDR” no OSD e confirmou “imagem normal”. Nova leitura manteve brilho 52, HDR Windows e RGB Full/10 bpc; VCP 0x14 voltou para 1. `probe-hdr-restored.json`.

Há duas alterações físicas nesta sequência; ela não isola a semântica de 0x14. Nenhum mapeamento desse código para HDR ou temperatura de cor foi liberado. Para isso é preciso repetir pares independentes, alterar somente um controle e validar escrita/retorno com confirmação física.

A lista atual de modos apresenta FHD até 160 Hz. FHD 320 exige descoberta e validação do modo duplo. Não foi comprovada a recuperação após essa troca.

DDC é intermitente: houve respostas válidas de capabilities, brilho e contraste, mas também erros de checksum/comando em consultas seguintes. Cada operação depende de nova leitura válida. O perfil ICC SDR padrão não foi encontrado; isso não permite concluir que todos os perfis ICC estão ausentes. A associação HDR existente permanece preservada.

# Catálogo do OSD por foto — 2026-12-14

Fonte: fotos do OSD enviadas pelo usuário. Estado no momento: 3840×2160, 160 Hz, FreeSync/G-Sync indicado no cabeçalho. Nenhum comando foi enviado ao monitor. As fotos registram rótulos e valores exibidos, mas não os códigos VCP.

| Menu | Controle | Valor exibido |
|---|---|---|
| Display | Brilho | 100 |
| Display | Contraste | 50 |
| Display | Equalizador preto | 50 |
| Display | Predefinição | Usuário |
| Display | Proporção de tela | Cheio |
| Display | Nitidez | 60 |
| Display | Modos profissionais | Nativo |
| Cor | Color Temp. | Normal |
| Cor | Gama | 2.2 |
| Cor | Matiz | 50 |
| Cor | Saturação | 50 |
| Cor | Filtro de luz azul | 0 |
| Gaming Setup | FreeSync/G-Sync | Off |
| Gaming Setup | Modo duplo | UHD 160Hz |
| Gaming Setup | Overdrive | Alto |
| Gaming Setup | Assistência de jogo | (submenu) |
| Gaming Setup | MPRT | Off |
| Advanced Settings | HDR | Display HDR |
| Advanced Settings | RGB Light | On |
| Advanced Settings | Escurecimento local | Alto |
| Advanced Settings | KVM | USB OFF |
| Advanced Settings | DDC/CI | On |
| Seleção de entrada | Opções | Auto, Type-C, DP, HDMI2, HDMI1 |
| Sistema | Itens | Idioma (Português), Configuração OSD, Config. de volume, Atualização USB, Reiniciar |

Notas:

- O menu Sistema tem "Atualização USB". Isso indica que a porta USB-B upstream serve ao hub e à atualização de firmware. Firmware continua fora de escopo. Isso reforça a hipótese de que o USB não é um canal de controle do OSD, mas não a prova.
- "DDC/CI On" confirma o pré-requisito.
- Brilho 100 difere da leitura VCP 0x10 = 52 de 2026-10-03. É provável que o usuário tenha mudado o brilho depois; uma nova leitura deve confirmar.
- "FreeSync/G-Sync Off" no Gaming Setup contrasta com o rótulo do cabeçalho. O cabeçalho é provavelmente fixo. O valor efetivo é o do menu.
