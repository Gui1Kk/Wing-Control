#include "wing/common.hpp"
#include <shlobj.h>
#include <objbase.h>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <limits>
#include <memory>
namespace wing {
namespace {
struct Handle { HANDLE value=INVALID_HANDLE_VALUE; explicit Handle(HANDLE v):value(v){}~Handle(){if(value!=INVALID_HANDLE_VALUE&&value!=nullptr)CloseHandle(value);}Handle(const Handle&)=delete; };
struct FileLock {
 Handle mutex;
 explicit FileLock(const fs::path& p):mutex(CreateMutexW(nullptr,FALSE,(L"Local\\WingControl.File."+std::to_wstring(std::hash<std::wstring>{}(fs::absolute(p).lexically_normal().wstring()))).c_str())){
  if(!mutex.value)throw std::runtime_error("Falha ao criar bloqueio de arquivo");DWORD wait=WaitForSingleObject(mutex.value,10000);if(wait!=WAIT_OBJECT_0&&wait!=WAIT_ABANDONED)throw std::runtime_error("Arquivo ocupado por outra operação");
 }
 ~FileLock(){ReleaseMutex(mutex.value);}
};
}
std::wstring widen(const std::string& s) {
 if(s.empty()) return {};
 if(s.size()>INT_MAX)throw std::runtime_error("Texto excede o tamanho suportado pelo Windows");
 int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0);
 if(n<=0) throw std::runtime_error("Texto UTF-8 invalido");
 std::wstring out(n,L'\0'); MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),(int)s.size(),out.data(),n); return out;
}
std::string narrow(const std::wstring& s) {
 if(s.empty()) return {};if(s.size()>INT_MAX)throw std::runtime_error("Texto excede o tamanho suportado pelo Windows");int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),(int)s.size(),nullptr,0,nullptr,nullptr);if(n<=0)throw std::runtime_error("Texto Unicode inválido");
 std::string out(n,'\0');if(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),(int)s.size(),out.data(),n,nullptr,nullptr)!=n)throw std::runtime_error("Falha ao converter texto Unicode");return out;
}
std::string utc_now() { SYSTEMTIME t{};GetSystemTime(&t);char b[40]{};sprintf_s(b,"%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);return b; }
std::string new_id() { GUID g{}; if(FAILED(CoCreateGuid(&g)))throw std::runtime_error("Falha ao criar identificador");wchar_t b[40]{};StringFromGUID2(g,b,40); std::string s=narrow(b);return s.substr(1,s.size()-2); }
fs::path default_data_dir() { PWSTR s=nullptr; if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&s)))throw std::runtime_error("LocalAppData indisponivel");std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)>allocated(s,&CoTaskMemFree);return fs::path(s)/L"WingControl"; }
json read_json(const fs::path& p) {
 Handle h(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));if(h.value==INVALID_HANDLE_VALUE)throw std::runtime_error("Nao foi possivel ler "+narrow(p.wstring()));
 LARGE_INTEGER size{};if(!GetFileSizeEx(h.value,&size)||size.QuadPart<0||size.QuadPart>64*1024*1024)throw std::runtime_error("Arquivo JSON inválido ou maior que 64 MB");std::string bytes((size_t)size.QuadPart,'\0');DWORD read=0;if(!bytes.empty()&&(!ReadFile(h.value,bytes.data(),(DWORD)bytes.size(),&read,nullptr)||read!=bytes.size()))throw std::runtime_error("Leitura incompleta de JSON");return json::parse(bytes);
}
void atomic_json(const fs::path& p,const json& j) {
 FileLock lock(p);
 if(!p.parent_path().empty())fs::create_directories(p.parent_path());fs::path tmp=p;tmp+=L".tmp-"+widen(new_id());
 auto bytes=j.dump(2);if(bytes.size()>64*1024*1024)throw std::runtime_error("JSON excede o tamanho de arquivo suportado");HANDLE h=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
 if(h==INVALID_HANDLE_VALUE)throw std::runtime_error("Falha ao criar arquivo temporario");
 DWORD written=0;bool ok=WriteFile(h,bytes.data(),(DWORD)bytes.size(),&written,nullptr)&&written==bytes.size()&&FlushFileBuffers(h);CloseHandle(h);
 if(!ok){DeleteFileW(tmp.c_str());throw std::runtime_error("Falha ao gravar arquivo");}
 if(fs::exists(p)) { fs::path backup=p;backup+=L".bak"; if(!ReplaceFileW(p.c_str(),tmp.c_str(),backup.c_str(),0,nullptr,nullptr)){DeleteFileW(tmp.c_str());throw std::runtime_error("Falha ao substituir arquivo com backup");} }
 else if(!MoveFileExW(tmp.c_str(),p.c_str(),MOVEFILE_WRITE_THROUGH)){DeleteFileW(tmp.c_str());throw std::runtime_error("Falha ao concluir gravacao");}
}
void log_event(const fs::path& root,const std::string& event,const json& detail) { static std::mutex lock;std::lock_guard<std::mutex>guard(lock);try{fs::create_directories(root/L"logs");auto p=root/L"logs"/L"events.jsonl";if(fs::exists(p)&&fs::file_size(p)>4*1024*1024){auto rotated=root/L"logs"/L"events.previous.jsonl";std::error_code ec;fs::remove(rotated,ec);fs::rename(p,rotated,ec);}std::ofstream out(p,std::ios::app|std::ios::binary);out<<json{{"utc",utc_now()},{"event",event},{"details",detail}}.dump()<<'\n';}catch(...){} }
}
