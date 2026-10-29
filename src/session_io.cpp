#include "session_io.h"
#include <winrt/Windows.Foundation.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>

namespace taskee {
namespace j=winrt::Windows::Data::Json;
namespace {
struct FileReader {
    std::wstring directory;
    std::string previousBytes;
    std::shared_ptr<const SessionLifetime> lifetime;
    j::JsonObject panel{nullptr};
    ULONGLONG sequence{};
    std::shared_ptr<const SessionSnapshot> operator()() {
        if(!lifetime) {
            auto handles=std::make_shared<SessionLifetime>();DWORD pid{};std::wstring event;
            {std::wifstream file(directory+L"taskee-owner.txt");file>>pid;}
            {std::wifstream file(directory+L"taskee-event.txt");std::getline(file,event);}
            handles->owner.attach(OpenProcess(SYNCHRONIZE,FALSE,pid));
            handles->stop.attach(OpenEventW(SYNCHRONIZE,FALSE,event.c_str()));
            lifetime=std::move(handles);
        }
        auto result=std::make_shared<SessionSnapshot>();result->lifetime=lifetime;
        if(!lifetime->owner || !lifetime->stop) result->error=L"controller handles unavailable";
        else if(WaitForSingleObject(lifetime->stop.get(),0)!=WAIT_TIMEOUT) result->error=L"stop event signaled";
        else if(WaitForSingleObject(lifetime->owner.get(),0)!=WAIT_TIMEOUT) result->error=L"owner process exited";
        result->ended=!result->error.empty();
        if(result->ended) return result;
        try {
            HANDLE raw=CreateFileW((directory+L"panel.json").c_str(),GENERIC_READ,
                FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(raw==INVALID_HANDLE_VALUE) winrt::throw_last_error();
            winrt::handle file(raw);
            LARGE_INTEGER size{};winrt::check_bool(GetFileSizeEx(file.get(),&size));
            if(size.QuadPart<=0 || size.QuadPart>262144) throw winrt::hresult_invalid_argument(L"Snapshot size is outside 1–262144 bytes");
            std::string bytes(static_cast<size_t>(size.QuadPart),'\0');DWORD count{};
            winrt::check_bool(ReadFile(file.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr));
            if(count!=bytes.size()) throw winrt::hresult_invalid_argument(L"Incomplete snapshot read");
            if(!panel || bytes!=previousBytes) {
                j::JsonObject parsed{nullptr};
                if(!j::JsonObject::TryParse(winrt::to_hstring(bytes),parsed) || parsed.GetNamedNumber(L"version",0)!=1)
                    throw winrt::hresult_invalid_argument(L"Invalid snapshot JSON or version");
                double timestamp=parsed.GetNamedNumber(L"timestamp",0);
                if(!std::isfinite(timestamp) || timestamp<1 || timestamp>1e15)
                    throw winrt::hresult_invalid_argument(L"Invalid snapshot timestamp");
                panel=std::move(parsed);previousBytes=std::move(bytes);++sequence;
            }
        } catch(...) {result->error=winrt::to_message().c_str();}
        result->panel=panel;result->sequence=sequence;
        if(panel) result->timestamp=static_cast<ULONGLONG>(panel.GetNamedNumber(L"timestamp",0));
        return result;
    }
};
void WriteFiles(std::wstring const& directory,SessionOutput const& batch) {
    if(!batch.logs.empty()) {
        FILE* file{};
        if(_wfopen_s(&file,(directory+L"taskee-tap.log").c_str(),L"a, ccs=UTF-8")==0) {
            for(auto const& line:batch.logs) fwprintf(file,L"%s\n",line.c_str());
            fclose(file);
        }
    }
    for(auto const& [name,message]:batch.statuses) {
        FILE* file{};
        if(_wfopen_s(&file,(directory+name).c_str(),L"w, ccs=UTF-8")==0) {
            fwprintf(file,L"%s\n",message.c_str());fclose(file);
        }
    }
}
}
std::shared_ptr<SessionIo> SessionIo::Open(std::wstring const& directory) {
    auto reader=std::make_shared<FileReader>();reader->directory=directory;
    return Start([reader]{return (*reader)();},[directory](auto const& batch){WriteFiles(directory,batch);});
}
std::shared_ptr<SessionIo> SessionIo::Start(Reader reader,Writer writer) {
    auto result=std::shared_ptr<SessionIo>(new SessionIo(std::move(reader),std::move(writer)));
    // The thread owns its state until disk operations finish. Stop never joins
    // a potentially blocked disk operation from Explorer's UI thread.
    std::thread([result]{result->Run();}).detach();return result;
}
std::shared_ptr<const SessionSnapshot> SessionIo::Latest(std::shared_ptr<const SessionSnapshot> previous) noexcept {
    std::unique_lock lock(gate,std::try_to_lock);
    return lock.owns_lock()?latest:previous;
}
void SessionIo::Log(std::wstring message) noexcept {
    try {
        SYSTEMTIME time{};GetLocalTime(&time);wchar_t prefix[128]{};
        swprintf_s(prefix,L"%02u:%02u:%02u.%03u pid=%lu thread=%lu ",time.wHour,time.wMinute,time.wSecond,time.wMilliseconds,GetCurrentProcessId(),GetCurrentThreadId());
        message=prefix+message.substr(0,2048);
        std::unique_lock lock(gate,std::try_to_lock);
        if(!lock.owns_lock() || output.logs.size()>=256) {++dropped;return;}
        output.logs.push_back(std::move(message));
    } catch(...) {++dropped;}
}
void SessionIo::Status(std::wstring filename,std::wstring message) noexcept {
    try {
        std::unique_lock lock(gate,std::try_to_lock);
        if(!lock.owns_lock()) return;
        if(output.statuses.size()<8 || output.statuses.contains(filename)) output.statuses[std::move(filename)]=message.substr(0,4096);
    } catch(...) {}
}
void SessionIo::Stop() noexcept {stopping.store(true);wake.notify_all();}
void SessionIo::Flush() {
    SessionOutput batch;
    {std::lock_guard lock(gate);std::swap(batch,output);}
    auto lost=dropped.exchange(0);
    if(lost) batch.logs.push_back(L"IO_QUEUE dropped diagnostic messages="+std::to_wstring(lost));
    // Never hold the mailbox lock during file operations.
    if(!batch.logs.empty() || !batch.statuses.empty()) write(batch);
}
void SessionIo::Run() noexcept {
    bool initialized=false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);initialized=true;
        std::wstring previousError;
        while(!stopping.load()) {
            auto started=GetTickCount64();
            auto value=read();
            auto elapsed=GetTickCount64()-started;
            if(elapsed>=250) Log(L"IO_SLOW phase=snapshot-read-parse ms="+std::to_wstring(elapsed));
            if(value && value->error!=previousError) {
                Log(value->error.empty()?L"SNAPSHOT_READ recovered":L"SNAPSHOT_READ error="+value->error);
                previousError=value->error;
            }
            // Release the retired JSON tree outside the mailbox lock too.
            {std::lock_guard lock(gate);latest.swap(value);}
            bool ended=latest && latest->ended;
            value.reset();
            started=GetTickCount64();Flush();elapsed=GetTickCount64()-started;
            if(elapsed>=250) Log(L"IO_SLOW phase=diagnostic-write ms="+std::to_wstring(elapsed));
            if(ended) break;
            std::unique_lock lock(gate);
            wake.wait_for(lock,std::chrono::milliseconds(250),[this]{return stopping.load();});
        }
        Flush();
    } catch(...) {
        Log(L"IO_WORKER failed="+std::wstring(winrt::to_message()));
        try {Flush();}catch(...) {}
    }
    // Inactive DLL sessions remain loaded until Explorer exits. Release their
    // cached JSON, reader and controller handles when the worker ends.
    auto terminal=std::make_shared<SessionSnapshot>();terminal->ended=true;
    std::shared_ptr<const SessionSnapshot> retired;
    {std::lock_guard lock(gate);if(latest && latest->ended) terminal->error=latest->error;retired=std::move(latest);latest=terminal;}
    retired.reset();read={};write={};
    if(initialized) winrt::uninit_apartment();
    finished.store(true);
}
}
