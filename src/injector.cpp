#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <stdexcept>

namespace fs=std::filesystem;
struct Handle {
    HANDLE value=nullptr;
    explicit Handle(HANDLE h):value(h){}
    ~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
};
static void Fail(const char* action) {
    throw std::runtime_error(std::string(action)+" Win32="+std::to_string(GetLastError()));
}
static uintptr_t RemoteModule(DWORD pid,const fs::path& name,const fs::path* exact=nullptr) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid));
    if(snapshot.value==INVALID_HANDLE_VALUE)Fail("Module snapshot");
    MODULEENTRY32W entry{sizeof(entry)};
    for(BOOL more=Module32FirstW(snapshot.value,&entry);more;more=Module32NextW(snapshot.value,&entry)) {
        if(_wcsicmp(entry.szModule,name.c_str())!=0)continue;
        if(exact && _wcsicmp(entry.szExePath,exact->c_str())!=0)continue;
        return reinterpret_cast<uintptr_t>(entry.modBaseAddr);
    }
    return 0;
}
static DWORD FindTarget() {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
    if(snapshot.value==INVALID_HANDLE_VALUE)Fail("Process snapshot");
    PROCESSENTRY32W entry{sizeof(entry)};
    DWORD found=0;
    for(BOOL more=Process32FirstW(snapshot.value,&entry);more;more=Process32NextW(snapshot.value,&entry)) {
        if(_wcsicmp(entry.szExeFile,L"RainbowSix.exe")!=0)continue;
        if(found)throw std::runtime_error("Multiple matching game processes");
        found=entry.th32ProcessID;
    }
    if(!found)throw std::runtime_error("RainbowSix.exe process not found");
    return found;
}
int wmain(int argc,wchar_t** argv) {
    try {
        wchar_t self[32768]{};GetModuleFileNameW(nullptr,self,32768);
        const auto root=fs::path(self).parent_path();
        const auto dll=root/L"RainbowESP.dll";
        const DWORD pid=FindTarget();
        const bool unload=argc==2 && std::wstring(argv[1])==L"--unload";
        if(argc>1 && !unload)throw std::runtime_error("Usage: RainbowESP.exe [--unload]");
        auto loaded=RemoteModule(pid,dll.filename(),&dll);
        if(unload) {
            if(!loaded){std::cout<<"Already unloaded\n";return 0;}
            const auto name=L"Local\\RainbowESP_Stop_"+std::to_wstring(pid);
            Handle stop(OpenEventW(EVENT_MODIFY_STATE,FALSE,name.c_str()));
            if(!stop.value || !SetEvent(stop.value))Fail("Unload request");
            for(int i=0;i<100;++i){if(!RemoteModule(pid,dll.filename(),&dll)){std::cout<<"Unloaded cleanly\n";return 0;}Sleep(100);}
            throw std::runtime_error("Unload is still pending; see RainbowESP.log");
        }
        if(loaded){std::cout<<"RainbowESP already loaded. Insert: menu, End: unload.\n";return 0;}
        if(!fs::is_regular_file(dll))throw std::runtime_error("RainbowESP.dll missing");
        Handle process(OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_CREATE_THREAD|PROCESS_VM_OPERATION|
            PROCESS_VM_WRITE|PROCESS_VM_READ|SYNCHRONIZE,FALSE,pid));
        if(!process.value)Fail("Open game process");
        USHORT machine=0,native=0;
        if(!IsWow64Process2(process.value,&machine,&native) || machine!=IMAGE_FILE_MACHINE_UNKNOWN ||
            native!=IMAGE_FILE_MACHINE_AMD64)throw std::runtime_error("A native x64 game process is required");
        const auto load=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"LoadLibraryW");
        HMODULE owner=nullptr;
        if(!load || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(load),&owner))Fail("Resolve LoadLibraryW");
        wchar_t ownerPath[32768]{};GetModuleFileNameW(owner,ownerPath,32768);
        const auto remoteOwner=RemoteModule(pid,fs::path(ownerPath).filename());
        if(!remoteOwner)throw std::runtime_error("System loader module unavailable in target");
        const auto address=remoteOwner+reinterpret_cast<uintptr_t>(load)-reinterpret_cast<uintptr_t>(owner);
        const auto path=dll.wstring();const SIZE_T length=(path.size()+1)*sizeof(wchar_t);
        void* remote=VirtualAllocEx(process.value,nullptr,length,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
        if(!remote)Fail("Allocate DLL path");
        SIZE_T written=0;
        if(!WriteProcessMemory(process.value,remote,path.c_str(),length,&written)||written!=length) {
            VirtualFreeEx(process.value,remote,0,MEM_RELEASE);Fail("Copy DLL path");
        }
        Handle thread(CreateRemoteThread(process.value,nullptr,0,reinterpret_cast<LPTHREAD_START_ROUTINE>(address),remote,0,nullptr));
        if(!thread.value){VirtualFreeEx(process.value,remote,0,MEM_RELEASE);Fail("Start DLL loader");}
        if(WaitForSingleObject(thread.value,15000)!=WAIT_OBJECT_0)
            throw std::runtime_error("Loader is still pending; path allocation retained until process exit");
        VirtualFreeEx(process.value,remote,0,MEM_RELEASE);
        loaded=RemoteModule(pid,dll.filename(),&dll);
        if(!loaded)throw std::runtime_error("DLL was not loaded; see RainbowESP.log");
        const auto name=L"Local\\RainbowESP_Ready_"+std::to_wstring(pid);
        for(int i=0;i<150;++i) {
            Handle ready(OpenEventW(SYNCHRONIZE,FALSE,name.c_str()));
            if(ready.value && WaitForSingleObject(ready.value,0)==WAIT_OBJECT_0) {
                std::cout<<"RainbowESP ready in game pid="<<pid<<" base="<<loaded<<"\nInsert: menu   End: unload\n";
                return 0;
            }
            if(WaitForSingleObject(process.value,100)==WAIT_OBJECT_0)throw std::runtime_error("Game exited during initialization");
            if(!RemoteModule(pid,dll.filename(),&dll))throw std::runtime_error("DLL initialization failed; see RainbowESP.log");
        }
        throw std::runtime_error("Renderer readiness timed out; see RainbowESP.log");
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
