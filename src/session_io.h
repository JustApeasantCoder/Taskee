#pragma once
#include <windows.h>
#include <winrt/Windows.Data.Json.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace taskee {
struct SessionLifetime {
    winrt::handle owner,stop;
};
struct SessionSnapshot {
    // JsonObject is agile. The worker never mutates a published object.
    winrt::Windows::Data::Json::JsonObject panel{nullptr};
    std::shared_ptr<const SessionLifetime> lifetime;
    ULONGLONG timestamp{},sequence{};
    std::wstring error;
    bool ended{};
};
struct SessionOutput {
    std::deque<std::wstring> logs;
    std::map<std::wstring,std::wstring> statuses;
};
// One memory-reader worker and an independent diagnostic writer per DLL
// session, shared by all taskbars. Dispatchers never wait for either worker.
class SessionIo : public std::enable_shared_from_this<SessionIo> {
public:
    using Reader=std::function<std::shared_ptr<const SessionSnapshot>()>;
    using Writer=std::function<void(SessionOutput const&)>;
    using StatusWriter=std::function<bool(std::map<std::wstring,std::wstring> const&)>;
    static std::shared_ptr<SessionIo> Start(Reader reader,Writer writer,StatusWriter statuses={});
    static std::shared_ptr<SessionIo> Open(std::wstring const& directory);
    std::shared_ptr<const SessionSnapshot> Latest(std::shared_ptr<const SessionSnapshot> previous={}) noexcept;
    void Log(std::wstring message) noexcept;
    void Status(std::wstring filename,std::wstring message) noexcept;
    void Stop() noexcept;
    bool Finished() const noexcept {return finished.load() && writerFinished.load();}
private:
    SessionIo(Reader reader,Writer writer,StatusWriter statuses):read(std::move(reader)),write(std::move(writer)),statusWrite(std::move(statuses)) {}
    void Run() noexcept;
    void RunWriter() noexcept;
    void FlushStatuses();
    void Flush();
    Reader read;
    Writer write;
    StatusWriter statusWrite;
    bool separateStatus{};
    std::mutex gate;
    std::condition_variable wake;
    std::shared_ptr<const SessionSnapshot> latest;
    SessionOutput output;
    std::atomic<bool> stopping{},finished{},writerFinished{};
    std::atomic<unsigned> dropped{};
};
}
