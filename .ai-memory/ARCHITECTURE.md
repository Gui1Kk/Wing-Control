# Arquitetura

- C++20, MSVC v143 x64, SDK 26100; MSBuild; runtime estático de C++.
- WinUI 3 (C++/WinRT, Windows App SDK self-contained) na interface: XAML via XamlReader, Mica, ContentDialogs; Win32 só para bandeja, hotkeys, subclass e instância única; WIC para captura PNG do smoke.
- `ProfileStore`: perfis versionados e configuração local JSON, CRUD, import/export e gravação atômica com backup.
- `Hardware`/`NativeHardware`: Windows DisplayConfig, NVAPI oficial, Dxva2/DDC, EDID e consulta ICC.
- `ApplyEngine`: preflight, mapeamentos por identidade, snapshots e transações recuperáveis; watchdog é o mesmo executável em modo auxiliar independente da GUI.
- `WingProbe`: leitura/exportação/comparação; nenhuma escrita em hardware.
- Inno Setup por usuário (payload build/stage); desinstalação preserva os dados em LocalAppData.

SDK NVAPI é dependência de build restaurada pelo bootstrap, fixada em commit oficial. Produto não utiliza inferência nem rede para aplicar perfis.
