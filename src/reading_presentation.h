#pragma once
#include "history_tooltip.h"

namespace taskee {
inline void PresentReading(hc::TextBlock const& text,std::shared_ptr<HistoryTooltip>& tip,
    hj::JsonObject const& item,bool tooltips,bool stale,std::function<void(std::wstring const&)> diagnostic={}) {
    auto label=item.GetNamedString(L"label",L"");
    text.Text(std::wstring(label)+(label.empty()?L"":L"  ")+std::wstring(stale?winrt::hstring(L"—"):item.GetNamedString(L"value",L"—")));
    if(stale) {
        if(tip) tip->Close();tip.reset();
        hc::ToolTipService::SetToolTip(text,tooltips?winrt::box_value(L"Waiting for fresh readings"):nullptr);
    } else if(tooltips) {
        if(!tip) tip=HistoryTooltip::Create(text,std::move(diagnostic));
        tip->Update(item);
    } else {if(tip) tip->Close();tip.reset();hc::ToolTipService::SetToolTip(text,nullptr);}
}
}
