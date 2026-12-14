# Pesquisa de backend e limites do hardware

Data da pesquisa: 2026-10-03. Este documento separa documentação oficial, dados de varejo, fotos fornecidas pelo usuário e leituras locais do equipamento. As leituras locais são snapshots, não garantia permanente do monitor.

## Identidade e modos de vídeo

O probe identificou o caminho físico `DISPLAY\\SKG2720\\5&15B6861F&0&UID4355`, EDID fabricante `SKG`, produto `2720`, nome `SFWGFB27160` e sem número de série EDID. A identidade estável do backend usa o caminho de interface mais fabricante/produto, sem incluir timings EDID que podem mudar com o modo do scaler. Snapshot: [probe-baseline.json](probe-baseline.json).

As fotos fornecidas pelo usuário mostram o item OSD “Modo duplo” atualmente em `UHD 160Hz`; também mostram opções de HDR, local dimming, brilho, contraste, temperatura de cor, gamma, saturação, filtro de luz azul, OD, assistência de jogo, MPRT, RGB Light, KVM e seleção de entrada. Isso confirma a existência visual dos itens no OSD, mas não documenta comandos de software.

A página da [Terabyte](https://www.terabyteshop.com.br/produto/38734/monitor-gamer-superframe-wing-27-pol-rgb-dual-mode-4k-ultra-hd-160hz-full-hd-320hz-miniled-freesyncg-sync-hdmidp-sfwgfb-27320-dm?p=680355) anuncia 3840×2160 a 160 Hz e 1920×1080 a 320 Hz, chipset MT9800GWPT e USB-A×2/USB-B upstream. Ela é uma página de varejo, o slug da URL usa `27320-DM` enquanto o título/código mostrado usa `SFWGFB-27160-UHD-PRO`, e não é manual do fabricante. Use somente como referência da família comercial; ela não comprova firmware, menus, EDID/timings do SKU exato nem protocolo de controle.

No snapshot local atual, `EnumDisplaySettingsEx` oferece 3840×2160 até 160 Hz e 1920×1080 até 160 Hz; não oferece FHD/320. Portanto o backend não pode selecionar 320 Hz neste estado. É necessário que o OSD entre em um modo FHD/320 documentado e que o Windows reenumere esse timing antes de uma mudança de resolução poder ser considerada suportada. Não foi encontrado setter documentado para “Modo duplo”.

## DDC/CI e controles OSD

A documentação da [API Low-Level Monitor Configuration da Microsoft](https://learn.microsoft.com/windows/win32/monitor/using-the-low-level-monitor-configuration-functions) descreve MCCS/VCP como interface para consultar capacidades, enumerar valores de VCP não contínuos e então definir um VCP. A Microsoft alerta que muitos monitores implementam MCCS parcialmente e que comandos podem ter comportamento indefinido sem validação física ([SetVCPFeature](https://learn.microsoft.com/en-us/windows/win32/api/lowlevelmonitorconfigurationapi/nf-lowlevelmonitorconfigurationapi-setvcpfeature)). `GetVCPFeatureAndVCPFeatureReply` também especifica que `maximum` é indefinido para recursos não contínuos ([documentação da função](https://learn.microsoft.com/en-us/windows/win32/api/lowlevelmonitorconfigurationapi/nf-lowlevelmonitorconfigurationapi-getvcpfeatureandvcpfeaturereply)).

Uma leitura anterior bem-sucedida gravada em [probe-hdr-restored.json](probe-hdr-restored.json) retornou a string `MStarcmds(01 02 03 07 0C E3 F3)` e uma lista MCCS `vcp(...)`. Isso demonstra que o firmware anuncia comandos e códigos, mas não informa semântica dos comandos MStar nem prova que seus efeitos correspondam aos rótulos do OSD. A Microsoft informa que a API Windows trabalha com VCP MCCS, pode aceitar VCP específicos do fabricante quando documentados, mas não fornece transporte para bytes arbitrários de protocolo ([resposta Microsoft sobre DDC/CI](https://learn.microsoft.com/en-us/answers/questions/210675/communication-protocol-on-ddc-ci)). Não enviar esses bytes ou varrer códigos desconhecidos.

As leituras de capacidades DDC não foram estáveis: houve `MC_CAPS_INVALID_COMMAND` (`3223725449`) e erro de checksum (`3223725451`), enquanto alguns GETs conhecidos continuaram funcionando em algumas execuções. Os valores recentes variaram em legibilidade; uma leitura retornou brilho `0x10=52`, contraste `0x12=50`, preset `0x14=1` e entrada `0x60=0`, mas em outra `0x14` falhou. O valor máximo é deixado como `null` quando a string de capacidades não está legível, pois não é seguro assumir que o VCP seja contínuo. [GetCapabilitiesStringLength](https://learn.microsoft.com/windows/win32/api/lowlevelmonitorconfigurationapi/nf-lowlevelmonitorconfigurationapi-getcapabilitiesstringlength) pode demorar segundos segundo a própria documentação.

Consequências para o produto:

- `0x10` e `0x12` têm semântica MCCS padrão de brilho e contraste, mas a validação física ainda é necessária antes de prometer efeito visual.
- Não mapear `0x14` para um preset de cor neste aplicativo sem confirmar valores e efeito: o valor observado mudou junto com a seleção de HDR no OSD. O máximo não contínuo não é confiável.
- Não mapear `0x60` aos rótulos `Auto`, `Type-C`, `DP`, `HDMI2` e `HDMI1` só pelos números de capability; confirmar enumeração estável e efeito físico primeiro.
- A string não documenta gamma, matiz/saturação, filtro de luz azul, OD, MPRT, assistência de jogo, RGB Light, local dimming, KVM nem os presets internos de HDR. Esses controles ficam pendentes de documentação do fabricante ou mapeamento físico explícito.
- A presença da família `MStarcmds(...)` não autoriza usar comandos MStar: não foi encontrado protocolo oficial público do scaler MT9800GWPT para este monitor.

## HDR do Windows, cor NVIDIA e ICC

O estado Advanced Color/HDR do Windows é uma configuração da saída de vídeo no sistema operacional. O item HDR do OSD escolhe processamento/preset interno do monitor; uma leitura que confirma HDR do Windows não confirma qual modo interno está ativo. A lista do [Terabyte](https://www.terabyteshop.com.br/produto/38734/monitor-gamer-superframe-wing-27-pol-rgb-dual-mode-4k-ultra-hd-160hz-full-hd-320hz-miniled-freesyncg-sync-hdmidp-sfwgfb-27320-dm?p=680355) não documenta a comunicação entre os dois.

O probe local leu NVIDIA `RGB / Full / 10 bpc` e consultou combinações suportadas pelo NVAPI no modo ativo atual. NVAPI é fornecida pelo driver NVIDIA; o [repositório e exemplo oficial](https://github.com/NVIDIA/nvapi/blob/main/Sample_Code/DisplayColorControl/NVHelper.cpp) documentam acesso a essa família de controles. Os resultados são específicos do driver, display e timing atuais, não uma capacidade universal para todo modo.

`ColorProfileGetDisplayDefault` retornou HRESULT `0x80070002` nesta captura. A documentação Microsoft de [ICC profiles com Advanced Color](https://learn.microsoft.com/en-gb/windows/win32/wcs/advanced-color-icc-profiles) diz que, com Advanced Color ativo, consultas ao perfil padrão podem retornar “no profile”, interpretado por convenção como sRGB. Isso não comprova calibração sRGB e não deve ser apresentado como perfil instalado.

## USB e disponibilidade de documentação

A página de varejo cita hub USB-A e conexão USB-B upstream, mas nenhum software HID ou protocolo de controle foi documentado por fonte oficial pública encontrada para este SKU. A enumeração local encontrou cinco interfaces USB compostas e nenhuma identificada como SuperFrame/SFWGFB/SKG; o probe não abriu interfaces e não enviou relatórios. Isso não prova que um upstream conectado nunca exponha outra interface; apenas descreve a enumeração registrada nessa máquina.

## Segurança do caminho CCD

A [documentação oficial de `SetDisplayConfig`](https://learn.microsoft.com/pt-br/windows/win32/api/winuser/nf-winuser-setdisplayconfig) descreve `SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG` como teste de suportabilidade, `SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG` como configuração temporária e `SDC_ALLOW_CHANGES` como permissão para o sistema alterar modos fornecidos. O setter de resolução valida o timing enumerado, recusa caminho clonado, aplica a configuração CCD completa de forma temporária e compara os demais caminhos ativos.

Se o modo aplicado não passar no readback, a recuperação agora valida o snapshot CCD original sem `SDC_ALLOW_CHANGES`, só aplica se a validação passar, consulta novamente `QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS)` e compara **todos** os caminhos e modos ativos — incluindo os adaptadores não selecionados — com o baseline. Só reporta restauração confirmada quando essa comparação completa coincide. Se a validação, aplicação ou nova consulta falhar, o resultado declara explicitamente que a recuperação e o estado dos demais adaptadores permanecem incertos. Essa rota não foi executada fisicamente durante a pesquisa; nenhuma escrita de hardware foi feita.
