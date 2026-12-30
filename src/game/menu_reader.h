#pragma once

#include "game/exploration.h"
#include "game/struct_layout.h"
#include "game/interaction_points.h"
#include "game/ue3_reflect.h"
#include "game/patterns.h"

#include <array>
#include <cstring>

namespace bsi_ds::hooks::exploration {

// Build 26635214 only. All reads, including array payloads, go through the
// guarded reader. Cached objects here are UClass / UStruct metadata only.
// The worker sees a MenuView by value and never walks a Flash object.
struct LiveMenuMetadata {
    using Scan = reflect::PropertyScan;
    static bool Ready(const void* pc) { return reflect::EnsureDerived(pc); }
    static bool Named(const void* obj, const char* expected) {
        char actual[96]{};
        return reflect::ObjectName(obj,actual,sizeof(actual)) && !std::strcmp(actual,expected);
    }
    static bool Is(const void* obj, const char* type) {
        char name[96]{};
        return reflect::ClassNameOf(obj,name,sizeof(name)) && !std::strcmp(name,type);
    }
};

template<class Metadata>
class BasicMenuReader {
    using Scan = typename Metadata::Scan;
    using Ptr = const void*;
    struct Array {
        Ptr data = nullptr;
        int32_t size = 0, capacity = 0;
        bool Valid(int limit) const {
            return data && size > 0 && size <= limit && size <= capacity && capacity <= 4096;
        }
        bool Pointer(int i, Ptr& out) const {
            return i >= 0 && i < size && patterns::ReadField(data, size_t(i)*sizeof(Ptr), out) && out;
        }
    };
    static Ptr Class(Ptr obj) {
        Ptr cls = nullptr;
        return patterns::ReadField(obj, patterns::kUObjectClassOffset, cls) ? cls : nullptr;
    }
    using Layout = StructLayout<Metadata>;
    struct Bit {
        uint32_t off = 0, mask = 0;
        bool Read(Ptr obj, bool expected) const {
            uint32_t flags = 0;
            return mask && patterns::ReadField(obj,off,flags) && bool(flags & mask) == expected;
        }
    };
    struct Movie {
        Ptr cls = nullptr;
        Scan scan;
        Bit loaded, blocked, changing, stacked;
        uint32_t handler = 0, modalRow = 0, tabs = 0, active = 0;
        Ptr binding = nullptr;
        unsigned found = 0;
    };
    std::array<Movie,6> movies_{};
    unsigned cursor_ = 0;
    // Cache widget *classes*, never widget objects. Keep the hot list walk
    // bounded to one guarded class pointer read per bound widget.
    struct WidgetType { Ptr cls = nullptr; bool list = false; };
    std::array<WidgetType,64> widgetTypes_{};
    Scan pcScan_, screenScan_, stackScan_, handlerScan_, widgetScan_, listScan_;
    Scan tabScan_, dataScan_;
    Layout stack_, stackEntry_, handler_, widget_, option_;
    uint32_t manager_ = 0, owner_ = 0, activeMovies_ = 0;
    uint64_t next_ = 0;

    Movie& For(Ptr cls) {
        for (auto& m : movies_) if (m.cls == cls) return m;
        auto& m = movies_[cursor_++ % movies_.size()];
        m = {};
        m.cls = cls;
        return m;
    }

    // XScreenManager.ActiveMovies -> XMovieStack.MovieStack[].
    Ptr Top(Ptr pc, uint64_t now, reflect::LookupBudget& budget, int& depth) {
        if (!pc || !Metadata::Ready(pc)) return nullptr;
        if (!pcScan_.Advance(pc,Class(pc),now,budget,{
            {{"UserInterfaceScreenManagerInstance"},"ObjectProperty",&manager_}})) return nullptr;
        Ptr manager = nullptr, owner = nullptr, property = nullptr;
        if (!patterns::ReadField(pc,manager_,manager) || !manager ||
            screenScan_.Advance(manager,Class(manager),now,budget,{
                {{"PlayerOwner"},"ObjectProperty",&owner_},
                {{"ActiveMovies"},"StructProperty",&activeMovies_,nullptr,&property}}) != 3 ||
            !patterns::ReadField(manager,owner_,owner) || owner != pc ||
            !stack_.Resolve(property,"XMovieStack",false)) return nullptr;
        uint32_t offset = 0;
        if (!stackScan_.Advance(stack_.type,stack_.type,now,budget,{
            {{"MovieStack"},"ArrayProperty",&offset,nullptr,&property,true}},true) ||
            !stack_.Fits(offset,sizeof(Array)) ||
            !stackEntry_.Resolve(property,"XMovieStackElement",true) ||
            stackEntry_.stride != sizeof(Ptr)) return nullptr;
        Array stack;
        Ptr top = nullptr;
        if (!patterns::ReadField(manager,activeMovies_+offset,stack) || !stack.Valid(32) ||
            !stack.Pointer(stack.size-1,top)) return nullptr;
        depth = stack.size;
        return top;
    }

    void Options(MenuView& out, Ptr movie, Movie& m, uint64_t now, reflect::LookupBudget& budget) {
        Array tabs, data;
        Ptr tab = nullptr, parent = nullptr, field = nullptr;
        if ((m.found & 0xc0) != 0xc0 ||
            !patterns::ReadField(movie,m.active,out.tab) ||
            !patterns::ReadField(movie,m.tabs,tabs) || !tabs.Valid(64) ||
            !tabs.Pointer(out.tab,tab)) return;
        uint32_t selected = 0, options = 0, parentOff = 0, current = 0;
        const auto found = tabScan_.Advance(tab,Class(tab),now,budget,{
            {{"LastHighlightedOptionsData"},"IntProperty",&selected},
            {{"OptionsData"},"ArrayProperty",&options,nullptr,&field},
            {{"ParentOptionsMenu"},"ObjectProperty",&parentOff},
            {{"CurrentGameOption"},"ByteProperty",&current}});
        if (!(found&4) || !patterns::ReadField(tab,parentOff,parent) || parent != movie) return;
        out.tabIdentity = reinterpret_cast<uintptr_t>(tab);
        if (found != 15 || !option_.Resolve(field,"XOptionData",true) ||
            !patterns::ReadField(tab,options,data) || !data.Valid(512)) return;
        int index = -1;
        uint8_t active = 0;
        if (!patterns::ReadField(tab,selected,index) || index < 0 || index >= data.size ||
            !patterns::ReadField(tab,current,active)) return;
        uint32_t id = 0, value = 0, game = 0, listIndex = 0;
        Bit disabled, hidden, header;
        if (dataScan_.Advance(option_.type,option_.type,now,budget,{
            {{"OptionID"},"IntProperty",&id,nullptr,nullptr,true},
            {{"SelectedOption"},"IntProperty",&value,nullptr,nullptr,true},
            {{"GameOption"},"ByteProperty",&game,nullptr,nullptr,true},
            {{"OptionListIndexNumber"},"IntProperty",&listIndex,nullptr,nullptr,true},
            {{"bOptionDisabled"},"BoolProperty",&disabled.off,&disabled.mask,nullptr,true},
            {{"bIsHidden"},"BoolProperty",&hidden.off,&hidden.mask,nullptr,true},
            {{"bIsHeader"},"BoolProperty",&header.off,&header.mask,nullptr,true}},true) != 127 ||
            !option_.Fits(id) || !option_.Fits(value) || !option_.Fits(game,1) || !option_.Fits(listIndex) ||
            !option_.Fits(disabled.off) || !option_.Fits(hidden.off) || !option_.Fits(header.off)) return;
        // Copy only the prefix containing the inspected primitive fields.
        const size_t bytes = 4u + std::max({id,value,game,listIndex,disabled.off,hidden.off,header.off});
        uint8_t row[256]{};
        if (bytes > sizeof(row) || bytes > option_.stride ||
            !patterns::ReadFieldBytes(data.data,size_t(index)*option_.stride,row,bytes)) return;
        auto word = [&](uint32_t off) { int v; std::memcpy(&v,row+off,sizeof(v)); return v; };
        if (row[game] != active || word(id) < 0 || word(listIndex) < 0) return;
        out.list = reinterpret_cast<uintptr_t>(tab);
        out.row = word(listIndex);
        out.option = word(id);
        out.value = word(value);
        out.enabled = !(word(disabled.off) & disabled.mask) && !(word(hidden.off) & hidden.mask) &&
                      !(word(header.off) & header.mask);
    }

    void List(MenuView& out, Ptr movie, Movie& m, uint64_t now, reflect::LookupBudget& budget) {
        uint32_t offset = 0, pointer = 0;
        Ptr field = nullptr;
        if (!(m.found & 16) || !handler_.Resolve(m.binding,"XClikWidgetBindingHandler",false) ||
            !handlerScan_.Advance(handler_.type,handler_.type,now,budget,{
                {{"BoundClikWidgets"},"ArrayProperty",&offset,nullptr,&field,true}},true) ||
            !handler_.Fits(offset,sizeof(Array)) ||
            !widget_.Resolve(field,"XBoundClikWidget",true) ||
            !widgetScan_.Advance(widget_.type,widget_.type,now,budget,{
                {{"XClikWidget"},"ObjectProperty",&pointer,nullptr,nullptr,true}},true) ||
            !widget_.Fits(pointer) || widget_.stride > 32) return;
        Array bindings;
        uint8_t bytes[64*32]{};
        if (!patterns::ReadField(movie,m.handler+offset,bindings) || !bindings.Valid(64) ||
            !patterns::ReadFieldBytes(bindings.data,0,bytes,bindings.size*widget_.stride)) return;
        Ptr selected = nullptr;
        for (int i = 0; i < bindings.size; ++i) {
            if (!budget.Available()) return;
            Ptr item = nullptr;
            std::memcpy(&item,bytes+i*widget_.stride+pointer,sizeof(item));
            if (!item) continue;
            const auto cls = Class(item);
            if (!cls) return;
            auto& cache = widgetTypes_[(reinterpret_cast<uintptr_t>(cls)>>5) % widgetTypes_.size()];
            if (cache.cls != cls) cache = {cls, Metadata::Is(item,"XClikDataProviderList")};
            if (!cache.list) continue;
            if (selected && selected != item) { status = Status::Ambiguous; return; }
            selected = item;
        }
        Bit ready, closed, suppress;
        uint32_t index = 0;
        if (!selected || listScan_.Advance(selected,Class(selected),now,budget,{
                {{"CurrentSelectedIndex"},"IntProperty",&index},
                {{"bIsWidgetLoadedAndReady"},"BoolProperty",&ready.off,&ready.mask},
                {{"bIsClosed"},"BoolProperty",&closed.off,&closed.mask},
                {{"bSuppressingNotificationToListeners"},"BoolProperty",&suppress.off,&suppress.mask}}) != 15 ||
            index != points::kListIndex || !ready.Read(selected,true) || !closed.Read(selected,false) ||
            !suppress.Read(selected,false) || !patterns::ReadField(selected,index,out.row)) return;
        out.list = reinterpret_cast<uintptr_t>(selected);
        out.enabled = out.row >= 0 && out.row < 4096;
    }

public:
    bool Due(uint64_t now) const { return now >= next_; }
    enum class Status { Stack, Transition, Options, Modal, List, Ambiguous, Disabled, Ready };
    Status status = Status::Stack;
    const char* Reason() const {
        switch (status) {
            case Status::Stack: return "stack";
            case Status::Transition: return "not-ready";
            case Status::Options: return "option-data";
            case Status::Modal: return "modal";
            case Status::List: return "list";
            case Status::Ambiguous: return "ambiguous";
            case Status::Disabled: return "disabled";
            default: return "ready";
        }
    }
    MenuView Read(Ptr pc, uint64_t now) {
        status = Status::Stack;
        next_ = now + 8;
        reflect::LookupBudget budget;
        MenuView out;
        auto top = Top(pc,now,budget,out.depth);
        auto cls = Class(top);
        if (!cls) return {};
        status = Status::Transition;
        auto& m = For(cls);
        m.found = m.scan.Advance(top,cls,now,budget,{
            {{"bIsLoadedAndReady"},"BoolProperty",&m.loaded.off,&m.loaded.mask},
            {{"bBlockInputProcessing"},"BoolProperty",&m.blocked.off,&m.blocked.mask},
            {{"bIsTransitioningBetweenViews"},"BoolProperty",&m.changing.off,&m.changing.mask},
            {{"bIsOnMovieStack"},"BoolProperty",&m.stacked.off,&m.stacked.mask},
            {{"ClikWidgetBindingHandler"},"StructProperty",&m.handler,nullptr,&m.binding},
            {{"CurrentSelectedIndex"},"IntProperty",&m.modalRow},
            {{"OptionTabs"},"ArrayProperty",&m.tabs},
            {{"ActiveOptionTab"},"IntProperty",&m.active}});
        if ((m.found & 15) != 15 || !m.loaded.Read(top,true) || !m.blocked.Read(top,false) ||
            !m.changing.Read(top,false) || !m.stacked.Read(top,true)) return {};
        out.page = reinterpret_cast<uintptr_t>(top);
        if (m.found & 0xc0) {
            status = Status::Options;
            Options(out,top,m,now,budget);
            if (out.list && !out.enabled) status = Status::Disabled;
        }
        else if (m.found & 32) {
            status = Status::Modal;
            out.list = out.page;
            out.enabled = patterns::ReadField(top,m.modalRow,out.row) && out.row >= 0 && out.row < 4096;
        } else {
            status = Status::List;
            List(out,top,m,now,budget);
        }
        if (out.Selected()) status = Status::Ready;
        return out;
    }
};

using MenuReader = BasicMenuReader<LiveMenuMetadata>;

} // namespace bsi_ds::hooks::exploration
