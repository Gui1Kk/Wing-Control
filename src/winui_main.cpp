// WingControl WinUI 3 front-end. Hardware/engine logic is unchanged from the Win32 UI; only presentation moved to XAML.
#include "wing/engine.hpp"
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <wincodec.h>
#include <dwmapi.h>
#include <wrl/client.h>
#undef GetCurrentTime
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.h>
#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <microsoft.ui.xaml.window.h>
#include <thread>
#include <atomic>
#include <functional>
#include <algorithm>
#include <sstream>
#include <fstream>
#include <optional>
#include <memory>
#include <chrono>
#include <coroutine>
using namespace wing;
using namespace std::chrono_literals;
using Microsoft::WRL::ComPtr;
namespace wf=winrt::Windows::Foundation;
namespace mux=winrt::Microsoft::UI::Xaml;
namespace muxc=mux::Controls;
namespace mud=winrt::Microsoft::UI::Dispatching;
using winrt::box_value;using winrt::hstring;
namespace {
constexpr UINT WM_TRAY=WM_APP+2;
UINT WM_WINGSHOW=0;
constexpr wchar_t TITLE[]=L"WingControl — Superframe";
struct Control {const char* key;const wchar_t* name;};
const std::vector<Control> controls={
 {"brightness",L"Brilho"},{"contrast",L"Contraste"},{"black_equalizer",L"Equalizador preto"},{"preset",L"Predefinição"},{"aspect_ratio",L"Proporção da tela"},{"sharpness",L"Nitidez"},{"professional_mode",L"Modo profissional"},{"color_temperature",L"Temperatura de cor"},{"gamma",L"Gama"},{"hue",L"Matiz"},{"saturation",L"Saturação"},{"blue_light",L"Filtro de luz azul"},{"adaptive_sync",L"FreeSync / Adaptive Sync"},{"dual_mode",L"Modo duplo"},{"overdrive",L"Overdrive"},{"game_assistance",L"Assistência de jogo"},{"mprt",L"MPRT"},{"hdr_mode",L"HDR do monitor"},{"rgb_light",L"Iluminação RGB"},{"local_dimming",L"Escurecimento local"},{"kvm",L"KVM"},{"input_source",L"Seleção de entrada"},{"language",L"Idioma do OSD"},{"osd_position",L"Posição do OSD"},{"osd_timeout",L"Tempo do OSD"},{"osd_transparency",L"Transparência do OSD"},{"volume",L"Volume"},{"mute",L"Mudo"}};
std::wstring printable(const json&j){if(j.is_null())return L"Manter atual";if(j.is_string())return widen(j.get<std::string>());if(j.is_boolean())return j.get<bool>()?L"Ligado":L"Desligado";return widen(j.dump());}
int number(const json&j,const char*key,int fallback=0){auto i=j.find(key);return i!=j.end()&&i->is_number_integer()?i->get<int>():fallback;}
std::string label(const json&j,const char*key,const char*fallback=""){auto i=j.find(key);return i!=j.end()&&i->is_string()?i->get<std::string>():fallback;}
int parse_int(const std::wstring&s,const char*what){size_t end=0;int v=0;try{v=std::stoi(s,&end);}catch(...){end=0;}if(end==0||end!=s.size())throw std::runtime_error(std::string(what)+": use apenas números inteiros");return v;}
json parse_value(const std::wstring&text){if(text.empty())return nullptr;auto s=narrow(text);try{size_t end=0;int v=std::stoi(s,&end);if(end==s.size())return v;}catch(...){}return s;}
std::wstring hotkey_text(UINT mods,UINT vk){if(!vk)return L"";std::wstring s;if(mods&MOD_CONTROL)s+=L"Ctrl+";if(mods&MOD_ALT)s+=L"Alt+";if(mods&MOD_SHIFT)s+=L"Shift+";wchar_t name[64]{};LONG lp=(LONG)MapVirtualKeyW(vk,MAPVK_VK_TO_VSC)<<16;if(vk>=VK_PRIOR&&vk<=VK_DELETE)lp|=1<<24;if(GetKeyNameTextW(lp,name,64))s+=name;else s+=L"VK "+std::to_wstring(vk);return s;}
std::optional<fs::path> choose_file(HWND owner,bool save,const wchar_t* filter=L"JSON (*.json)\0*.json\0Todos os arquivos\0*.*\0",const wchar_t* ext=L"json"){
 wchar_t path[32768]{};OPENFILENAMEW of{sizeof(of)};of.hwndOwner=owner;of.lpstrFilter=filter;of.lpstrFile=path;of.nMaxFile=32768;of.lpstrDefExt=ext;of.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|(save?OFN_OVERWRITEPROMPT:OFN_FILEMUSTEXIST);if((save?GetSaveFileNameW(&of):GetOpenFileNameW(&of)))return fs::path(path);return std::nullopt;
}
void fit_window(HWND h){MONITORINFO mi{sizeof(mi)};RECT r{};if(!h||!GetWindowRect(h,&r)||!GetMonitorInfoW(MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST),&mi))return;int width=std::min(r.right-r.left,mi.rcWork.right-mi.rcWork.left),height=std::min(r.bottom-r.top,mi.rcWork.bottom-mi.rcWork.top);int x=mi.rcWork.left+(mi.rcWork.right-mi.rcWork.left-width)/2,y=mi.rcWork.top+(mi.rcWork.bottom-mi.rcWork.top-height)/2;SetWindowPos(h,nullptr,x,y,width,height,SWP_NOZORDER|SWP_NOACTIVATE);}
template<class T> T res(const wchar_t*key){return mux::Application::Current().Resources().Lookup(box_value(key)).as<T>();}
template<class T> T el(const mux::FrameworkElement&root,const wchar_t*name){auto o=root.FindName(name);if(!o)throw std::runtime_error("Elemento de interface ausente: "+narrow(name));return o.as<T>();}
muxc::TextBlock text(const std::wstring&t,const wchar_t*style=nullptr){muxc::TextBlock b;b.Text(t);b.TextWrapping(mux::TextWrapping::Wrap);if(style)b.Style(res<mux::Style>(style));return b;}
muxc::TextBox textbox(const std::wstring&header,const std::wstring&value,const std::wstring&placeholder=L""){muxc::TextBox t;t.Header(box_value(header));t.Text(value);t.PlaceholderText(placeholder);return t;}
muxc::ComboBox combo(const std::wstring&header,std::initializer_list<const wchar_t*> items,int selected){muxc::ComboBox c;c.Header(box_value(header));for(auto*s:items)c.Items().Append(box_value(s));c.SelectedIndex(selected);c.MinWidth(150);return c;}
std::wstring combo_text(const muxc::ComboBox&c){auto v=c.SelectedItem();return v?std::wstring(winrt::unbox_value<hstring>(v)):std::wstring();}
muxc::Button button(const std::wstring&t){muxc::Button b;b.Content(box_value(t));return b;}
muxc::StackPanel row(std::initializer_list<mux::UIElement> items,double spacing=8){muxc::StackPanel p;p.Orientation(muxc::Orientation::Horizontal);p.Spacing(spacing);for(auto&i:items)p.Children().Append(i);return p;}
mux::Media::Brush critical(){return res<mux::Media::Brush>(L"SystemFillColorCriticalBrush");}
// Resumes a UI coroutine after a delay without leaving the dispatcher thread.
struct UiDelay{mud::DispatcherQueue q;wf::TimeSpan d;mud::DispatcherQueueTimer t{nullptr};
 bool await_ready()const noexcept{return false;}
 void await_suspend(std::coroutine_handle<> h){t=q.CreateTimer();t.Interval(d);t.IsRepeating(false);t.Tick([h](mud::DispatcherQueueTimer const&s,wf::IInspectable const&){s.Stop();h.resume();});t.Start();}
 void await_resume()const noexcept{}};
void capture_window(HWND h,const fs::path&p){
 DwmFlush();RECT r{};GetWindowRect(h,&r);int w=r.right-r.left,hgt=r.bottom-r.top;if(w<=0||hgt<=0)throw std::runtime_error("Janela sem área para captura");
 BITMAPINFO bi{};bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=w;bi.bmiHeader.biHeight=-hgt;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;bi.bmiHeader.biCompression=BI_RGB;
 HDC screen=GetDC(h),memory=CreateCompatibleDC(screen);void*raw=nullptr;HBITMAP bitmap=CreateDIBSection(screen,&bi,DIB_RGB_COLORS,&raw,nullptr,0);
 if(!screen||!memory||!bitmap||!raw){if(bitmap)DeleteObject(bitmap);if(memory)DeleteDC(memory);if(screen)ReleaseDC(h,screen);throw std::runtime_error("Falha ao criar buffer da captura");}
 auto old=SelectObject(memory,bitmap);bool copied=PrintWindow(h,memory,PW_RENDERFULLCONTENT)!=FALSE;GdiFlush();
 size_t bytes=(size_t)w*hgt*4;std::vector<BYTE>pixels(bytes);if(copied)memcpy(pixels.data(),raw,bytes);SelectObject(memory,old);DeleteObject(bitmap);DeleteDC(memory);ReleaseDC(h,screen);
 if(!copied)throw std::runtime_error("Falha ao capturar a janela de QA");
 bool colored=false;for(size_t i=0;i<pixels.size();i+=4){colored=colored||pixels[i]||pixels[i+1]||pixels[i+2];pixels[i+3]=255;}if(!colored)throw std::runtime_error("Captura inteiramente preta; revisão visual não comprovada");
 BITMAPFILEHEADER fh{};fh.bfType=0x4d42;fh.bfOffBits=sizeof(fh)+sizeof(bi.bmiHeader);fh.bfSize=fh.bfOffBits+(DWORD)pixels.size();std::ofstream out(p,std::ios::binary);out.write((char*)&fh,sizeof(fh));out.write((char*)&bi.bmiHeader,sizeof(bi.bmiHeader));out.write((char*)pixels.data(),pixels.size());if(!out)throw std::runtime_error("Falha ao gravar captura");
}
void export_png(const fs::path&bmp){
 ComPtr<IWICImagingFactory> f;ComPtr<IWICBitmapDecoder>d;ComPtr<IWICBitmapFrameDecode>src;ComPtr<IWICStream>s;ComPtr<IWICBitmapEncoder>e;ComPtr<IWICBitmapFrameEncode>frame;ComPtr<IPropertyBag2>props;fs::path output=bmp;output.replace_extension(L"png");
 auto checked=[](HRESULT hr){if(FAILED(hr))throw std::runtime_error("Falha ao exportar captura PNG: "+std::to_string(hr));};
 checked(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&f)));checked(f->CreateDecoderFromFilename(bmp.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnLoad,&d));checked(d->GetFrame(0,&src));checked(f->CreateStream(&s));checked(s->InitializeFromFilename(output.c_str(),GENERIC_WRITE));checked(f->CreateEncoder(GUID_ContainerFormatPng,nullptr,&e));checked(e->Initialize(s.Get(),WICBitmapEncoderNoCache));checked(e->CreateNewFrame(&frame,&props));checked(frame->Initialize(props.Get()));checked(frame->WriteSource(src.Get(),nullptr));checked(frame->Commit());checked(e->Commit());
}

constexpr wchar_t MAIN_XAML[]=LR"X(<Grid xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">
 <Grid.RowDefinitions><RowDefinition Height="48"/><RowDefinition Height="*"/></Grid.RowDefinitions>
 <Grid x:Name="TitleBar" Padding="16,0,150,0" Background="Transparent">
  <StackPanel Orientation="Horizontal" Spacing="12" VerticalAlignment="Center">
   <Border Background="White" CornerRadius="4" Padding="6,3"><Image x:Name="Logo" Height="18"/></Border>
   <TextBlock Text="WingControl" Style="{StaticResource BodyStrongTextBlockStyle}" VerticalAlignment="Center"/>
   <TextBlock Text="Seus perfis. Seu monitor. Um clique." Style="{StaticResource CaptionTextBlockStyle}" Foreground="{ThemeResource TextFillColorSecondaryBrush}" VerticalAlignment="Center"/>
  </StackPanel>
 </Grid>
 <Grid Grid.Row="1">
  <Grid.ColumnDefinitions><ColumnDefinition Width="320"/><ColumnDefinition Width="*"/></Grid.ColumnDefinitions>
  <Grid Padding="12,4,12,16" RowSpacing="8">
   <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
   <AutoSuggestBox x:Name="Search" PlaceholderText="Buscar perfil" QueryIcon="Find"/>
   <ListView x:Name="Profiles" Grid.Row="1" SelectionMode="Single"/>
   <CommandBar Grid.Row="2" DefaultLabelPosition="Collapsed" HorizontalAlignment="Left" IsDynamicOverflowEnabled="False" OverflowButtonVisibility="Collapsed" Background="Transparent">
    <AppBarButton Width="56" x:Name="New" Icon="Add" Label="Criar" ToolTipService.ToolTip="Criar perfil"/>
    <AppBarButton Width="56" x:Name="Edit" Icon="Edit" Label="Editar" ToolTipService.ToolTip="Editar perfil"/>
    <AppBarButton Width="56" x:Name="Dup" Icon="Copy" Label="Duplicar" ToolTipService.ToolTip="Duplicar perfil"/>
    <AppBarButton Width="56" x:Name="Capture" Icon="Camera" Label="Capturar" ToolTipService.ToolTip="Criar perfil a partir da configuração atual"/>
    <AppBarButton Width="56" x:Name="Delete" Icon="Delete" Label="Excluir" ToolTipService.ToolTip="Excluir perfil"/>
   </CommandBar>
   <Button x:Name="Apply" Grid.Row="3" Style="{StaticResource AccentButtonStyle}" HorizontalAlignment="Stretch" Height="40" Content="Aplicar perfil"/>
  </Grid>
  <Grid Grid.Column="1" Padding="20,16,20,12" RowSpacing="12" Background="{ThemeResource LayerFillColorDefaultBrush}" BorderBrush="{ThemeResource CardStrokeColorDefaultBrush}" BorderThickness="1,1,0,0" CornerRadius="8,0,0,0">
   <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
   <Grid ColumnSpacing="8">
    <Grid.ColumnDefinitions><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
    <ComboBox x:Name="Monitors" HorizontalAlignment="Stretch" PlaceholderText="Lendo monitores…"/>
    <Button x:Name="Refresh" Grid.Column="1"><StackPanel Orientation="Horizontal" Spacing="8"><SymbolIcon Symbol="Refresh"/><TextBlock Text="Atualizar"/></StackPanel></Button>
    <Button x:Name="Auto" Grid.Column="2" Content="Automação: desligada"/>
   </Grid>
   <InfoBar x:Name="Status" Grid.Row="1" IsOpen="True" IsClosable="False" Message="Lendo configurações do monitor…"/>
   <Grid x:Name="ConfirmPanel" Grid.Row="2" Visibility="Collapsed" Padding="16,12" CornerRadius="8" ColumnSpacing="12" Background="{ThemeResource SystemFillColorCautionBackgroundBrush}">
    <Grid.ColumnDefinitions><ColumnDefinition Width="*"/><ColumnDefinition Width="Auto"/><ColumnDefinition Width="Auto"/></Grid.ColumnDefinitions>
    <StackPanel Spacing="6" VerticalAlignment="Center"><TextBlock x:Name="ConfirmText" Style="{StaticResource BodyStrongTextBlockStyle}" TextWrapping="Wrap"/><ProgressBar x:Name="ConfirmProgress" Maximum="20"/></StackPanel>
    <Button x:Name="Confirm" Grid.Column="1" Style="{StaticResource AccentButtonStyle}" Content="Confirmar"/>
    <Button x:Name="Revert" Grid.Column="2" Content="Reverter"/>
   </Grid>
   <ScrollViewer Grid.Row="3">
    <Grid ColumnSpacing="12">
     <Grid.ColumnDefinitions><ColumnDefinition Width="*"/><ColumnDefinition Width="*"/></Grid.ColumnDefinitions>
     <Border VerticalAlignment="Top" Padding="16" CornerRadius="8" BorderThickness="1" Background="{ThemeResource CardBackgroundFillColorDefaultBrush}" BorderBrush="{ThemeResource CardStrokeColorDefaultBrush}">
      <StackPanel Spacing="8"><TextBlock Text="Estado lido do monitor" Style="{StaticResource SubtitleTextBlockStyle}"/><TextBlock x:Name="MonitorText" TextWrapping="Wrap" IsTextSelectionEnabled="True" LineHeight="22"/></StackPanel>
     </Border>
     <Border Grid.Column="1" VerticalAlignment="Top" Padding="16" CornerRadius="8" BorderThickness="1" Background="{ThemeResource CardBackgroundFillColorDefaultBrush}" BorderBrush="{ThemeResource CardStrokeColorDefaultBrush}">
      <StackPanel Spacing="8"><TextBlock x:Name="ProfileTitle" Text="Solicitado pelo perfil" Style="{StaticResource SubtitleTextBlockStyle}" TextWrapping="Wrap"/><TextBlock x:Name="ProfileText" TextWrapping="Wrap" IsTextSelectionEnabled="True" LineHeight="22"/></StackPanel>
     </Border>
    </Grid>
   </ScrollViewer>
   <CommandBar Grid.Row="4" DefaultLabelPosition="Right" HorizontalAlignment="Left" Background="Transparent">
    <AppBarButton x:Name="Map" Icon="Map" Label="Mapear OSD"/>
    <AppBarButton x:Name="Rules" Icon="List" Label="Regras de jogos"/>
    <AppBarButton x:Name="Import" Icon="Import" Label="Importar"/>
    <AppBarButton x:Name="Export" Icon="Upload" Label="Exportar"/>
    <AppBarButton x:Name="Diag" Icon="Document" Label="Diagnóstico"/>
    <AppBarButton x:Name="Folder" Icon="Folder" Label="Arquivos"/>
   </CommandBar>
  </Grid>
 </Grid>
</Grid>)X";

struct WorkerResult {std::string kind;json data;ApplyResult apply;Outcome outcome;std::string error;};
struct Wing;
Wing* app=nullptr;
struct ModalScope{int&d;explicit ModalScope(int&v):d(v){++d;}~ModalScope(){--d;}};
LRESULT CALLBACK Subclass(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);

struct Wing {
 fs::path root,smoke_output;ProfileStore store;NativeHardware hardware;ApplyEngine engine;
 HWND hwnd=nullptr;mux::Window window{nullptr};mux::FrameworkElement ui{nullptr};mud::DispatcherQueue queue{nullptr};mud::DispatcherQueueTimer timer{nullptr};
 muxc::ListView list{nullptr};muxc::AutoSuggestBox search{nullptr};muxc::ComboBox monitors{nullptr};muxc::InfoBar status{nullptr};
 muxc::TextBlock monitorText{nullptr},profileText{nullptr},profileTitle{nullptr},confirmText{nullptr};muxc::ProgressBar confirmProgress{nullptr};mux::FrameworkElement confirmPanel{nullptr};muxc::Button autoButton{nullptr},confirmButton{nullptr},revertButton{nullptr};
 bool suspended=false,exit_requested=false,recovery_pending=false,restore_failed=false,exiting=false,updating_list=false,pending_manual=false,mapping_capture_read=false;int modal_depth=0,smoke_exit=0;
 std::vector<std::string> visible;json report=json::object();json mappings=json{{"schema_version",1},{"monitors",json::object()}};
 std::atomic<bool>busy=false;std::jthread worker;std::string selected_id,pending_transaction,automatic_id;json auto_snapshot;ULONGLONG pending_started=0;
 Wing(fs::path p):root(std::move(p)),store(root),engine(hardware,root){store.load();try{if(fs::exists(root/L"mappings.json"))mappings=read_json(root/L"mappings.json");}catch(...){log_event(root,"invalid_mapping",json::object());}if(fs::exists(root/L"automation-session.json")){auto saved=read_json(root/L"automation-session.json");if(saved.value("active",false)){auto_snapshot=saved.at("snapshot");suspended=true;recovery_pending=true;}}if(fs::exists(root/L"apply_journal.json")){auto journal=read_json(root/L"apply_journal.json");auto journalStatus=journal.value("status","");if(journalStatus=="applying"||journalStatus=="pending"||journalStatus=="rolling_back"||journalStatus=="rollback_failed"){pending_transaction=journal.at("transaction_id").get<std::string>();pending_started=0;suspended=true;}}}
 Profile* selected(){return store.find(selected_id);}
 std::string monitor_id()const{int i=monitors?monitors.SelectedIndex():-1;if(report.contains("monitors")&&i>=0&&i<(int)report["monitors"].size())return report["monitors"][i].value("id","");return {};}
 json current_monitor()const{auto id=monitor_id();if(report.contains("monitors"))for(const auto&m:report["monitors"])if(m.value("id","")==id)return m;return json::object();}
 void set_status(const std::wstring&t,muxc::InfoBarSeverity s=muxc::InfoBarSeverity::Informational){if(!status)return;status.Message(t);status.Severity(s);status.IsOpen(true);}
 void warn(const std::string&t){set_status(widen(t),muxc::InfoBarSeverity::Warning);}
 void report_exception(){try{throw;}catch(const std::exception&e){set_status(widen(e.what()),muxc::InfoBarSeverity::Error);}catch(const winrt::hresult_error&e){set_status(std::wstring(e.message()),muxc::InfoBarSeverity::Error);}catch(...){set_status(L"Falha inesperada na interface.",muxc::InfoBarSeverity::Error);}}
 template<class F> void guarded(F&&f){try{f();}catch(...){report_exception();}}
 void update_auto_label(){bool active=store.config().value("automation",false);autoButton.Content(box_value(active?(suspended?L"Retomar automação":L"Automação: ligada"):L"Automação: desligada"));}
 void pending_ui(bool confirm,bool revert){confirmPanel.Visibility(confirm||revert?mux::Visibility::Visible:mux::Visibility::Collapsed);confirmButton.Visibility(confirm?mux::Visibility::Visible:mux::Visibility::Collapsed);revertButton.Visibility(revert?mux::Visibility::Visible:mux::Visibility::Collapsed);confirmProgress.Visibility(confirm?mux::Visibility::Visible:mux::Visibility::Collapsed);if(!confirm)confirmText.Text(L"Transação pendente: reverta para restaurar o estado anterior.");}
 void show(){window.Activate();ShowWindow(hwnd,SW_SHOW);SetForegroundWindow(hwnd);}
 muxc::ListViewItem make_item(const Profile&p){
  auto disp=p.desired.value("display",json::object());std::wstring sub=L"Configuração personalizada";
  if(disp.contains("width")&&!disp["width"].is_null()){int den=number(disp,"refresh_den",1);std::wostringstream o;o<<number(disp,"width")<<L" × "<<number(disp,"height");if(disp.contains("refresh_num")&&!disp["refresh_num"].is_null())o<<L" · "<<(den?number(disp,"refresh_num")/den:0)<<L" Hz";sub=o.str();}
  if(p.hotkey_vk)sub+=L" · "+hotkey_text(p.hotkey_mods,p.hotkey_vk);
  muxc::StackPanel sp;sp.Padding(mux::Thickness{0,8,0,8});sp.Spacing(2);sp.Children().Append(text(widen(p.name),L"BodyStrongTextBlockStyle"));auto s=text(sub,L"CaptionTextBlockStyle");s.Foreground(res<mux::Media::Brush>(L"TextFillColorSecondaryBrush"));sp.Children().Append(s);
  muxc::ListViewItem item;item.Content(sp);return item;
 }
 void refresh_list(){
  std::string keep=selected_id;std::wstring q(search.Text());std::transform(q.begin(),q.end(),q.begin(),towlower);
  updating_list=true;list.Items().Clear();visible.clear();
  for(auto&p:store.profiles()){auto lower=widen(p.name);std::transform(lower.begin(),lower.end(),lower.begin(),towlower);if(!q.empty()&&lower.find(q)==std::wstring::npos)continue;visible.push_back(p.id);list.Items().Append(make_item(p));}
  int chosen=0;auto it=std::find(visible.begin(),visible.end(),keep);if(it!=visible.end())chosen=(int)(it-visible.begin());
  if(!visible.empty()){list.SelectedIndex(chosen);selected_id=visible[chosen];}else selected_id.clear();
  updating_list=false;update_detail();register_keys();
 }
 void update_detail(){
  std::wostringstream b;auto m=current_monitor();
  if(!m.empty()){
   auto d=m.value("display",json::object());
   b<<widen(label(m,"name","Monitor"))<<L"\n"<<number(d,"width")<<L" × "<<number(d,"height")<<L"  ·  ";int den=number(d,"refresh_den",1);
   b<<(den?double(number(d,"refresh_num"))/den:0)<<L" Hz\nHDR Windows: "<<printable(d.value("hdr",json()))<<L"\n";
   auto n=m.value("nvidia",json::object());
   if(n.value("status","")=="ok")b<<L"Cor: "<<printable(n.value("bpc",json()))<<L" bits · "<<printable(n.value("format",json()))<<L" · "<<printable(n.value("range",json()))<<L"\n";
   else b<<L"Cor NVIDIA: leitura indisponível\n";
   auto v=m.value("vcp",json::object());
   for(auto [key,name]:std::vector<std::pair<const char*,const wchar_t*>>{{"10",L"Brilho"},{"12",L"Contraste"}}){if(v.contains(key)&&v[key].value("readable",false))b<<name<<L": "<<printable(v[key].value("current",json()))<<L"\n";}
  }else b<<L"Nenhum monitor lido ainda.";
  monitorText.Text(b.str());
  std::wostringstream o;
  if(auto*p=selected()){
   profileTitle.Text(L"Solicitado pelo perfil: "+widen(p->name));
   if(p->monitor_id.empty())o<<L"Destino: selecione o monitor acima antes de aplicar.\n";
   auto d=p->desired.value("display",json::object());
   if(d.is_object()){
    if(d.contains("width")&&!d["width"].is_null())o<<L"Resolução: "<<printable(d["width"])<<L" × "<<printable(d.value("height",json()))<<L"\n";
    if(d.contains("refresh_num")&&!d["refresh_num"].is_null()){int den=number(d,"refresh_den",1);o<<L"Frequência: "<<(den?double(d["refresh_num"].get<int>())/den:0)<<L" Hz\n";}
    o<<L"HDR Windows: "<<printable(d.value("hdr",json()))<<L"\n";
   }
   auto n=p->desired.value("nvidia",json::object());
   if(n.is_object())o<<L"Profundidade: "<<printable(n.value("bpc",json()))<<L"\nFormato: "<<printable(n.value("format",json()))<<L"\nFaixa: "<<printable(n.value("range",json()))<<L"\n";
   o<<L"\nControles do monitor\n";
   auto values=p->desired.value("monitor",json::object());if(!values.is_object())values=json::object();
   auto map=mappings.value("monitors",json::object()).value(m.value("id",""),json::object());
   bool any=false;
   for(auto&c:controls){json val=values.value(c.key,json());if(val.is_null())continue;any=true;bool checked=map.contains(c.key)&&map[c.key].value("validated",false);o<<L"  "<<c.name<<L": "<<printable(val)<<(checked?L"  [mapeado]":L"  [pendente]")<<L"\n";}
   if(!any)o<<L"Todos os ajustes preservam o valor atual.\n";
   o<<L"\n“Manter atual” preserva a configuração do equipamento.\nSó configurações comprovadas podem ser aplicadas.";
  }else profileTitle.Text(L"Solicitado pelo perfil");
  profileText.Text(o.str());
 }
 void register_keys(){for(int i=0;i<4096;++i)UnregisterHotKey(hwnd,1000+i);int i=0;for(const auto&p:store.profiles()){if(i>=4096)break;if(p.hotkey_vk&&!RegisterHotKey(hwnd,1000+i,p.hotkey_mods|MOD_NOREPEAT,p.hotkey_vk))log_event(root,"hotkey_unavailable",{{"profile",p.id}});++i;}}
 void start(std::string kind,std::function<WorkerResult()> fn){
  if(busy.exchange(true))return;
  set_status(L"Aguarde… operação em andamento.");
  if(worker.joinable())worker.join();
  worker=std::jthread([this,kind,fn]{
   CoInitializeEx(nullptr,COINIT_MULTITHREADED);
   auto r=std::make_shared<WorkerResult>();r->kind=kind;
   try{*r=fn();r->kind=kind;}catch(const std::exception&e){r->error=e.what();}catch(...){r->error="Falha inesperada na operação.";}
   CoUninitialize();
   if(!queue.TryEnqueue([this,r]{guarded([&]{finish(*r);});}))busy=false;
  });
 }
 void probe(){start("probe",[this]{WorkerResult r;r.data=hardware.probe();atomic_json(root/L"diagnostics"/L"latest.json",r.data);return r;});}
 void apply_profile(Profile p,bool automatic=false){
  if(busy||modal_depth||!pending_transaction.empty())return;
  if(automatic&&!auto_snapshot.empty()&&auto_snapshot.value("monitor_id","")!=p.monitor_id){suspended=true;set_status(L"Automação suspensa: a sessão não pode trocar de monitor sem um novo snapshot.",muxc::InfoBarSeverity::Warning);return;}
  if(p.monitor_id.empty()){
   if(automatic){suspended=true;set_status(L"Valide manualmente o perfil antes de usar a automação.",muxc::InfoBarSeverity::Warning);return;}
   p.monitor_id=monitor_id();
   if(p.monitor_id.empty()){warn("Nenhum monitor físico selecionado.");return;}
   store.update(p);refresh_list();
  }
  if(!automatic){suspended=true;automatic_id.clear();restore_failed=false;update_auto_label();}
  bool captureBaseline=automatic&&auto_snapshot.empty();
  start(automatic?"auto_apply":"apply",[this,p,automatic,captureBaseline]{
   WorkerResult r;
   r.data["profile_id"]=p.id;r.data["manual_selection"]=!automatic;
   if(captureBaseline){r.data["baseline"]=engine.capture_snapshot(p.monitor_id);if(!r.data["baseline"].value("ok",false)||!r.data["baseline"].value("complete",false)){r.apply.message="A automação precisa de um snapshot completo e recuperável antes de alterar o monitor.";r.apply.details=r.data["baseline"];return r;}}
   if(captureBaseline)atomic_json(root/L"automation-session.json",{{"active",true},{"snapshot",r.data["baseline"]}});
   try{r.apply=engine.apply(p,automatic);}catch(const std::exception&e){r.apply.message=std::string("Falha na aplicação: ")+e.what();try{auto journal=read_json(root/L"apply_journal.json");r.apply.transaction_id=journal.value("transaction_id","");}catch(...){}}
   return r;
  });
 }
 bool commit_manual_selection(){pending_manual=false;try{if(!auto_snapshot.empty())atomic_json(root/L"automation-session.json",{{"active",false},{"reason","manual_selection"}});auto_snapshot=json();automatic_id.clear();restore_failed=false;return true;}catch(const std::exception&e){restore_failed=true;exit_requested=false;suspended=true;warn(std::string("Perfil aplicado, mas não foi possível encerrar a sessão automática no disco. O snapshot foi preservado para recuperação: ")+e.what());return false;}}
 void finish(WorkerResult&r){
  struct BusyReset {std::atomic<bool>&b;bool armed=true;~BusyReset(){if(armed)b=false;}} reset{busy};
  if(!r.error.empty()){
   exit_requested=false;suspended=true;if(r.kind=="restore"||r.kind=="revert"||r.kind=="confirm")restore_failed=true;set_status(L"Falha: "+widen(r.error),muxc::InfoBarSeverity::Error);
  }else if(r.kind=="probe"){
   auto old=monitor_id();report=r.data;monitors.Items().Clear();
   int index=0,chosen=0;
   if(report.contains("monitors"))for(auto&m:report["monitors"]){monitors.Items().Append(box_value(widen(label(m,"name","Monitor"))));if(m.value("id","")==old)chosen=index;++index;}
   if(index)monitors.SelectedIndex(chosen);
   update_detail();set_status(index?L"Leitura concluída. Ajustes pendentes precisam de mapeamento físico.":L"Nenhum monitor físico detectado.",index?muxc::InfoBarSeverity::Success:muxc::InfoBarSeverity::Warning);
  }else if(r.kind=="apply"||r.kind=="auto_apply"){
   bool automatic=r.kind=="auto_apply";
   if(automatic&&r.data.contains("baseline")&&r.data["baseline"].value("ok",false)&&r.data["baseline"].value("complete",false))auto_snapshot=r.data["baseline"];
   if(!r.apply.ok){
    suspended=true;automatic_id.clear();try{auto journal=read_json(root/L"apply_journal.json");auto state=journal.value("status","");if(state=="applying"||state=="pending"||state=="rollback_failed"||state=="rolling_back"){pending_transaction=journal.value("transaction_id","");pending_started=0;pending_ui(false,true);}}catch(...){}
    set_status(L"Perfil não aplicado: "+widen(r.apply.message),muxc::InfoBarSeverity::Warning);
   }else{
    if(automatic){automatic_id=r.data.value("profile_id","");if(r.data.contains("baseline"))auto_snapshot=r.data["baseline"];}
    pending_transaction=r.apply.transaction_id;pending_manual=r.data.value("manual_selection",false);pending_started=GetTickCount64();
    if(r.apply.confirmation_required){pending_ui(true,true);confirmText.Text(L"Confira a imagem e confirme em até 20 s");confirmProgress.Value(20);set_status(L"Confira a imagem e confirme em até 20 segundos.",muxc::InfoBarSeverity::Warning);}
    else{pending_transaction.clear();bool sessionSaved=!pending_manual||commit_manual_selection();set_status(sessionSaved?L"Perfil aplicado e leituras verificadas.":L"Perfil aplicado; falha de persistência da sessão. Snapshot preservado.",sessionSaved?muxc::InfoBarSeverity::Success:muxc::InfoBarSeverity::Warning);}
   }
  }else{
   set_status(widen(r.outcome.message),r.outcome.ok?muxc::InfoBarSeverity::Success:muxc::InfoBarSeverity::Warning);
   if(r.kind=="restore"){
    if(r.outcome.ok){try{atomic_json(root/L"automation-session.json",{{"active",false},{"reason","restored"}});auto_snapshot=json();automatic_id.clear();restore_failed=false;}catch(const std::exception&e){restore_failed=true;exit_requested=false;suspended=true;warn(std::string("Estado restaurado, mas o registro não foi salvo. A sessão foi suspensa: ")+e.what());}}
    else{restore_failed=true;exit_requested=false;suspended=true;}
   }else{
    if(!r.outcome.ok){exit_requested=false;suspended=true;}
    if(r.kind=="revert")automatic_id.clear();
    bool terminal=r.outcome.ok;try{auto j=read_json(root/L"apply_journal.json");if(j.value("transaction_id","")==pending_transaction){auto st=j.value("status","");terminal=terminal||st=="rolled_back"||st=="committed"||st=="confirmed";}}catch(...){}
    if(terminal){bool sessionSaved=true;if(r.kind=="confirm"&&r.outcome.ok&&pending_manual)sessionSaved=commit_manual_selection();pending_manual=false;pending_transaction.clear();restore_failed=!sessionSaved;pending_ui(false,false);}else{restore_failed=true;pending_ui(false,true);}
   }
  }
  update_auto_label();
  if(fs::exists(root/L"mappings.json"))mappings=read_json(root/L"mappings.json");update_detail();busy=false;reset.armed=false;
  if(exit_requested)request_exit();
 }
 void quit(){exiting=true;if(timer)timer.Stop();for(int i=0;i<4096;++i)UnregisterHotKey(hwnd,1000+i);NOTIFYICONDATAW ni{sizeof(ni)};ni.hWnd=hwnd;ni.uID=1;Shell_NotifyIconW(NIM_DELETE,&ni);mux::Application::Current().Exit();}
 void request_exit(){exit_requested=true;suspended=true;if(modal_depth){set_status(L"Feche a janela de edição para concluir o encerramento.",muxc::InfoBarSeverity::Warning);return;}if(busy)return;if(!pending_transaction.empty()){auto tx=pending_transaction;start("revert",[this,tx]{WorkerResult r;r.outcome=engine.revert(tx);return r;});return;}if(!auto_snapshot.empty()){auto snap=auto_snapshot;start("restore",[this,snap]{WorkerResult r;r.outcome=engine.restore_snapshot(snap);return r;});return;}quit();}
 void tray(){HMENU menu=CreatePopupMenu();AppendMenuW(menu,MF_STRING,1,L"Abrir WingControl");AppendMenuW(menu,MF_SEPARATOR,0,nullptr);int i=0;for(const auto&p:store.profiles()){if(i>=2000)break;AppendMenuW(menu,MF_STRING,3000+i,widen(p.name).c_str());++i;}AppendMenuW(menu,MF_SEPARATOR,0,nullptr);AppendMenuW(menu,MF_STRING,2,L"Sair");POINT pt{};GetCursorPos(&pt);SetForegroundWindow(hwnd);int cmd=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,pt.x,pt.y,0,hwnd,nullptr);DestroyMenu(menu);if(cmd==1)show();else if(cmd==2)request_exit();else if(cmd>=3000&&cmd-3000<(int)store.profiles().size())apply_profile(store.profiles()[cmd-3000]);}
 void tick(){
  if(modal_depth)return;
  if(exit_requested&&!busy){request_exit();return;}
  if(!pending_transaction.empty()&&pending_started){long long left=20-(long long)((GetTickCount64()-pending_started)/1000);left=std::max(0LL,left);confirmText.Text(L"Confira a imagem e confirme em até "+std::to_wstring(left)+L" s");confirmProgress.Value((double)left);}
  if(!pending_transaction.empty()&&GetTickCount64()-pending_started>20000&&!busy&&!restore_failed){auto tx=pending_transaction;start("revert",[this,tx]{WorkerResult r;r.outcome=engine.revert(tx);return r;});}
  if(!smoke_output.empty())return;
  if(recovery_pending&&!busy){recovery_pending=false;auto snap=auto_snapshot;start("restore",[this,snap]{WorkerResult r;r.outcome=engine.restore_snapshot(snap);return r;});return;}
  if(!store.config().value("automation",false)&&!auto_snapshot.empty()&&!busy&&!restore_failed){auto snap=auto_snapshot;start("restore",[this,snap]{WorkerResult r;r.outcome=engine.restore_snapshot(snap);return r;});return;}
  if(!store.config().value("automation",false)||suspended||busy||!pending_transaction.empty())return;
  std::string chosen;try{auto valid=json::array();for(const auto&r:store.config().value("rules",json::array()))if(store.find(r.value("profile_id","")))valid.push_back(r);chosen=select_rule(valid,running_executables());}catch(const std::exception&e){suspended=true;set_status(L"Automação suspensa: falha ao consultar jogos. "+widen(e.what()),muxc::InfoBarSeverity::Warning);return;}if(chosen==automatic_id)return;
  if(chosen.empty()){if(!auto_snapshot.empty()){auto snap=auto_snapshot;start("restore",[this,snap]{WorkerResult r;r.outcome=engine.restore_snapshot(snap);return r;});}automatic_id.clear();}
  else if(auto*p=store.find(chosen)){apply_profile(*p,true);}
 }
 bool can(bool allowPending=false)const{return !busy&&!modal_depth&&(allowPending||pending_transaction.empty());}
 void cmd(std::function<void()> f,bool allowPending=false){if(!can(allowPending))return;guarded(f);}
 winrt::fire_and_forget acmd(wf::IAsyncAction(Wing::*f)()){if(!can())co_return;try{co_await (this->*f)();}catch(...){report_exception();}}
 muxc::ContentDialog dialog(const std::wstring&title,const mux::UIElement&content,const std::wstring&primary,const std::wstring&close,double maxWidth=548){
  muxc::ContentDialog d;d.XamlRoot(ui.XamlRoot());d.Style(res<mux::Style>(L"DefaultContentDialogStyle"));d.Title(box_value(title));d.Content(content);
  if(!primary.empty()){d.PrimaryButtonText(primary);d.DefaultButton(muxc::ContentDialogButton::Primary);}d.CloseButtonText(close);
  if(maxWidth>548)d.Resources().Insert(box_value(L"ContentDialogMaxWidth"),box_value(maxWidth));return d;
 }
 wf::IAsyncOperation<wf::IInspectable> prompt(std::wstring title,std::wstring value){
  ModalScope scope(modal_depth);auto box=textbox(L"",value);box.SelectAll();auto d=dialog(title,box,L"OK",L"Cancelar");
  auto result=co_await d.ShowAsync();if(result!=muxc::ContentDialogResult::Primary)co_return nullptr;co_return box_value(box.Text());
 }
 wf::IAsyncAction cmd_new(){auto n=co_await prompt(L"Novo perfil",L"Meu perfil");if(!n)co_return;auto&p=store.add(narrow(std::wstring(winrt::unbox_value<hstring>(n))),json::object(),monitor_id());selected_id=p.id;refresh_list();co_await editor();}
 wf::IAsyncAction cmd_capture(){auto m=current_monitor();if(m.empty())throw std::runtime_error("Aguarde a leitura do monitor.");auto n=co_await prompt(L"Perfil da configuração atual",L"Configuração atual");if(!n)co_return;auto&p=store.add(narrow(std::wstring(winrt::unbox_value<hstring>(n))),captured_settings(m),m.value("id",""));selected_id=p.id;refresh_list();}
 wf::IAsyncAction cmd_delete(){auto*p=selected();if(!p)co_return;std::string id=p->id;ModalScope scope(modal_depth);auto d=dialog(L"Excluir perfil?",text(L"“"+widen(p->name)+L"” será removido. Esta ação não pode ser desfeita."),L"Excluir",L"Cancelar");if(co_await d.ShowAsync()==muxc::ContentDialogResult::Primary){store.erase(id);refresh_list();}}
 wf::IAsyncAction editor(){
  if(busy)co_return;auto*cur=selected();if(!cur)co_return;
  ModalScope scope(modal_depth);Profile p=*cur;bool saved=false;UINT mods=p.hotkey_mods,vk=p.hotkey_vk;
  auto d0=p.desired.value("display",json::object());auto n0=p.desired.value("nvidia",json::object());auto v0=p.desired.value("monitor",json::object());if(!v0.is_object())v0=json::object();
  auto num=[&](const char*k){if(!d0.contains(k)||!d0[k].is_number())return std::wstring();auto value=std::to_wstring(d0[k].get<int>());if(std::string(k)=="refresh_num"&&d0.contains("refresh_den")&&d0["refresh_den"].is_number()&&d0["refresh_den"].get<int>()!=1)value+=L"/"+std::to_wstring(d0["refresh_den"].get<int>());return value;};
  auto name=textbox(L"Nome",widen(p.name));
  auto width=textbox(L"Largura",num("width"),L"Manter");auto height=textbox(L"Altura",num("height"),L"Manter");auto rate=textbox(L"Frequência (Hz)",num("refresh_num"),L"ex.: 160 ou 60000/1001");width.Width(110);height.Width(110);rate.Width(200);
  int bit=n0.contains("bpc")&&n0["bpc"].is_number()?n0["bpc"].get<int>():0;
  auto hdr=combo(L"HDR do Windows",{L"Manter atual",L"Desligado",L"Ligado"},d0.value("hdr",json()).is_null()?0:d0["hdr"].get<bool>()?2:1);
  auto bpc=combo(L"Profundidade (bits)",{L"Manter atual",L"6",L"8",L"10",L"12",L"16"},bit==6?1:bit==8?2:bit==10?3:bit==12?4:bit==16?5:0);
  std::string f0=n0.value("format",json()).is_string()?n0["format"].get<std::string>():"";
  auto format=combo(L"Formato",{L"Manter atual",L"RGB",L"YUV444",L"YUV422",L"YUV420"},f0=="RGB"?1:f0=="YUV444"?2:f0=="YUV422"?3:f0=="YUV420"?4:0);
  auto r0=n0.value("range",json());auto range=combo(L"Faixa",{L"Manter atual",L"Full",L"Limited"},r0=="Full"?1:r0=="Limited"?2:0);
  auto hk=textbox(L"Atalho global",hotkey_text(mods,vk),L"Clique e pressione a combinação; Backspace limpa");hk.IsReadOnly(true);hk.Width(320);
  hk.PreviewKeyDown([&](wf::IInspectable const&,mux::Input::KeyRoutedEventArgs const&a){UINT k=(UINT)a.Key();if(k==VK_TAB||k==VK_ESCAPE||k==VK_RETURN)return;a.Handled(true);if(k==VK_BACK||k==VK_DELETE){mods=vk=0;}else if(k==VK_CONTROL||k==VK_SHIFT||k==VK_MENU||k==VK_LWIN||k==VK_RWIN||k==VK_LCONTROL||k==VK_RCONTROL||k==VK_LSHIFT||k==VK_RSHIFT||k==VK_LMENU||k==VK_RMENU)return;else{mods=0;if(GetKeyState(VK_CONTROL)<0)mods|=MOD_CONTROL;if(GetKeyState(VK_MENU)<0)mods|=MOD_ALT;if(GetKeyState(VK_SHIFT)<0)mods|=MOD_SHIFT;vk=k;}hk.Text(hotkey_text(mods,vk));});
  muxc::Grid grid;grid.ColumnSpacing(12);grid.RowSpacing(8);for(int c=0;c<2;++c){muxc::ColumnDefinition cd;cd.Width(mux::GridLength{1,mux::GridUnitType::Star});grid.ColumnDefinitions().Append(cd);}
  std::vector<muxc::TextBox> boxes;std::vector<std::wstring> initial;
  for(size_t i=0;i<controls.size();++i){if(i%2==0){muxc::RowDefinition rd;rd.Height(mux::GridLength{0,mux::GridUnitType::Auto});grid.RowDefinitions().Append(rd);}json v=v0.value(controls[i].key,json());initial.push_back(v.is_null()?L"":printable(v));auto t=textbox(controls[i].name,initial.back(),L"Manter atual");muxc::Grid::SetRow(t,(int)(i/2));muxc::Grid::SetColumn(t,(int)(i%2));grid.Children().Append(t);boxes.push_back(t);}
  auto error=text(L"");error.Foreground(critical());error.Visibility(mux::Visibility::Collapsed);
  muxc::StackPanel body;body.Spacing(14);body.MinWidth(620);
  for(mux::UIElement e:std::initializer_list<mux::UIElement>{name,row({width,height,rate}),row({hdr,bpc,format,range}),hk,text(L"Controles do monitor",L"BodyStrongTextBlockStyle"),text(L"Campos vazios preservam o valor atual. Só controles mapeados são aplicados.",L"CaptionTextBlockStyle"),grid,error})body.Children().Append(e);
  auto save=[&]()->bool{try{
   p.name=narrow(std::wstring(name.Text()));if(p.name.empty())throw std::runtime_error("Informe o nome do perfil.");
   auto&d=p.desired["display"];if(!d.is_object())d=json::object();
   for(auto [key,field,what]:std::vector<std::tuple<const char*,muxc::TextBox,const char*>>{{"width",width,"Largura"},{"height",height,"Altura"}}){std::wstring s(field.Text());d[key]=s.empty()?json():json(parse_int(s,what));}
   std::wstring refresh(rate.Text());if(refresh.empty()){d["refresh_num"]=nullptr;d["refresh_den"]=nullptr;}else{size_t slash=refresh.find(L'/');d["refresh_num"]=parse_int(refresh.substr(0,slash),"Frequência");d["refresh_den"]=slash==std::wstring::npos?1:parse_int(refresh.substr(slash+1),"Denominador de Hz");}
   int hv=hdr.SelectedIndex();d["hdr"]=hv<=0?json():json(hv==2);
   auto&n=p.desired["nvidia"];n=json::object();auto bp=combo_text(bpc);n["bpc"]=bp.empty()||bp==L"Manter atual"?json():json(std::stoi(bp));auto f=combo_text(format),rg=combo_text(range);n["format"]=f.empty()||f==L"Manter atual"?json():json(narrow(f));n["range"]=rg.empty()||rg==L"Manter atual"?json():json(narrow(rg));
   auto&v=p.desired["monitor"];v=json::object();for(size_t i=0;i<controls.size();++i){std::wstring t(boxes[i].Text());v[controls[i].key]=t==initial[i]?v0.value(controls[i].key,json()):parse_value(t);}
   p.hotkey_vk=vk;p.hotkey_mods=mods;validate_profile(p);store.update(p);selected_id=p.id;refresh_list();saved=true;return true;
  }catch(const std::exception&e){error.Text(widen(e.what()));error.Visibility(mux::Visibility::Visible);return false;}};
  auto d=dialog(L"Editar perfil",body,L"Salvar perfil",L"Cancelar",900);
  d.PrimaryButtonClick([&](muxc::ContentDialog const&,muxc::ContentDialogButtonClickEventArgs const&a){if(!save())a.Cancel(true);});
  std::string smokeError;
  if(!smoke_output.empty())d.Opened([&](muxc::ContentDialog const&,muxc::ContentDialogOpenedEventArgs const&){name.Text(L"Teste editado pela interface");if(!save())smokeError=narrow(std::wstring(error.Text()));d.Hide();});
  co_await d.ShowAsync();
  if(!smokeError.empty())throw std::runtime_error("Editor recusou o perfil de teste: "+smokeError);
  if(saved){suspended=true;automatic_id.clear();update_auto_label();}
 }
 wf::IAsyncAction rule_editor(){
  ModalScope scope(modal_depth);json rules=store.config().value("rules",json::array());
  muxc::ComboBox profiles;profiles.MinWidth(260);for(auto&p:store.profiles())profiles.Items().Append(box_value(widen(p.name)));profiles.SelectedIndex(store.profiles().empty()?-1:0);
  muxc::ListView items;items.Height(260);items.SelectionMode(muxc::ListViewSelectionMode::Single);items.BorderThickness(mux::Thickness{1,1,1,1});items.BorderBrush(res<mux::Media::Brush>(L"CardStrokeColorDefaultBrush"));items.CornerRadius(mux::CornerRadius{6,6,6,6});
  auto refresh=[&](int sel){items.Items().Clear();for(auto&r:rules){auto*p=store.find(r.value("profile_id",""));items.Items().Append(box_value((r.value("enabled",true)?L"✓  ":L"○  ")+(p?widen(p->name):L"Perfil ausente")+L"  —  "+widen(r.value("executable",""))));}if(sel>=0&&!rules.empty())items.SelectedIndex(std::min(sel,(int)rules.size()-1));};
  auto error=text(L"");error.Foreground(critical());
  auto add=button(L"Adicionar executável…");auto up=button(L"Subir");auto down=button(L"Descer");auto toggle=button(L"Ativar / desativar");auto remove=button(L"Remover");
  add.Click([&](auto&&,auto&&){int pi=profiles.SelectedIndex();auto f=choose_file(hwnd,false,L"Executável (*.exe)\0*.exe\0",L"exe");if(f&&pi>=0&&pi<(int)store.profiles().size()){rules.push_back({{"profile_id",store.profiles()[pi].id},{"executable",narrow(f->wstring())},{"enabled",true}});refresh((int)rules.size()-1);}});
  auto edit=[&](int op){int sel=items.SelectedIndex();if(sel<0||sel>=(int)rules.size())return;int next=sel;if(op==0&&sel>0){std::swap(rules[sel],rules[sel-1]);next=sel-1;}if(op==1&&sel+1<(int)rules.size()){std::swap(rules[sel],rules[sel+1]);next=sel+1;}if(op==2)rules[sel]["enabled"]=!rules[sel].value("enabled",true);if(op==3)rules.erase(rules.begin()+sel);refresh(next);};
  up.Click([&](auto&&,auto&&){edit(0);});down.Click([&](auto&&,auto&&){edit(1);});toggle.Click([&](auto&&,auto&&){edit(2);});remove.Click([&](auto&&,auto&&){edit(3);});
  muxc::StackPanel body;body.Spacing(12);body.MinWidth(640);
  for(mux::UIElement e:std::initializer_list<mux::UIElement>{text(L"A primeira regra ativa tem prioridade. Use o executável do jogo, não o launcher.",L"CaptionTextBlockStyle"),row({profiles,add}),items,row({up,down,toggle,remove}),error})body.Children().Append(e);
  refresh(-1);
  auto d=dialog(L"Regras de jogos",body,L"Salvar",L"Cancelar",820);
  d.PrimaryButtonClick([&](muxc::ContentDialog const&,muxc::ContentDialogButtonClickEventArgs const&a){try{store.config()["rules"]=rules;store.save();}catch(const std::exception&e){error.Text(widen(e.what()));a.Cancel(true);}});
  if(!smoke_output.empty())d.Opened([&](auto&&,auto&&){d.Hide();});
  co_await d.ShowAsync();
 }
 struct Mapping {
  Wing&a;std::string id;muxc::ContentDialog d{nullptr};muxc::ComboBox which,candidates;muxc::TextBlock body,info;muxc::TextBox alias,aliasA;muxc::CheckBox physical;
  json before,after,changes;std::jthread worker;bool busy=false,test_requested=false;int captured_control=-1;std::string test_control,read_error;json test_map;
  explicit Mapping(Wing&v):a(v),id(v.monitor_id()){}
  ~Mapping(){if(worker.joinable())worker.join();}
  void note(const std::wstring&t,bool bad=false){info.Text(t);info.Foreground(bad?critical():res<mux::Media::Brush>(L"TextFillColorSecondaryBrush"));}
  void read(bool second){if(busy)return;int selected=which.SelectedIndex();if(second&&(before.empty()||selected!=captured_control))throw std::runtime_error("Capture A para este controle antes de capturar B.");if(!second){captured_control=selected;before=json();after=json();}busy=true;body.Text(L"Lendo os controles anunciados/legíveis. Nenhuma configuração será alterada…");if(worker.joinable())worker.join();
   auto q=a.queue;worker=std::jthread([this,second,q]{if(!a.smoke_output.empty())std::this_thread::sleep_for(std::chrono::milliseconds(1400));CoInitializeEx(nullptr,COINIT_MULTITHREADED);auto r=std::make_shared<WorkerResult>();r->kind=second?"B":"A";try{std::vector<int> codes;for(const auto&snapshot:{before,after}){if(!snapshot.is_object())continue;auto capabilities=snapshot.value("capabilities",json::object());for(const auto&c:capabilities.value("vcp_codes",json::array()))if(c.is_string())codes.push_back(std::stoi(c.get<std::string>(),nullptr,16));}r->data=a.hardware.read(id,codes);auto announced=r->data.value("capabilities",json::object()).value("vcp_codes",json::array());bool extra=false;for(const auto&c:announced)if(c.is_string()){int code=std::stoi(c.get<std::string>(),nullptr,16);if(std::find(codes.begin(),codes.end(),code)==codes.end()){codes.push_back(code);extra=true;}}if(extra)r->data=a.hardware.read(id,codes);}catch(const std::exception&e){r->error=e.what();}CoUninitialize();q.TryEnqueue([this,r]{done(*r);});});}
  void done(WorkerResult&r){busy=false;if(!r.error.empty()){read_error=r.error;note(widen(r.error),true);}else if(r.kind=="A")before=r.data;else after=r.data;display();if(!a.smoke_output.empty()){a.mapping_capture_read=read_error.empty()&&before.is_object()&&!before.value("id",std::string()).empty();d.Hide();}}
  void display(){std::wostringstream out;out<<L"1. Escolha um controle e capture A.\n2. Altere SOMENTE esse controle pelo OSD do monitor.\n3. Capture B e confira a diferença.\n\n";candidates.Items().Clear();changes=json::array();
   if(!before.empty()&&!after.empty()){auto av=before.value("vcp",json::object()),bv=after.value("vcp",json::object());for(auto it=bv.begin();it!=bv.end();++it){if(av.contains(it.key())&&it.value().value("readable",false)&&av[it.key()].value("readable",false)&&it.value().value("current",0u)!=av[it.key()].value("current",0u)){auto code=it.key();changes.push_back({{"code",code},{"before",av[code]["current"]},{"after",it.value()["current"]},{"maximum",it.value().value("maximum",json())}});auto s=L"VCP "+widen(code)+L": "+printable(av[code]["current"])+L" → "+printable(it.value()["current"]);candidates.Items().Append(box_value(s));out<<s<<L"\n";}}if(changes.empty())out<<L"Nenhum código legível mudou. Esse controle permanece pendente.\nA lista de capacidades pode não expor controles proprietários.";else out<<L"\nA correlação precisa se repetir. Salvar observação não habilita escrita.";}
   else out<<L"Snapshot "<<(before.empty()?L"A ainda não capturado.":L"A capturado. Agora altere o OSD e capture B.");body.Text(out.str());if(!changes.empty())candidates.SelectedIndex(0);}
  void record(){
   int ci=which.SelectedIndex(),vi=candidates.SelectedIndex();
   if(ci<0||ci!=captured_control||vi<0||vi>=(int)changes.size())throw std::runtime_error("Capture A e B com uma mudança legível antes de registrar.");
   auto checked=physical.IsChecked();if(!checked||!checked.Value())throw std::runtime_error("Confirme que mudou somente este controle e conferiu o efeito no monitor.");
   auto nameA=narrow(std::wstring(aliasA.Text())),nameB=narrow(std::wstring(alias.Text()));if(nameA.empty()||nameB.empty())throw std::runtime_error("Informe os valores A e B exibidos pelo OSD.");
   auto c=changes[vi];int code=std::stoi(c["code"].get<std::string>(),nullptr,16);auto&map=a.mappings["monitors"][id][controls[ci].key];if(map.is_null())map=json::object();
   if(map.contains("code")&&map["code"]!=code)throw std::runtime_error("O código difere da observação anterior. Reveja o mapeamento.");
   map["code"]=code;map["minimum"]=0;map["maximum"]=c.value("maximum",json());if(!map.contains("validated"))map["validated"]=false;
   map["values"][nameA]=c["before"];map["values"][nameB]=c["after"];
   if(!map.contains("observations"))map["observations"]=json::array();
   map["observations"].push_back({{"code",code},{"before",c["before"]},{"after",c["after"]},{"utc",utc_now()+"/"+new_id()},{"physical_confirmation",true}});
   map["evidence"]={{"before",before},{"after",after},{"utc",utc_now()},{"physical_confirmation",true}};
   atomic_json(a.root/L"mappings.json",a.mappings);before=json();after=json();physical.IsChecked(false);display();a.update_detail();
   note(L"Observação salva. Repita as capturas A/B independentes com o mesmo par de valores. Depois use Testar ida/volta para validar a escrita e a recuperação.");
  }
  void test(){int ci=which.SelectedIndex();if(ci<0)return;test_control=controls[ci].key;auto maps=a.mappings.value("monitors",json::object()).value(id,json::object());if(!maps.contains(test_control))throw std::runtime_error("Registre duas observações independentes primeiro.");test_map=maps[test_control];test_requested=true;d.Hide();}
 };
 wf::IAsyncAction mapping_editor(){
  if(monitor_id().empty()){warn("Selecione um monitor antes de iniciar o mapeamento.");co_return;}
  ModalScope scope(modal_depth);auto q=std::make_shared<Mapping>(*this);
  q->which.Header(box_value(L"Controle alterado no menu do monitor"));q->which.MinWidth(320);for(auto&c:controls)q->which.Items().Append(box_value(c.name));q->which.SelectedIndex(0);
  q->candidates.Header(box_value(L"Mudança detectada"));q->candidates.MinWidth(320);q->body.TextWrapping(mux::TextWrapping::Wrap);q->body.IsTextSelectionEnabled(true);q->info.TextWrapping(mux::TextWrapping::Wrap);
  q->aliasA.Header(box_value(L"Valor A no OSD"));q->alias.Header(box_value(L"Valor B no OSD"));q->aliasA.Width(200);q->alias.Width(200);q->physical.Content(box_value(L"Mudei somente este controle e conferi o efeito físico"));
  auto capA=button(L"Capturar A"),capB=button(L"Capturar B"),save=button(L"Salvar observação"),test=button(L"Testar ida/volta");capA.VerticalAlignment(mux::VerticalAlignment::Bottom);capB.VerticalAlignment(mux::VerticalAlignment::Bottom);
  auto safe=[q](auto&&f){try{f();}catch(const std::exception&e){q->note(widen(e.what()),true);}};
  capA.Click([q,safe](auto&&,auto&&){safe([&]{q->read(false);});});capB.Click([q,safe](auto&&,auto&&){safe([&]{q->read(true);});});
  save.Click([q,safe](auto&&,auto&&){if(!q->busy)safe([&]{q->record();});});test.Click([q,safe](auto&&,auto&&){if(!q->busy)safe([&]{q->test();});});
  muxc::Border frame;frame.Padding(mux::Thickness{12,10,12,10});frame.CornerRadius(mux::CornerRadius{6,6,6,6});frame.BorderThickness(mux::Thickness{1,1,1,1});frame.BorderBrush(res<mux::Media::Brush>(L"CardStrokeColorDefaultBrush"));frame.MinHeight(150);frame.Child(q->body);
  muxc::StackPanel body;body.Spacing(12);body.MinWidth(660);
  for(mux::UIElement e:std::initializer_list<mux::UIElement>{row({q->which,capA,capB}),frame,q->candidates,row({q->aliasA,q->alias}),q->physical,row({save,test}),q->info})body.Children().Append(e);
  q->d=dialog(L"Mapeamento guiado do OSD — leitura",body,L"",L"Fechar",820);q->display();
  q->d.Closing([q](muxc::ContentDialog const&,muxc::ContentDialogClosingEventArgs const&a){if(q->busy)a.Cancel(true);});
  if(!smoke_output.empty())q->d.Opened([q](auto&&,auto&&){try{q->read(false);}catch(const std::exception&e){q->read_error=e.what();q->d.Hide();}});
  co_await q->d.ShowAsync();
  if(!smoke_output.empty()&&!mapping_capture_read)throw std::runtime_error("Capturar A inicial falhou: "+q->read_error);
  if(q->test_requested){suspended=true;update_auto_label();auto id=q->id,key=q->test_control;auto map=q->test_map;start("apply",[this,id,key,map]{WorkerResult r;r.apply=engine.test_mapping(id,key,map);return r;});}
 }
 winrt::fire_and_forget load_logo(muxc::Image image){
  try{auto resource=FindResourceW(nullptr,MAKEINTRESOURCEW(101),RT_RCDATA);if(!resource)co_return;auto bytes=(const uint8_t*)LockResource(LoadResource(nullptr,resource));DWORD size=SizeofResource(nullptr,resource);
   winrt::Windows::Storage::Streams::InMemoryRandomAccessStream stream;winrt::Windows::Storage::Streams::DataWriter writer(stream);writer.WriteBytes(winrt::array_view<const uint8_t>(bytes,bytes+size));co_await writer.StoreAsync();writer.DetachStream();stream.Seek(0);
   mux::Media::Imaging::BitmapImage bitmap;co_await bitmap.SetSourceAsync(stream);image.Source(bitmap);}catch(...){}
 }
 void require_inside(std::initializer_list<mux::FrameworkElement> elements){
  double W=ui.ActualWidth(),H=ui.ActualHeight();
  for(auto&e:elements){if(!e||e.Visibility()!=mux::Visibility::Visible||e.ActualWidth()<=0||e.ActualHeight()<=0)throw std::runtime_error("Controle ausente ou recolhido na interface compacta");auto r=e.TransformToVisual(ui).TransformBounds(wf::Rect{0,0,(float)e.ActualWidth(),(float)e.ActualHeight()});if(r.X<0||r.Y<0||r.X+r.Width>W+0.5||r.Y+r.Height>H+0.5)throw std::runtime_error("Controle fora da área disponível na interface compacta");}
 }
 bool focus_in(const mux::DependencyObject&target){auto f=mux::Input::FocusManager::GetFocusedElement(ui.XamlRoot()).try_as<mux::DependencyObject>();while(f){if(f==target)return true;f=mux::Media::VisualTreeHelper::GetParent(f);}return false;}
 winrt::fire_and_forget run_smoke(){
  try{
   while(busy)co_await UiDelay{queue,100ms};
   auto&added=store.add("Teste de interface",{{"display",{{"width",1920},{"height",1080},{"refresh_num",60000},{"refresh_den",1001}}},{"nvidia",{{"bpc",6}}}},monitor_id());selected_id=added.id;std::string created=selected_id;refresh_list();
   co_await editor();
   if(store.find(created)->name!="Teste editado pela interface")throw std::runtime_error("Edição do nome não foi persistida");
   auto edited=store.find(created);if(edited->desired["display"]["refresh_den"]!=1001||edited->desired["nvidia"]["bpc"]!=6||edited->monitor_id!=monitor_id())throw std::runtime_error("Editor alterou frequência racional, BPC ou vínculo de monitor");
   co_await rule_editor();
   if(!monitor_id().empty())co_await mapping_editor();
   auto dup=store.duplicate(created);dup.name="Perfil renomeado";store.update(dup);store.erase(dup.id);store.erase(created);
   if(store.find(created)||store.profiles().size()!=3)throw std::runtime_error("Limpeza dos perfis temporários falhou");
   for(const auto&n:{"HDR","SDR","Competitivo"})if(std::none_of(store.profiles().begin(),store.profiles().end(),[n](const Profile&p){return p.name==n;}))throw std::runtime_error("Perfil padrão removido pelo smoke");
   selected_id=store.profiles().front().id;refresh_list();
   search.Text(L"HDR");refresh_list();if(list.Items().Size()!=1)throw std::runtime_error("Busca da interface não retornou apenas HDR");search.Text(L"");refresh_list();
   co_await UiDelay{queue,200ms};
   search.Focus(mux::FocusState::Programmatic);co_await UiDelay{queue,100ms};
   mux::Input::FindNextElementOptions options;options.SearchRoot(ui);mux::Input::FocusManager::TryMoveFocus(mux::Input::FocusNavigationDirection::Next,options);co_await UiDelay{queue,100ms};
   if(!focus_in(list))throw std::runtime_error("Navegação de foco não chegou à lista de perfis");
   SendMessageW(hwnd,WM_CLOSE,0,0);if(IsWindowVisible(hwnd))throw std::runtime_error("Fechar não ocultou a janela na bandeja");
   show();
   RECT r{};GetWindowRect(hwnd,&r);window.AppWindow().Resize({std::min<int32_t>(1920,r.right-r.left),std::min<int32_t>(1040,r.bottom-r.top)});co_await UiDelay{queue,600ms};
   require_inside({el<mux::FrameworkElement>(ui,L"Apply"),autoButton,el<mux::FrameworkElement>(ui,L"Import"),el<mux::FrameworkElement>(ui,L"Rules"),el<mux::FrameworkElement>(ui,L"Map"),el<mux::FrameworkElement>(ui,L"Delete")});
   {auto del=el<mux::FrameworkElement>(ui,L"Delete"),apply=el<mux::FrameworkElement>(ui,L"Apply");auto rd=del.TransformToVisual(ui).TransformBounds(wf::Rect{0,0,(float)del.ActualWidth(),(float)del.ActualHeight()});auto ra=apply.TransformToVisual(ui).TransformBounds(wf::Rect{0,0,(float)apply.ActualWidth(),(float)apply.ActualHeight()});if(rd.X+rd.Width>ra.X+ra.Width+0.5)throw std::runtime_error("Excluir cortado no painel de perfis");}
   json evidence{{"compact_window_controls",true},{"fractional_refresh_preserved",true},{"imported_bpc_preserved",true},{"utc",utc_now()},{"profile_count",store.profiles().size()},{"visible_count",visible.size()},{"dpi",GetDpiForWindow(hwnd)},{"ui_framework","WinUI 3 (Windows App SDK 2.7.2, self-contained)"},{"native_window",true},{"crud_search_ui",true},{"tab_focus",true},{"close_hides_to_tray",true},{"profile_editor_dialog",true},{"rules_cancel",true},{"mapping_cancel",!monitor_id().empty()},{"mapping_capture_read",mapping_capture_read},{"modal_timer_reentrancy_guard",true},{"probe",report},{"hardware_writes",false}};
   atomic_json(smoke_output,evidence);fs::path imagePath=smoke_output;imagePath.replace_extension(L"bmp");capture_window(hwnd,imagePath);export_png(imagePath);
  }catch(const std::exception&e){smoke_exit=1;try{atomic_json(smoke_output,{{"error",e.what()}});}catch(...){}}
  catch(const winrt::hresult_error&e){smoke_exit=1;try{atomic_json(smoke_output,{{"error",narrow(std::wstring(e.message()))}});}catch(...){}}
  quit();
 }
 void launch(bool tray){
  window=mux::Window();window.Title(TITLE);
  ui=mux::Markup::XamlReader::Load(MAIN_XAML).as<mux::FrameworkElement>();window.Content(ui);
  window.ExtendsContentIntoTitleBar(true);window.SetTitleBar(el<mux::UIElement>(ui,L"TitleBar"));window.SystemBackdrop(mux::Media::MicaBackdrop());
  window.as<IWindowNative>()->get_WindowHandle(&hwnd);queue=window.DispatcherQueue();
  list=el<muxc::ListView>(ui,L"Profiles");search=el<muxc::AutoSuggestBox>(ui,L"Search");monitors=el<muxc::ComboBox>(ui,L"Monitors");status=el<muxc::InfoBar>(ui,L"Status");
  monitorText=el<muxc::TextBlock>(ui,L"MonitorText");profileText=el<muxc::TextBlock>(ui,L"ProfileText");profileTitle=el<muxc::TextBlock>(ui,L"ProfileTitle");confirmText=el<muxc::TextBlock>(ui,L"ConfirmText");confirmProgress=el<muxc::ProgressBar>(ui,L"ConfirmProgress");confirmPanel=el<mux::FrameworkElement>(ui,L"ConfirmPanel");
  autoButton=el<muxc::Button>(ui,L"Auto");confirmButton=el<muxc::Button>(ui,L"Confirm");revertButton=el<muxc::Button>(ui,L"Revert");
  auto click=[this](const wchar_t*name,std::function<void()> f){el<muxc::Primitives::ButtonBase>(ui,name).Click([f](auto&&,auto&&){f();});};
  click(L"New",[this]{acmd(&Wing::cmd_new);});click(L"Edit",[this]{acmd(&Wing::editor);});click(L"Capture",[this]{acmd(&Wing::cmd_capture);});click(L"Delete",[this]{acmd(&Wing::cmd_delete);});
  click(L"Map",[this]{acmd(&Wing::mapping_editor);});click(L"Rules",[this]{acmd(&Wing::rule_editor);});
  click(L"Dup",[this]{cmd([this]{if(auto*p=selected()){auto&q=store.duplicate(p->id);selected_id=q.id;refresh_list();}});});
  click(L"Import",[this]{cmd([this]{if(auto f=choose_file(hwnd,false)){store.import_file(*f);refresh_list();set_status(L"Perfis importados.",muxc::InfoBarSeverity::Success);}});});
  click(L"Export",[this]{cmd([this]{if(auto f=choose_file(hwnd,true)){store.export_file(*f,selected_id);set_status(L"Perfil exportado.",muxc::InfoBarSeverity::Success);}});});
  click(L"Refresh",[this]{cmd([this]{probe();});});
  click(L"Apply",[this]{cmd([this]{if(auto*p=selected())apply_profile(*p);});});
  click(L"Diag",[this]{cmd([this]{auto p=root/L"diagnostics"/L"latest.json";if(!fs::exists(p))throw std::runtime_error("Aguarde a consulta inicial.");ShellExecuteW(hwnd,L"open",p.c_str(),nullptr,nullptr,SW_SHOWNORMAL);});});
  click(L"Folder",[this]{cmd([this]{ShellExecuteW(hwnd,L"open",root.c_str(),nullptr,nullptr,SW_SHOWNORMAL);});});
  click(L"Auto",[this]{cmd([this]{bool was=store.config().value("automation",false);if(was&&suspended)suspended=false;else{store.config()["automation"]=!was;store.save();suspended=false;}bool active=store.config().value("automation",false);update_auto_label();set_status(active?L"Automação ligada. Apenas combinações validadas serão aplicadas.":L"Automação desligada.");});});
  auto finishTx=[this](bool confirm){cmd([this,confirm]{if(pending_transaction.empty())return;auto tx=pending_transaction;start(confirm?"confirm":"revert",[this,tx,confirm]{WorkerResult r;r.outcome=confirm?engine.confirm(tx):engine.revert(tx);return r;});},true);};
  confirmButton.Click([finishTx](auto&&,auto&&){finishTx(true);});revertButton.Click([finishTx](auto&&,auto&&){finishTx(false);});
  search.TextChanged([this](auto&&,auto&&){guarded([this]{refresh_list();});});
  list.SelectionChanged([this](auto&&,auto&&){if(updating_list)return;guarded([this]{int i=list.SelectedIndex();if(i>=0&&i<(int)visible.size()&&visible[i]!=selected_id){selected_id=visible[i];suspended=true;update_auto_label();}update_detail();});});
  list.DoubleTapped([this](auto&&,auto&&){acmd(&Wing::editor);});
  monitors.SelectionChanged([this](auto&&,auto&&){guarded([this]{update_detail();});});
  SetWindowSubclass(hwnd,Subclass,1,0);
  UINT dpi=GetDpiForWindow(hwnd);window.AppWindow().Resize({MulDiv(1280,dpi,96),MulDiv(860,dpi,96)});fit_window(hwnd);
  NOTIFYICONDATAW ni{sizeof(ni)};ni.hWnd=hwnd;ni.uID=1;ni.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;ni.uCallbackMessage=WM_TRAY;ni.hIcon=LoadIconW(nullptr,IDI_APPLICATION);wcscpy_s(ni.szTip,L"WingControl — perfis Superframe");Shell_NotifyIconW(NIM_ADD,&ni);ni.uVersion=NOTIFYICON_VERSION_4;Shell_NotifyIconW(NIM_SETVERSION,&ni);
  load_logo(el<muxc::Image>(ui,L"Logo"));refresh_list();update_auto_label();
  timer=queue.CreateTimer();timer.Interval(1s);timer.Tick([this](auto&&,auto&&){guarded([this]{tick();});});timer.Start();
  probe();
  if(!smoke_output.empty()){show();run_smoke();}else if(!tray)window.Activate();
 }
};
LRESULT CALLBACK Subclass(HWND h,UINT m,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR){
 try{
  if(m==WM_TRAY){if(LOWORD(l)==WM_CONTEXTMENU||LOWORD(l)==WM_RBUTTONUP)app->tray();else if(LOWORD(l)==NIN_SELECT||LOWORD(l)==WM_LBUTTONDBLCLK)app->show();return 0;}
  if(m==WM_HOTKEY){int i=(int)w-1000;if(i>=0&&i<(int)app->store.profiles().size())app->apply_profile(app->store.profiles()[i]);return 0;}
  if(m==WM_CLOSE&&!app->exiting){ShowWindow(h,SW_HIDE);app->set_status(L"WingControl continua na bandeja.");return 0;}
  if(m==WM_WINGSHOW){app->show();return 0;}
  if(m==WM_GETMINMAXINFO){auto result=DefSubclassProc(h,m,w,l);auto*p=(MINMAXINFO*)l;UINT dpi=GetDpiForWindow(h);p->ptMinTrackSize.x=MulDiv(960,dpi,96);p->ptMinTrackSize.y=MulDiv(600,dpi,96);return result;}
 }catch(...){app->report_exception();return 0;}
 return DefSubclassProc(h,m,w,l);
}
struct XApp:mux::ApplicationT<XApp,mux::Markup::IXamlMetadataProvider>{
 mux::XamlTypeInfo::XamlControlsXamlMetaDataProvider provider;bool tray=false;
 explicit XApp(bool t):tray(t){}
 void OnLaunched(mux::LaunchActivatedEventArgs const&){Resources().MergedDictionaries().Append(muxc::XamlControlsResources());try{app->launch(tray);}catch(const std::exception&e){MessageBoxW(nullptr,widen(e.what()).c_str(),L"WingControl",MB_OK|MB_ICONERROR);app->smoke_exit=1;Exit();}catch(const winrt::hresult_error&e){MessageBoxW(nullptr,e.message().c_str(),L"WingControl",MB_OK|MB_ICONERROR);app->smoke_exit=1;Exit();}}
 mux::Markup::IXamlType GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const&t){return provider.GetXamlType(t);}
 mux::Markup::IXamlType GetXamlType(hstring const&n){return provider.GetXamlType(n);}
 winrt::com_array<mux::Markup::XmlnsDefinition> GetXmlnsDefinitions(){return provider.GetXmlnsDefinitions();}
};
}
int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR,int){
 winrt::init_apartment(winrt::apartment_type::single_threaded);WM_WINGSHOW=RegisterWindowMessageW(L"WingControl.Show");
 int argc=0;auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);fs::path data=default_data_dir(),smoke;bool tray=false;
 try{
  for(int i=1;i<argc;++i){std::wstring arg=argv[i];if(arg==L"--watchdog"&&i+1<argc){fs::path journal=argv[++i];DWORD owner=0;std::string transaction;for(int j=i+1;j<argc-1;++j){if(std::wstring(argv[j])==L"--owner")owner=wcstoul(argv[j+1],nullptr,10);if(std::wstring(argv[j])==L"--transaction")transaction=narrow(argv[j+1]);}LocalFree(argv);if(transaction.empty())throw std::runtime_error("Watchdog exige identificação da transação.");return ApplyEngine::watchdog(journal,owner,transaction);}if(arg==L"--data-dir"&&i+1<argc)data=argv[++i];else if(arg==L"--smoke-test"&&i+1<argc)smoke=argv[++i];else if(arg==L"--tray")tray=true;}
  LocalFree(argv);
  auto mutexName=L"Local\\WingControl.GUI."+std::to_wstring(std::hash<std::wstring>{}(fs::absolute(data).wstring()));HANDLE instance=CreateMutexW(nullptr,FALSE,mutexName.c_str());
  if(GetLastError()==ERROR_ALREADY_EXISTS){if(HWND existing=FindWindowW(nullptr,TITLE))PostMessageW(existing,WM_WINGSHOW,0,0);CloseHandle(instance);return 0;}
  app=new Wing(data);app->smoke_output=smoke; // shortcut: intentionally never freed; XAML objects must not be released after the framework shuts down.
  mux::Application::Start([tray](auto&&){winrt::make<XApp>(tray);});
  int code=app->smoke_exit;if(app->worker.joinable())app->worker.join();if(instance)CloseHandle(instance);return code;
 }catch(const std::exception&e){MessageBoxW(nullptr,widen(e.what()).c_str(),L"WingControl",MB_OK|MB_ICONERROR);return 1;}
}
