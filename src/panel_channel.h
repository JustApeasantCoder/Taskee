#pragma once
#include <windows.h>
#include <winrt/base.h>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>

namespace taskee {
// Versioned layout shared with SharedPanelChannel.cs. The mapping has no data
// file: its backing is the Windows paging file, not panel.json or status files.
class PanelChannel {
    winrt::handle mapping,gate;
    unsigned char* view{};
    bool Enter() {
        auto result=WaitForSingleObject(gate.get(),0);
        if(result==WAIT_FAILED) winrt::throw_last_error();
        return result==WAIT_OBJECT_0 || result==WAIT_ABANDONED;
    }
    template<class T> T Get(size_t offset) const {T value;memcpy(&value,view+offset,sizeof(value));return value;}
    template<class T> void Put(size_t offset,T value) {memcpy(view+offset,&value,sizeof(value));}
public:
    static constexpr size_t Capacity=1048576,MaximumSnapshotBytes=262144;
    PanelChannel(std::wstring const& name,std::wstring const& mutex) {
        mapping.attach(OpenFileMappingW(FILE_MAP_READ|FILE_MAP_WRITE,FALSE,name.c_str()));
        winrt::check_bool(static_cast<bool>(mapping));
        gate.attach(OpenMutexW(SYNCHRONIZE|MUTEX_MODIFY_STATE,FALSE,mutex.c_str()));
        winrt::check_bool(static_cast<bool>(gate));
        view=static_cast<unsigned char*>(MapViewOfFile(mapping.get(),FILE_MAP_READ|FILE_MAP_WRITE,0,0,Capacity));
        winrt::check_bool(view!=nullptr);
        if(Get<uint32_t>(0)!=0x5441534b || Get<uint32_t>(4)!=1) {UnmapViewOfFile(view);view=nullptr;throw winrt::hresult_invalid_argument(L"Unsupported panel channel version");}
    }
    ~PanelChannel() {if(view) UnmapViewOfFile(view);}
    PanelChannel(PanelChannel const&)=delete;
    PanelChannel& operator=(PanelChannel const&)=delete;
    bool Read(std::string& bytes,uint64_t& sequence) {
        if(!Enter()) return false;
        struct Guard {HANDLE gate;~Guard(){ReleaseMutex(gate);}} guard{gate.get()};
        auto length=Get<uint32_t>(64);
        if(!length) return false;
        if(length>MaximumSnapshotBytes) throw winrt::hresult_invalid_argument(L"Panel snapshot exceeds 262144 bytes");
        auto next=Get<uint64_t>(72);
        if(next!=sequence) {bytes.assign(reinterpret_cast<char*>(view+96),length);sequence=next;}
        return true;
    }
    bool Status(std::map<std::wstring,std::wstring> const& statuses) {
        if(!Enter()) return false;
        struct Guard {HANDLE gate;~Guard(){ReleaseMutex(gate);}} guard{gate.get()};
        for(auto const& [filename,message]:statuses) {
            uint64_t window=filename==L"taskee-status.txt"?0:std::stoull(filename.substr(14));
            size_t selected=0;
            if(window) {
                selected=1;
                for(size_t i=1;i<4;i++) {
                    auto offset=327680+i*8192;
                    if(Get<uint64_t>(offset)==window || Get<uint32_t>(offset+8)==0) {selected=i;break;}
                    if(Get<uint64_t>(offset+16)<Get<uint64_t>(327680+selected*8192+16)) selected=i;
                }
            }
            size_t offset=327680+selected*8192;auto bytes=winrt::to_string(message);
            if(bytes.size()>4096) continue;
            Put<uint32_t>(offset+8,0);Put<uint64_t>(offset,window);Put<uint64_t>(offset+16,GetTickCount64());
            memcpy(view+offset+32,bytes.data(),bytes.size());Put<uint32_t>(offset+8,static_cast<uint32_t>(bytes.size()));
        }
        return true;
    }
    bool ReadStatus(uint64_t window,std::wstring& message) {
        if(!Enter()) return false;
        struct Guard {HANDLE gate;~Guard(){ReleaseMutex(gate);}} guard{gate.get()};
        for(size_t i=0;i<4;i++) {
            size_t offset=327680+i*8192;auto length=Get<uint32_t>(offset+8);
            if(Get<uint64_t>(offset)==window && length>0 && length<=4096) {
                message=winrt::to_hstring(std::string(reinterpret_cast<char*>(view+offset+32),length));return true;
            }
        }
        return false;
    }
};
}
