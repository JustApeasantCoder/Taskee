#include "session_io.h"
#include "panel_channel.h"
#include <winrt/Windows.Foundation.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

static unsigned checks;
static void Check(bool condition,char const* name) {
    if(!condition) throw std::runtime_error(name);
    ++checks;printf("PASS %s\n",name);
}
template<class Predicate> static void Await(Predicate predicate,char const* failure) {
    auto deadline=GetTickCount64()+5000;
    while(!predicate()) {
        if(GetTickCount64()>deadline) throw std::runtime_error(failure);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}
struct Signal {
    winrt::handle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    ~Signal() {SetEvent(event.get());}
    void Set() {SetEvent(event.get());}
    void Wait() {if(WaitForSingleObject(event.get(),5000)!=WAIT_OBJECT_0) throw std::runtime_error("Test signal timed out");}
};
int wmain(int argc,wchar_t** argv) {
    try {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        if(argc>=4) {
            taskee::PanelChannel channel(argv[2],argv[3]);
            if(std::wstring(argv[1])==L"--channel-snapshot" && argc==4) {
                std::string bytes;uint64_t sequence{};
                if(!channel.Read(bytes,sequence)) return 4;
                printf("%s\n",bytes.c_str());return 0;
            }
            if(std::wstring(argv[1])==L"--channel-status" && argc==5) {
                std::wstring message;
                if(!channel.ReadStatus(std::stoull(argv[4]),message)) return 4;
                printf("%s\n",winrt::to_string(message).c_str());return 0;
            }
            std::string bytes;uint64_t sequence{};
            Check(channel.Read(bytes,sequence),"Native reader opens managed shared memory");
            auto item=winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(bytes));
            Check(item.GetNamedString(L"value")==L"cross-process ♥","Managed UTF-8 payload crosses the native process boundary");
            Check(channel.Status({{L"taskee-status.txt",L"Ready"},{L"taskee-status-4660.txt",L"Connected · primary ♥"},{L"taskee-status-4661.txt",L"Connected · secondary"},{L"taskee-status-4662.txt",L"Connected · third"}}),"Native status messages are written to shared memory");
            return 0;
        }
        DWORD consumer=GetCurrentThreadId();
        auto readBlocked=std::make_shared<Signal>(),releaseRead=std::make_shared<Signal>();
        std::atomic<unsigned> reads{};std::atomic<DWORD> readThread{};
        auto io=taskee::SessionIo::Start([&] {
            readThread=GetCurrentThreadId();unsigned sequence=++reads;
            if(sequence==2) {readBlocked->Set();releaseRead->Wait();}
            auto value=std::make_shared<taskee::SessionSnapshot>();value->sequence=sequence;
            value->panel=winrt::Windows::Data::Json::JsonObject::Parse(LR"({"version":1,"timestamp":1000})");
            return value;
        },[](auto const&) {});
        Await([&]{auto value=io->Latest();return value&&value->sequence==1;},"First snapshot not published");
        auto primary=io->Latest(),secondary=io->Latest();
        Check(primary==secondary && primary->panel.GetNamedNumber(L"version")==1,"Independent consumers read a worker-parsed agile snapshot");
        readBlocked->Wait();
        auto start=GetTickCount64();
        for(unsigned i=0;i<2000;i++) {
            primary=io->Latest(primary);io->Log(L"bounded diagnostic");io->Status(L"taskee-status.txt",std::to_wstring(i));
        }
        auto elapsed=GetTickCount64()-start;
        printf("Blocked-reader consumer operations: %llu ms\n",elapsed);
        Check(elapsed<250 && primary->sequence==1,"Blocked snapshot IO does not block cached UI reads or diagnostic enqueueing");
        Check(readThread.load()!=consumer,"Snapshot reading and JSON parsing run off the consumer thread");
        start=GetTickCount64();io->Stop();
        Check(GetTickCount64()-start<100 && !io->Finished(),"Stopping never joins a blocked reader on the consumer thread");
        releaseRead->Set();Await([&]{return io->Finished();},"Reader did not stop after IO completed");
        Check(secondary->sequence==1 && secondary->panel.GetNamedNumber(L"timestamp")==1000,"Published snapshots remain immutable after newer reads");

        auto writeBlocked=std::make_shared<Signal>(),releaseWrite=std::make_shared<Signal>();
        std::atomic<unsigned> writes{},maxBatch{};std::atomic<DWORD> writeThread{};std::wstring finalStatus;
        auto writer=taskee::SessionIo::Start([] {return std::make_shared<taskee::SessionSnapshot>();},[&](taskee::SessionOutput const& batch) {
            writeThread=GetCurrentThreadId();unsigned count=++writes;
            if(count==1) {writeBlocked->Set();releaseWrite->Wait();}
            maxBatch=std::max(maxBatch.load(),static_cast<unsigned>(batch.logs.size()));
            if(auto found=batch.statuses.find(L"taskee-status.txt");found!=batch.statuses.end()) finalStatus=found->second;
        });
        writer->Log(L"start writer");writeBlocked->Wait();
        auto beforeBlockedWrite=writer->Latest();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        Check(writer->Latest()!=beforeBlockedWrite,"A blocked log writer does not stop live snapshot publication");
        start=GetTickCount64();
        for(unsigned i=0;i<2000;i++) {writer->Log(L"queued while disk is blocked");writer->Status(L"taskee-status.txt",std::to_wstring(i));}
        writer->Stop();
        printf("Blocked-writer consumer operations and stop: %llu ms\n",GetTickCount64()-start);
        Check(GetTickCount64()-start<250 && !writer->Finished(),"Blocked diagnostic writes do not block the UI or shutdown");
        releaseWrite->Set();Await([&]{return writer->Finished();},"Writer did not stop after IO completed");
        Check(maxBatch<=257 && finalStatus==L"1999","Log output is bounded and status writes coalesce to the latest value");
        Check(writeThread.load()!=consumer,"All diagnostic file writes run off the consumer thread");

        wchar_t temporary[MAX_PATH]{};GetTempPathW(MAX_PATH,temporary);
        auto directory=std::filesystem::path(temporary)/(L"Taskee-io-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
        std::filesystem::create_directory(directory);
        struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove_all(path,error);}} cleanup{directory};
        std::wstring eventName=L"Local\\Taskee.IoTest."+std::to_wstring(GetCurrentProcessId());
        winrt::handle stop(CreateEventW(nullptr,TRUE,FALSE,eventName.c_str()));
        {std::ofstream file(directory/L"taskee-owner.txt");file<<GetCurrentProcessId();}
        {std::wofstream file(directory/L"taskee-event.txt");file<<eventName;}
        std::wstring mappingName=eventName+L".Data",gateName=eventName+L".Gate";
        winrt::handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,1048576,mappingName.c_str()));
        winrt::handle mutex(CreateMutexW(nullptr,FALSE,gateName.c_str()));
        auto memory=static_cast<unsigned char*>(MapViewOfFile(mapping.get(),FILE_MAP_READ|FILE_MAP_WRITE,0,0,1048576));
        winrt::check_bool(memory!=nullptr);
        struct View {void* value;~View(){UnmapViewOfFile(value);}} view{memory};
        uint32_t magic=0x5441534b,version=1;memcpy(memory,&magic,4);memcpy(memory+4,&version,4);
        {std::wofstream file(directory/L"taskee-ipc.txt");file<<mappingName<<L'\n'<<gateName<<L'\n';}
        auto put=[&](std::string const& contents) {
            if(WaitForSingleObject(mutex.get(),1000)!=WAIT_OBJECT_0) throw std::runtime_error("Fixture channel busy");
            uint32_t length=static_cast<uint32_t>(contents.size());uint64_t sequence{};memcpy(&sequence,memory+72,8);++sequence;
            if(length<=262144) memcpy(memory+96,contents.data(),length);
            memcpy(memory+72,&sequence,8);memcpy(memory+64,&length,4);ReleaseMutex(mutex.get());
        };
        put(R"({"version":1,"timestamp":1000,"value":"old"})");
        auto files=taskee::SessionIo::Open(directory.wstring()+L"\\");
        Await([&]{auto value=files->Latest();return value&&value->panel;},"Memory snapshot not published");
        auto original=files->Latest();
        Check(original->lifetime&&original->lifetime->owner&&original->lifetime->stop,"Owner and stop handles initialize on the worker");
        put("invalid json");
        Await([&]{auto value=files->Latest();return value&&!value->error.empty();},"Invalid JSON was not diagnosed");
        Check(files->Latest()->sequence==original->sequence && files->Latest()->panel==original->panel,"Malformed snapshots retain the last good snapshot for freshness validation");
        put(R"({"version":1,"timestamp":2000,"value":"new"})");
        Await([&]{auto value=files->Latest();return value&&value->timestamp==2000&&value->error.empty();},"Snapshot did not recover");
        Check(original->panel.GetNamedString(L"value")==L"old"&&files->Latest()->sequence>original->sequence,"A new valid snapshot recovers without changing a retained snapshot");
        put(R"({"version":1,"timestamp":-1})");
        Await([&]{auto value=files->Latest();return value&&!value->error.empty();},"Invalid timestamp was not rejected");
        Check(files->Latest()->timestamp==2000,"Invalid timestamps cannot replace the last good snapshot");
        put(std::string(262145,'x'));
        Await([&]{auto value=files->Latest();return value&&value->error.find(L"262144")!=std::wstring::npos;},"Oversized snapshot was not rejected");
        Check(files->Latest()->timestamp==2000,"Oversized snapshots are bounded before JSON allocation and parsing");
        files->Status(L"taskee-status-4660.txt",L"Connected · memory status");
        taskee::PanelChannel observer(mappingName,gateName);
        Await([&]{std::wstring message;return observer.ReadStatus(4660,message)&&message==L"Connected · memory status";},"Memory status not published");
        Check(!std::filesystem::exists(directory/L"panel.json") && !std::filesystem::exists(directory/L"taskee-status-4660.txt"),"Live readings and status need no snapshot or status files");
        SetEvent(stop.get());Await([&]{return files->Finished();},"Stop event did not end the session worker");
        Check(files->Latest()->ended,"The session worker exits when its controller signals stop");
        printf("%u session IO checks passed.\n",checks);return 0;
    } catch(winrt::hresult_error const& error) {
        fwprintf(stderr,L"FAIL 0x%08X %s\n",static_cast<unsigned>(error.code().value),error.message().c_str());return 1;
    } catch(std::exception const& error) {fprintf(stderr,"FAIL %s\n",error.what());return 1;}
}
