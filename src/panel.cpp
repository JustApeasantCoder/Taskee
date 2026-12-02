// The COM diagnostics plumbing follows TaskbarWidgets (MIT; see THIRD-PARTY.md).
#define DllGetClassObject TaskeeSdkDllGetClassObject
#define DllCanUnloadNow TaskeeSdkDllCanUnloadNow
#include <windows.h>
#include <ocidl.h>
#include <xamlom.h>
#include <windows.ui.xaml.hosting.desktopwindowxamlsource.h>
#undef DllGetClassObject
#undef DllCanUnloadNow
#undef GetCurrentTime
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.Data.Json.h>
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "layout_policy.h"
#include "history_tooltip.h"
#include "session_io.h"
#include "reading_presentation.h"

namespace x = winrt::Windows::UI::Xaml;
namespace c = x::Controls;
namespace f = winrt::Windows::Foundation;
namespace u = winrt::Windows::UI::Core;
static HMODULE module;
static std::shared_ptr<taskee::SessionIo> sessionIo;
static constexpr CLSID TapId = {0x9e2a5b72,0x2be3,0x4ac1,{0x97,0x6f,0x3c,0x95,0x85,0x0b,0xe6,0xf1}};
static x::FrameworkElement FindFrame(x::FrameworkElement const& weather);
static x::FrameworkElement FindType(x::DependencyObject const& root,wchar_t const* name);
static void QueueTaskbar(x::FrameworkElement const& frame,InstanceHandle frameHandle);
static void QueueTaskbarRemoval(InstanceHandle handle);
static void VisualAdded(InstanceHandle handle);

static std::wstring FilePath(wchar_t const* name) {
    wchar_t path[32768]{};
    GetModuleFileNameW(module, path, ARRAYSIZE(path));
    std::wstring result(path);
    return result.substr(0, result.find_last_of(L"\\/") + 1) + name;
}

static void Log(std::wstring const& message) noexcept {
    if(sessionIo) sessionIo->Log(message);
}

class Watcher : public winrt::implements<Watcher, IVisualTreeServiceCallback2, winrt::non_agile> {
    winrt::com_ptr<IXamlDiagnostics> diagnostics;
    std::mutex treeMutex;
    taskee::VisualTreeAncestry tree;
public:
    explicit Watcher(winrt::com_ptr<IUnknown> const& site) : diagnostics(site.as<IXamlDiagnostics>()) {}
    InstanceHandle HandleOf(x::FrameworkElement const& item) {
        InstanceHandle handle{};
        winrt::check_hresult(diagnostics->GetHandleFromIInspectable(
            reinterpret_cast<::IInspectable*>(winrt::get_abi(item)),&handle));
        return handle;
    }
    std::vector<InstanceHandle> Ancestors(x::FrameworkElement const& item) {
        auto handle=HandleOf(item);
        std::lock_guard lock(treeMutex);
        auto path=tree.Path(handle);
        return {path.begin(),path.end()};
    }
    HWND HostFor(x::FrameworkElement const& item) {
        auto path=Ancestors(item);
        if(path.empty()) return nullptr;
        f::IInspectable root;
        winrt::check_hresult(diagnostics->GetIInspectableFromHandle(path.back(),
            reinterpret_cast<::IInspectable**>(winrt::put_abi(root))));
        auto source=root.try_as<IDesktopWindowXamlSourceNative>();
        if(!source) return nullptr;
        HWND host{};
        winrt::check_hresult(source->get_WindowHandle(&host));
        return host?GetAncestor(host,GA_ROOT):nullptr;
    }
    void Start() {
        AddRef();
        std::thread([this] {
            try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            // Wait for file initialization on this subscription worker, never
            // on Explorer's dispatcher, before enumerating the initial tree.
            while(!sessionIo->Latest()) {
                if(sessionIo->Finished()) throw winrt::hresult_error(E_FAIL,L"Session IO initialization failed");
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            HRESULT hr = diagnostics.as<IVisualTreeService3>()->AdviseVisualTreeChange(this);
            Log(L"AdviseVisualTreeChange=" + std::to_wstring(static_cast<unsigned>(hr)));
            winrt::uninit_apartment();
            } catch (...) {Log(L"Diagnostics subscription failed="+std::to_wstring(static_cast<unsigned>(winrt::to_hresult())));}
            Release();
        }).detach();
    }
    void Stop() {
        AddRef();
        std::thread([this] {
            try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            auto hr=diagnostics.as<IVisualTreeService3>()->UnadviseVisualTreeChange(this);
            Log(L"UnadviseVisualTreeChange="+std::to_wstring(static_cast<unsigned>(hr)));
            winrt::uninit_apartment();
            } catch (...) {Log(L"Diagnostics unsubscribe failed="+std::to_wstring(static_cast<unsigned>(winrt::to_hresult())));}
            Release();
        }).detach();
    }
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation,
        VisualElement element, VisualMutationType mutation) noexcept override {
        try {
            if(mutation==Remove) {
                {std::lock_guard lock(treeMutex);tree.Removed(element.Handle);}
                QueueTaskbarRemoval(element.Handle);return S_OK;
            }
            if (mutation != Add) return S_OK;
            {std::lock_guard lock(treeMutex);tree.Added(element.Handle,relation.Parent);}
            VisualAdded(element.Handle);
            f::IInspectable object;
            winrt::check_hresult(diagnostics->GetIInspectableFromHandle(element.Handle,
                reinterpret_cast<::IInspectable**>(winrt::put_abi(object))));
            auto framework = object.try_as<x::FrameworkElement>();
            std::wstring type(element.Type ? element.Type : L"");
            if (framework && (type == L"Taskbar.TaskbarFrame" || type == L"Taskbar.AugmentedEntryPointButton" ||
                type == L"SystemTray.SystemTrayFrame" || framework.Name()==L"TaskbarFrameRepeater")) {
                Log(L"TREE parent=" + std::to_wstring(relation.Parent) + L" handle=" +
                    std::to_wstring(element.Handle) + L" type=" + type + L" name=" +
                    framework.Name().c_str() + L" width=" + std::to_wstring(framework.ActualWidth()) +
                    L" height=" + std::to_wstring(framework.ActualHeight()));
            }
            if (framework && (type==L"Taskbar.AugmentedEntryPointButton" || type==L"Taskbar.TaskbarFrame" ||
                type==L"SystemTray.SystemTrayFrame" || framework.Name()==L"TaskbarFrameRepeater" || framework.Name()==L"RootGrid")) {
                auto frame=FindFrame(framework);
                if(!frame && framework.XamlRoot()) frame=FindType(framework.XamlRoot().Content(),L"Taskbar.TaskbarFrame");
                if(frame) QueueTaskbar(frame,HandleOf(frame));
            }
        } catch (...) { Log(L"TREE error=" + std::to_wstring(static_cast<unsigned>(winrt::to_hresult()))); }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnElementStateChanged(InstanceHandle, VisualElementState, LPCWSTR) noexcept override {
        return S_OK;
    }
};
static winrt::com_ptr<Watcher> watcher;

struct Reservation {
    HWND window{};
    x::FrameworkElement weather{nullptr};
    x::FrameworkElement repeater{nullptr};
    x::FrameworkElement tray{nullptr};
    x::FrameworkElement frame{nullptr};
    // The element whose margin reserves the stats region: the whole repeater
    // (right margin) when the tray sits outside it, or the repeater item that
    // hosts the tray (left margin) on builds that place the tray inside it.
    x::FrameworkElement spacer{nullptr};
    bool spacerOnLeft{};
    c::Grid grid{nullptr};
    c::Border panel{nullptr};
    x::DispatcherTimer timer{nullptr};
    x::Thickness originalMargin{};
    double expectedSlotRight{};
    double width{320};
    ULONGLONG started{};
    std::shared_ptr<const taskee::SessionSnapshot> snapshot;
    unsigned tick{};
    bool attached{};
    bool failed{}, stopped{};
    ULONGLONG lastTick{},lastSequence{},lastSlowLog{};
    std::wstring hiddenReason;
    bool visible{};
    bool stale{};
    taskee::LayoutValidation validation;
    taskee::BindingTicket binding{};
    std::vector<InstanceHandle> controls;
    ULONGLONG stableSince{};
    double anchorCandidate{};
    double trayGap{12};
    std::wstring layout;
    std::vector<c::TextBlock> texts;
    std::vector<std::shared_ptr<taskee::HistoryTooltip>> historyTips;
    std::vector<c::StackPanel> columns;
    double opacity{1};
    winrt::event_token tickToken{};
};
static std::mutex bindingMutex;
struct TaskbarSlot {
    taskee::TaskbarBinding binding;
    std::shared_ptr<Reservation> reservation;
};
static std::map<HWND,TaskbarSlot> taskbars;
static std::set<InstanceHandle> observedFrames;
static std::set<InstanceHandle> removedFrames;
static std::map<InstanceHandle,unsigned> frameGenerations;
static bool sessionStopped{};
namespace j=winrt::Windows::Data::Json;
static void VisualAdded(InstanceHandle handle) {
    std::lock_guard lock(bindingMutex);removedFrames.erase(handle);
}

static x::FrameworkElement FindName(x::DependencyObject const& root, wchar_t const* name) {
    if (auto item = root.try_as<x::FrameworkElement>(); item && item.Name() == name) return item;
    int count = x::Media::VisualTreeHelper::GetChildrenCount(root);
    for (int i=0; i<count; ++i) {
        auto found = FindName(x::Media::VisualTreeHelper::GetChild(root, i), name);
        if (found) return found;
    }
    return nullptr;
}
static x::FrameworkElement FindFrame(x::FrameworkElement const& weather) {
    x::DependencyObject current = weather;
    while (current) {
        if (winrt::get_class_name(current) == L"Taskbar.TaskbarFrame") return current.as<x::FrameworkElement>();
        current = x::Media::VisualTreeHelper::GetParent(current);
    }
    return nullptr;
}
static x::FrameworkElement FindType(x::DependencyObject const& root, wchar_t const* name) {
    if (winrt::get_class_name(root)==name) return root.try_as<x::FrameworkElement>();
    int count=x::Media::VisualTreeHelper::GetChildrenCount(root);
    for (int i=0;i<count;++i) {
        auto found=FindType(x::Media::VisualTreeHelper::GetChild(root,i),name);
        if (found) return found;
    }
    return nullptr;
}
static f::Rect Bounds(x::FrameworkElement const& item, x::FrameworkElement const& frame) {
    return item.TransformToVisual(frame).TransformBounds({0,0,
        static_cast<float>(item.ActualWidth()),static_cast<float>(item.ActualHeight())});
}
static std::wstring Describe(f::Rect const& rect) {
    return L"x="+std::to_wstring(rect.X)+L" w="+std::to_wstring(rect.Width);
}
static x::Thickness Reserved(x::Thickness margin,bool left,double amount) {
    if(left) margin.Left+=amount; else margin.Right+=amount;
    return margin;
}
static double ReservedAmount(x::Thickness const& margin,x::Thickness const& original,bool left) {
    return left?margin.Left-original.Left:margin.Right-original.Right;
}
// Newer Windows 11 builds host the system tray as the repeater's last item.
// Shrinking the repeater then moves the tray too, so the reservation must be
// made on that item instead, between Weather and the tray.
static x::FrameworkElement RepeaterItemFor(x::FrameworkElement const& element,x::FrameworkElement const& repeater) {
    x::DependencyObject current=element;
    while(current) {
        auto parent=x::Media::VisualTreeHelper::GetParent(current);
        if(parent && parent==repeater) return current.try_as<x::FrameworkElement>();
        current=parent;
    }
    return nullptr;
}
static bool IsTaskbar(HWND window) {
    DWORD pid{};GetWindowThreadProcessId(window,&pid);
    wchar_t name[64]{};GetClassNameW(window,name,ARRAYSIZE(name));
    return pid==GetCurrentProcessId() &&
        (wcscmp(name,L"Shell_TrayWnd")==0 || wcscmp(name,L"Shell_SecondaryTrayWnd")==0);
}
static HWND TaskbarForFrame(x::FrameworkElement const& frame) {
    // GetBoundingRectangle inside an Explorer XAML island uses a local origin
    // (0,0), even when the island is elsewhere on screen. Resolve its actual
    // HWND instead; equal-width monitors and shared dispatchers stay distinct.
    HWND window=watcher->HostFor(frame);
    return window && IsTaskbar(window)?window:nullptr;
}
static unsigned MonitorNumber(HWND window) {
    struct Monitor {HMONITOR handle;RECT rect;bool primary;};
    std::vector<Monitor> monitors;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR handle,HDC,LPRECT,LPARAM parameter)->BOOL {
        MONITORINFO info{sizeof(info)};
        if(GetMonitorInfoW(handle,&info)) reinterpret_cast<std::vector<Monitor>*>(parameter)->push_back({handle,info.rcMonitor,(info.dwFlags&MONITORINFOF_PRIMARY)!=0});
        return TRUE;
    },reinterpret_cast<LPARAM>(&monitors));
    std::sort(monitors.begin(),monitors.end(),[](auto const& a,auto const& b) {
        if(a.primary!=b.primary) return a.primary;
        if(a.rect.left!=b.rect.left) return a.rect.left<b.rect.left;
        return a.rect.top<b.rect.top;
    });
    auto current=MonitorFromWindow(window,MONITOR_DEFAULTTONULL);
    for(size_t i=0;i<monitors.size();++i) if(monitors[i].handle==current) return static_cast<unsigned>(i+1);
    return 0;
}
static void WriteStatus(std::wstring const& message,HWND window=nullptr) {
    std::wstring filename=window?L"taskee-status-"+std::to_wstring(reinterpret_cast<uintptr_t>(window))+L".txt":L"taskee-status.txt";
    if(sessionIo) sessionIo->Status(std::move(filename),message);
}
static void Hidden(std::shared_ptr<Reservation> const& state,std::wstring const& reason) {
    if(state->hiddenReason!=reason) {
        Log(L"PANEL_HIDE hwnd="+std::to_wstring(reinterpret_cast<uintptr_t>(state->window))+L" reason="+reason);
        state->hiddenReason=reason;
    }
    state->visible=false;
}
static void Restore(std::shared_ptr<Reservation> const& state,std::wstring const& reason) {
    Hidden(state,reason);
    for(auto const& tip:state->historyTips) if(tip) tip->Close();
    if (!state->attached) return;
    state->panel.Opacity(0);state->panel.IsHitTestVisible(false);
    try {
        uint32_t index{};
        if (state->grid.Children().IndexOf(state->panel, index)) state->grid.Children().RemoveAt(index);
    } catch(...) {Log(L"Old panel could not be removed; restoring the reserved margin independently");}
    state->spacer.Margin(state->originalMargin);
    state->attached = false;
    state->stableSince=0;
    state->validation.Reset();
    auto margin=state->spacer.Margin();
    bool exact=margin.Left==state->originalMargin.Left && margin.Right==state->originalMargin.Right && margin.Top==state->originalMargin.Top && margin.Bottom==state->originalMargin.Bottom;
    Log(L"RESTORED exactMargin="+std::to_wstring(exact)+L" reason="+reason);
}
static void Detach(std::shared_ptr<Reservation> const& state,std::wstring const& reason=L"attachment abandoned") {
    if(!state || state->stopped) return;
    state->stopped=true;
    // Removed elements may no longer accept XAML operations. Always release
    // the timer and handles even when restoring their obsolete tree fails.
    try {Restore(state,reason);} catch(...) {Log(L"Obsolete taskbar tree could not be restored");}
    if(state->timer) {try {state->timer.Stop();state->timer.Tick(state->tickToken);} catch(...) { }}
    state->snapshot.reset();
    state->texts.clear();state->historyTips.clear();state->columns.clear();state->panel=nullptr;state->weather=nullptr;
    state->repeater=nullptr;state->spacer=nullptr;state->tray=nullptr;state->frame=nullptr;state->grid=nullptr;state->timer=nullptr;
}
static x::Media::SolidColorBrush Brush(winrt::hstring const& hex) {
    std::wstring text(hex); if(text.size()!=7 && text.size()!=9) text=L"#D8E3EF";
    auto color=static_cast<unsigned long>(std::stoul(text.substr(1),nullptr,16));
    return x::Media::SolidColorBrush(winrt::Windows::UI::Color{
        static_cast<uint8_t>(text.size()==9 ? color>>24 : 255),static_cast<uint8_t>(color>>16),static_cast<uint8_t>(color>>8),static_cast<uint8_t>(color)});
}
static double Bounded(j::JsonObject const& object,wchar_t const* name,double fallback,double min,double max) {
    double value=object.GetNamedNumber(name,fallback);return std::isfinite(value)?std::clamp(value,min,max):fallback;
}
static void UpdatePanel(std::shared_ptr<Reservation> const& state,j::JsonObject const& snapshot,bool stale=false) {
    auto appearance=snapshot.GetNamedObject(L"appearance");
    auto columns=snapshot.GetNamedArray(L"columns");
    if(columns.Size()>32) throw winrt::hresult_invalid_argument();
    std::wstring layout(snapshot.GetNamedString(L"layoutKey"));
    bool rebuild=layout!=state->layout;
    auto panel=state->panel;
    double padding=Bounded(appearance,L"padding",10,0,24),gap=Bounded(appearance,L"columnGap",18,0,48),rowGap=Bounded(appearance,L"rowGap",1,0,8);
    bool separators=appearance.GetNamedBoolean(L"separators",false), fixed=appearance.GetNamedBoolean(L"fixedWidths",true), tooltips=appearance.GetNamedBoolean(L"tooltips",true);
    state->opacity=Bounded(appearance,L"opacity",1,.25,1);
    if(rebuild) {
        for(auto const& tip:state->historyTips) if(tip) tip->Close();
        state->historyTips.clear();
        state->texts.clear();state->columns.clear();
        c::StackPanel horizontal;horizontal.Orientation(c::Orientation::Horizontal);
        panel.Padding({padding,1,padding,1});panel.Background(Brush(appearance.GetNamedString(L"background",L"#00000000")));
        panel.CornerRadius({Bounded(appearance,L"radius",5,0,16)});
        for(uint32_t i=0;i<columns.Size();i++) {
            auto entries=columns.GetObjectAt(i).GetNamedArray(L"items");
            if(entries.Size()>3) throw winrt::hresult_invalid_argument();
            if(i>0 && separators) { c::Border separator;separator.Width(1);separator.Height(30);separator.Background(Brush(L"#506077"));separator.Opacity(.4);separator.Margin({gap/2,0,gap/2,0});horizontal.Children().Append(separator); }
            c::StackPanel rows;rows.VerticalAlignment(x::VerticalAlignment::Center);rows.Margin({i>0&&!separators?gap:0,0,0,0});
            for(uint32_t k=0;k<entries.Size();k++) {
                c::TextBlock text;text.FontFamily(x::Media::FontFamily(appearance.GetNamedString(L"font",L"Segoe UI")));
                double fit=(std::min(44.0,state->frame.ActualHeight()-4)-2-(entries.Size()-1)*rowGap)/std::max(1u,entries.Size())/1.35;
                text.FontSize(std::min(Bounded(appearance,L"fontSize",11,8,20),fit));
                auto weight=appearance.GetNamedString(L"weight",L"Medium");uint16_t numeric=weight==L"Bold"?700:weight==L"SemiBold"?600:weight==L"Normal"?400:500;
                text.FontWeight(winrt::Windows::UI::Text::FontWeight{numeric});text.TextWrapping(x::TextWrapping::NoWrap);text.Margin({0,0,0,k+1<entries.Size()?rowGap:0});
                rows.Children().Append(text);state->texts.push_back(text);
                state->historyTips.push_back(nullptr);
            }
            horizontal.Children().Append(rows);state->columns.push_back(rows);
        }
        panel.Child(horizontal);state->layout=layout;
    }
    uint32_t n=0;
    for(uint32_t i=0;i<columns.Size();i++) {
        auto entries=columns.GetObjectAt(i).GetNamedArray(L"items");double widest=0;
        for(uint32_t k=0;k<entries.Size();k++) {
            auto item=entries.GetObjectAt(k);auto text=state->texts.at(n);auto& tip=state->historyTips.at(n++);auto label=item.GetNamedString(L"label",L"");
            taskee::PresentReading(text,tip,item,tooltips,stale,Log);
            text.Foreground(Brush(stale?winrt::hstring(L"#98A4B9"):item.GetNamedString(L"color",L"#D8E3EF")));
            text.Measure({10000,100});widest=std::max(widest,static_cast<double>(text.DesiredSize().Width));
            if(fixed) {
                auto actual=text.Text();text.Text(std::wstring(label)+(label.empty()?L"":L"  ")+std::wstring(item.GetNamedString(L"widthHint",L"999.9 MB/s")));text.Measure({10000,100});widest=std::max(widest,static_cast<double>(text.DesiredSize().Width));text.Text(actual);
            }
        }
        if(!rebuild && std::isfinite(state->columns[i].Width())) {
            if(stale) widest=state->columns[i].Width();
            else if(fixed) widest=std::max(widest,state->columns[i].Width());
        }
        state->columns[i].Width(std::ceil(widest));
    }
    panel.Height(std::min(44.0,state->frame.ActualHeight()-4));
    panel.Child().as<x::FrameworkElement>().Measure({10000,44});
    double wanted=panel.Child().as<x::FrameworkElement>().DesiredSize().Width+padding*2;
    double minimum=Bounded(appearance,L"minimumWidth",0,0,600),maximum=Bounded(appearance,L"maximumWidth",620,std::max(100.0,minimum),1200);
    double width=taskee::PanelWidth(wanted,minimum,maximum,state->expectedSlotRight);
    if(width<=0) {Restore(state,L"insufficient taskbar space");WriteStatus(L"Waiting for enough taskbar space",state->window);return;}
    if(rebuild||std::abs(width-state->width)>1 || !state->attached || std::abs(panel.Margin().Left-(state->expectedSlotRight-width))>.5) {
        state->width=width;panel.Width(width);panel.Margin({state->expectedSlotRight-width,0,0,0});
        x::Media::RectangleGeometry clip;clip.Rect({0,0,static_cast<float>(width),static_cast<float>(panel.Height())});panel.Clip(clip);
        state->spacer.Margin(Reserved(state->originalMargin,state->spacerOnLeft,width+8));
        if(!state->attached) {state->grid.Children().Append(panel);state->attached=true;}
        panel.Opacity(0);
        Hidden(state,L"layout settling");
        Log(L"LAYOUT width="+std::to_wstring(width)+L" columns="+std::to_wstring(columns.Size()));
    }
}
static void Sample(std::shared_ptr<Reservation> const& state) {
    if(state->stopped) return;
    auto now=GetTickCount64();
    if(state->lastTick && now-state->lastTick>2000) Log(L"UI_TICK_GAP hwnd="+std::to_wstring(reinterpret_cast<uintptr_t>(state->window))+L" ms="+std::to_wstring(now-state->lastTick));
    state->lastTick=now;
    state->snapshot=sessionIo->Latest(state->snapshot);
    auto lifetime=state->snapshot?state->snapshot->lifetime:nullptr;
    bool stopping = lifetime && lifetime->stop && WaitForSingleObject(lifetime->stop.get(), 0) != WAIT_TIMEOUT;
    bool exited = lifetime && lifetime->owner && WaitForSingleObject(lifetime->owner.get(), 0) != WAIT_TIMEOUT;
    bool ended=state->snapshot && state->snapshot->ended;
    if(stopping || exited || ended) {
        bool first;
        {std::lock_guard lock(bindingMutex);first=!sessionStopped;sessionStopped=true;for(auto& [window,slot]:taskbars) slot.binding.Stop();}
        Detach(state,stopping?L"stop event signaled":exited?L"owner process exited":state->snapshot->error.empty()?L"session IO worker ended":state->snapshot->error);
        if(first && watcher) watcher->Stop();
        sessionIo->Stop();
        return;
    }
    if(!IsTaskbar(state->window)) {Detach(state,L"taskbar window removed");return;}
    auto cached=state->snapshot;
    if(!cached || !cached->panel) {
        Restore(state,L"waiting for readable snapshot");WriteStatus(L"Waiting for fresh app data · spacing restored",state->window);return;
    }
    auto snapshot=cached->panel;
    auto timestamp=cached->timestamp;
    FILETIME ft{};GetSystemTimeAsFileTime(&ft);ULARGE_INTEGER value;value.LowPart=ft.dwLowDateTime;value.HighPart=ft.dwHighDateTime;
    ULONGLONG unixMs=value.QuadPart/10000-11644473600000ULL;
    bool stale=unixMs>timestamp+5000 || timestamp>unixMs+5000;
    bool freshnessChanged=stale!=state->stale;
    if(freshnessChanged) Log((stale?L"SNAPSHOT_STALE hwnd=":L"SNAPSHOT_FRESH hwnd=")+std::to_wstring(reinterpret_cast<uintptr_t>(state->window))+L" ageMs="+std::to_wstring(static_cast<LONGLONG>(unixMs)-static_cast<LONGLONG>(timestamp))+L" action="+(stale?L"show-unavailable":L"resume-readings"));
    state->stale=stale;
    unsigned number=MonitorNumber(state->window);
    if(!snapshot.GetNamedBoolean(L"enabled",false) || snapshot.GetNamedArray(L"columns").Size()==0 ||
        !taskee::MonitorSelected(number,snapshot.GetNamedBoolean(L"secondMonitor",false),snapshot.GetNamedBoolean(L"thirdMonitor",false))) {
        Restore(state,L"display disabled or monitor unselected");state->failed=false;WriteStatus(L"Taskbar display is off · original spacing restored",state->window);return;
    }
    if(state->failed) return;
    if(!state->attached) {
        auto weather=state->weather?Bounds(state->weather,state->frame):f::Rect{};
        double anchor=weather.Width>0?weather.X+weather.Width:Bounds(state->tray,state->frame).X-12;
        if(!state->stableSince || std::abs(anchor-state->anchorCandidate)>.5) {state->anchorCandidate=anchor;state->stableSince=GetTickCount64();}
        if(GetTickCount64()-state->stableSince<1000) {WriteStatus(L"Waiting for taskbar layout to settle",state->window);return;}
        state->expectedSlotRight=anchor;
        state->trayGap=std::clamp(static_cast<double>(Bounds(state->tray,state->frame).X)-anchor,0.0,60.0);
    } else {
        // The tray grows/shrinks as status icons appear. Follow its edge instead
        // of retaining a screen coordinate captured at startup.
        state->expectedSlotRight=Bounds(state->tray,state->frame).X-state->trayGap;
    }
    // A cached snapshot needs no repeated text measurement or tooltip rebuild.
    // Geometry still follows tray changes on every UI tick.
    if(!state->attached || state->lastSequence!=cached->sequence || freshnessChanged ||
        std::abs(state->panel.Margin().Left-(state->expectedSlotRight-state->width))>.5) {
        UpdatePanel(state,snapshot,stale);state->lastSequence=cached->sequence;
    }
    if(!state->attached) return;
    auto slot = state->weather?Bounds(state->weather,state->frame):f::Rect{};
    auto stats = Bounds(state->panel,state->frame);
    auto repeater = state->repeater;
    int overlaps{}; int buttons{}; int overflowButtons{}; float nearestRight{};
    if (repeater) {
        auto count = x::Media::VisualTreeHelper::GetChildrenCount(repeater);
        for (int i=0;i<count;++i) {
            auto child = x::Media::VisualTreeHelper::GetChild(repeater,i).try_as<x::FrameworkElement>();
            if (!child || child.Visibility() != x::Visibility::Visible) continue;
            auto type=winrt::get_class_name(child);
            if (type!=L"Taskbar.TaskListButton" && type!=L"Taskbar.OverflowToggleButton") {
                if (std::wstring(type).find(L"Overflow")!=std::wstring::npos) ++overflowButtons;
                if (state->tick==16) Log(L"CONTROL type="+std::wstring(type)+L" name="+
                    child.Name().c_str()+L" automation="+x::Automation::AutomationProperties::GetName(child).c_str()+
                    L" "+Describe(Bounds(child,state->frame)));
                continue;
            }
            auto b = Bounds(child,state->frame);
            if (b.Width<=0 || b.X<0 || b.X>=state->frame.ActualWidth()) continue;
            if(type==L"Taskbar.OverflowToggleButton") ++overflowButtons;else ++buttons;
            nearestRight=std::max(nearestRight,b.X+b.Width);
            if (b.X<stats.X+stats.Width-1 && b.X+b.Width>stats.X+1) ++overlaps;
        }
    }
    bool weatherOverlap=slot.Width>0 && slot.X<stats.X+stats.Width-1 && slot.X+slot.Width>stats.X+1;
    bool outside=stats.X<0 || stats.X+stats.Width>state->expectedSlotRight+1;
    bool held=std::abs(ReservedAmount(state->spacer.Margin(),state->originalMargin,state->spacerOnLeft)-state->width-8)<0.1;
    auto tray=Bounds(state->tray,state->frame);
    bool trayOverlap=stats.X+stats.Width>tray.X+1;
    bool good=!overlaps && !weatherOverlap && !outside && held && !trayOverlap;
    if(!good) {
        Hidden(state,L"layout overlap or reservation moved");
        for(auto const& tip:state->historyTips) if(tip) tip->Close();
    } else if(!state->visible) {
        Log(L"PANEL_SHOW hwnd="+std::to_wstring(reinterpret_cast<uintptr_t>(state->window))+L" previousReason="+state->hiddenReason);
        state->hiddenReason.clear();state->visible=true;
    }
    state->panel.Opacity(good ? state->opacity : 0.0);
    state->panel.IsHitTestVisible(good);
    std::wstring status=good?L"Connected · native taskbar space reserved":L"Waiting for taskbar layout";
    if(good && stale) status=L"Connected · waiting for fresh readings";
    status+=L"\nWidth="+std::to_wstring(state->width)+L" DIP; overlaps="+std::to_wstring(overlaps)+L"; weatherOverlap="+std::to_wstring(weatherOverlap)+L"; trayOverlap="+std::to_wstring(trayOverlap);
    WriteStatus(status,state->window);
    if (state->tick++%40 == 0) Log(L"SAMPLE slot "+Describe(slot)+L" stats "+Describe(stats)+
        L" buttons="+std::to_wstring(buttons)+L" overlap="+std::to_wstring(overlaps)+
        L" lastAppRight="+std::to_wstring(nearestRight)+L" weatherOverlap="+std::to_wstring(weatherOverlap)+
        L" reservationHeld="+std::to_wstring(held)+L" repeaterWidth="+std::to_wstring(state->repeater.ActualWidth())+
        L" tray "+Describe(tray)+L" trayOverlap="+std::to_wstring(trayOverlap)+L" overflowControls="+std::to_wstring(overflowButtons));
    if (state->validation.Observe(good,GetTickCount64())) {
        Log(L"VALIDATION_FAIL slot "+Describe(slot)+L" stats "+Describe(stats)+L" expectedRight="+std::to_wstring(state->expectedSlotRight)+L" appOverlaps="+std::to_wstring(overlaps)+L" weatherOverlap="+std::to_wstring(weatherOverlap)+L" outside="+std::to_wstring(outside)+L" held="+std::to_wstring(held)+L" trayOverlap="+std::to_wstring(trayOverlap)+L" reserved="+std::to_wstring(ReservedAmount(state->spacer.Margin(),state->originalMargin,state->spacerOnLeft)));
        Log(L"FAILED reservation validation; restoring immediately");
        Restore(state,L"reservation validation failed");
        state->failed=true;WriteStatus(L"Windows did not honor the reservation · spacing restored. Toggle the display off and on to retry.",state->window);
    }
}
static bool Attach(x::FrameworkElement const& frame,HWND window,taskee::BindingTicket ticket) {
    if (!frame || frame.ActualWidth()<=0 || frame.ActualHeight()<=0 || frame.ActualHeight()>100) return false;
    if(TaskbarForFrame(frame)!=window) return false;
    auto grid=FindName(frame,L"RootGrid").try_as<c::Grid>();
    auto repeater=FindName(frame,L"TaskbarFrameRepeater");
    auto trayElement=FindType(frame.XamlRoot().Content(),L"SystemTray.SystemTrayFrame");
    if (!grid || !repeater || !trayElement) { Log(L"Unsupported taskbar root; no changes");return false; }
    auto weather=FindType(frame,L"Taskbar.AugmentedEntryPointButton");
    auto state=std::make_shared<Reservation>();
    state->snapshot=sessionIo->Latest();
    if(!state->snapshot || !state->snapshot->lifetime || !state->snapshot->lifetime->owner || !state->snapshot->lifetime->stop || state->snapshot->ended) return false;
    struct AttachmentGuard {
        std::shared_ptr<Reservation> state;
        bool committed{};
        ~AttachmentGuard() {if(!committed) Detach(state);}
    } guard{state};
    state->window=window;
    state->binding=ticket;
    state->weather=weather; state->frame=frame; state->grid=grid; state->repeater=repeater;
    state->tray=trayElement;
    state->controls=watcher->Ancestors(frame);
    if(state->controls.empty()) return false;
    state->controls.push_back(watcher->HandleOf(grid));
    state->controls.push_back(watcher->HandleOf(repeater));
    state->controls.push_back(watcher->HandleOf(trayElement));
    if(weather) state->controls.push_back(watcher->HandleOf(weather));
    if(auto trayItem=RepeaterItemFor(trayElement,repeater)) {
        state->spacer=trayItem;state->spacerOnLeft=true;
        state->controls.push_back(watcher->HandleOf(trayItem));
    } else state->spacer=repeater;
    state->originalMargin=state->spacer.Margin();
    auto before=weather?Bounds(weather,frame):f::Rect{};
    state->expectedSlotRight=before.Width>0?before.X+before.Width:Bounds(trayElement,frame).X-12;
    Log(L"BEFORE weather "+Describe(before)+L" repeaterWidth="+std::to_wstring(repeater.ActualWidth())+
        L" reserve="+(state->spacerOnLeft?L"tray-item-left":L"repeater-right")+
        L" originalMargin="+std::to_wstring(state->spacerOnLeft?state->originalMargin.Left:state->originalMargin.Right));
    c::Border panel; panel.Name(L"TaskeeTaskbarPanel");panel.Height(44);
    panel.IsHitTestVisible(false);
    x::Automation::AutomationProperties::SetName(panel,L"Taskee stats · double-click to open options");
    panel.DoubleTapped([](auto const&,auto const& args) {
        HANDLE show=OpenEventW(EVENT_MODIFY_STATE,FALSE,L"Local\\Taskee.ShowOptions");
        if(show) {SetEvent(show);CloseHandle(show);}args.Handled(true);
    });
    panel.Opacity(0.0); // Wait for the native layout animation to settle.
    panel.HorizontalAlignment(x::HorizontalAlignment::Left);
    panel.VerticalAlignment(x::VerticalAlignment::Center);
    panel.Margin({state->expectedSlotRight-state->width,0,0,0});
    c::Grid::SetColumnSpan(panel,std::max(1,static_cast<int>(grid.ColumnDefinitions().Size())));
    state->panel=panel;
    // Inset the taskbar layout so app buttons and the native Weather control
    // have less available width. The panel occupies that reserved region.
    state->started=GetTickCount64();
    state->timer=x::DispatcherTimer(); state->timer.Interval(std::chrono::milliseconds(500));
    state->tickToken=state->timer.Tick([state](auto const&,auto const&) {
        auto started=GetTickCount64();
        try { Sample(state); } catch (...) { Log(L"Sample failed; restoring hr="+std::to_wstring(static_cast<unsigned>(winrt::to_hresult())));try {Restore(state,L"render exception");state->failed=true;WriteStatus(L"Taskbar rendering failed · spacing restored",state->window);} catch (...) {Log(L"Restore failed");} }
        auto elapsed=GetTickCount64()-started;
        if(elapsed>=100 && (!state->lastSlowLog || GetTickCount64()-state->lastSlowLog>=5000)) {
            state->lastSlowLog=GetTickCount64();Log(L"UI_SAMPLE_SLOW hwnd="+std::to_wstring(reinterpret_cast<uintptr_t>(state->window))+L" ms="+std::to_wstring(elapsed));
        }
    });
    bool current;
    {
        std::lock_guard lock(bindingMutex);
        auto found=taskbars.find(window);
        current=!sessionStopped && found!=taskbars.end() && found->second.binding.Current(ticket);
        if(current) found->second.reservation=state;
    }
    if(!current) {Detach(state);return false;}
    state->timer.Start();
    guard.committed=true;
    Log(L"CONNECTED native taskbar renderer monitor="+std::to_wstring(MonitorNumber(window))+L" hwnd="+std::to_wstring(reinterpret_cast<uintptr_t>(window)));
    return true;
}
static void QueueTaskbar(x::FrameworkElement const& frame,InstanceHandle frameHandle) {
    if(!frame) return;
    unsigned generation;
    {std::lock_guard lock(bindingMutex);if(sessionStopped || removedFrames.contains(frameHandle)) return;generation=frameGenerations[frameHandle];}
    frame.Dispatcher().RunAsync(u::CoreDispatcherPriority::Low,[frame,frameHandle,generation] {
        HWND window{};
        std::optional<taskee::BindingTicket> ticket;
        try {
            bool observe;
            {std::lock_guard lock(bindingMutex);if(sessionStopped || removedFrames.contains(frameHandle) || frameGenerations[frameHandle]!=generation) return;observe=observedFrames.insert(frameHandle).second;}
            if(observe) {
                // Diagnostics can report a frame before its first layout. Try
                // again when it loads or changes size, including DPI changes.
                auto weak=winrt::make_weak(frame);
                frame.Loaded([weak,frameHandle](auto const&,auto const&) {if(auto current=weak.get()) QueueTaskbar(current,frameHandle);});
                frame.SizeChanged([weak,frameHandle](auto const&,auto const&) {if(auto current=weak.get()) QueueTaskbar(current,frameHandle);});
            }
            window=TaskbarForFrame(frame);
            if(!window) {Log(L"Waiting for taskbar XAML host frame="+std::to_wstring(frameHandle));WriteStatus(L"Waiting for Windows taskbar host");return;}
            std::shared_ptr<Reservation> previous;
            {
                std::lock_guard lock(bindingMutex);
                if(sessionStopped || removedFrames.contains(frameHandle) || frameGenerations[frameHandle]!=generation) return;
                auto& slot=taskbars[window];ticket=slot.binding.Queue(frameHandle,frameHandle);
                if(!ticket) return;
                previous=slot.reservation;
            }
            // Replacements for this window share its dispatcher. Other taskbars
            // keep their own timers, controls, and original margins.
            Detach(previous,L"taskbar controls replaced");
            if(Attach(frame,window,*ticket)) return;
        } catch(...) {Log(L"Attach failed="+std::to_wstring(static_cast<unsigned>(winrt::to_hresult())));}
        if(ticket) {std::lock_guard lock(bindingMutex);taskbars[window].binding.Failed(*ticket);}
    });
}
static void QueueTaskbarRemoval(InstanceHandle handle) {
    std::vector<std::shared_ptr<Reservation>> removed;
    {
        std::lock_guard lock(bindingMutex);
        observedFrames.erase(handle);
        if(auto found=frameGenerations.find(handle);found!=frameGenerations.end()) {++found->second;removedFrames.insert(handle);}
        for(auto& [window,slot]:taskbars) {
            auto previous=slot.reservation;
            bool used=previous && slot.binding.Current(previous->binding) &&
                std::find(previous->controls.begin(),previous->controls.end(),handle)!=previous->controls.end();
            if(slot.binding.Removed(used?previous->binding.frame:handle) && previous) removed.push_back(previous);
        }
    }
    for(auto const& previous:removed) {
        if(!previous || previous->stopped || !previous->frame) continue;
        auto frame=previous->frame;
        frame.Dispatcher().RunAsync(u::CoreDispatcherPriority::Low,[previous,frame] {
            try {
                Detach(previous,L"taskbar visual removed");
                // A newly bound tree may already have replaced this reservation.
                {std::lock_guard lock(bindingMutex);
                    auto found=taskbars.find(previous->window);
                    if(found!=taskbars.end() && found->second.reservation==previous) {found->second.reservation.reset();WriteStatus(L"Waiting for Windows taskbar controls to return",previous->window);}
                }
                // Add and Remove notifications can arrive in either order. Inspect
                // the settled tree too, so an earlier Add is not lost to de-duplication.
                if(frame.XamlRoot()) {
                    auto replacement=FindType(frame.XamlRoot().Content(),L"Taskbar.TaskbarFrame");
                    if(replacement) QueueTaskbar(replacement,watcher->HandleOf(replacement));
                }
            } catch(...) {Log(L"Waiting for a replacement taskbar tree after removal");}
        });
    }
}

class Tap : public winrt::implements<Tap, IObjectWithSite, winrt::non_agile> {
    winrt::com_ptr<IUnknown> site;
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* value) noexcept override {
        try {
            site.copy_from(value);
            if(site && !sessionIo) sessionIo=taskee::SessionIo::Open(FilePath(L""));
            Log(L"SetSite");
            WriteStatus(L"Waiting for Windows taskbar controls");
            if (site && !watcher) { watcher = winrt::make_self<Watcher>(site); watcher->Start(); }
            return S_OK;
        } catch (...) { return winrt::to_hresult(); }
    }
    HRESULT STDMETHODCALLTYPE GetSite(REFIID iid, void** result) noexcept override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (!site) return E_FAIL;
        return site.as(iid, result);
    }
};
class Factory : public winrt::implements<Factory, IClassFactory> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** result) noexcept override {
        if (outer) return CLASS_E_NOAGGREGATION;
        try { return winrt::make<Tap>().as(iid, result); } catch (...) { return winrt::to_hresult(); }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};
extern "C" __declspec(dllexport) HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID iid, void** result) {
    if (!IsEqualCLSID(clsid, TapId)) return CLASS_E_CLASSNOTAVAILABLE;
    try { return winrt::make<Factory>().as(iid, result); } catch (...) { return winrt::to_hresult(); }
}
extern "C" __declspec(dllexport) HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { module = instance; DisableThreadLibraryCalls(instance); }
    return TRUE;
}
