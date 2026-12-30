#pragma once

// Synthetic metadata resolver. The production walker still follows actual
// x86 field offsets, bit masks, guarded pointer reads and array bounds.
namespace menu_fixture {
struct Block {
    uint8_t bytes[256]{};
    template<typename T> void Put(unsigned at, T value) {
        std::memcpy(bytes+at,&value,sizeof(value));
    }
    void Array(unsigned at, const void* address, int count, int capacity) {
        Put(at,address);
        Put(at+4,count);
        Put(at+8,capacity);
    }
};
struct Field {
    const char* name;
    const char* type;
    uint32_t offset;
    uint32_t bit = 0;
    const void* property = nullptr;
};
struct Type {
    const char* name;
    std::vector<Field> fields;
};
struct Metadata {
    static bool Ready(const void*) { return true; }
    static bool Named(const void* obj, const char* name) {
        return obj && !std::strcmp(static_cast<const Type*>(obj)->name,name);
    }
    static bool Is(const void* obj,const char* name) {
        if (!obj) return false;
        if (!std::strcmp(name,"ScriptStruct") || !std::strcmp(name,"StructProperty")) return true;
        Type* type = nullptr;
        return patterns::ReadField(obj,0x20,type) && Named(type,name);
    }
    struct Scan {
        unsigned Advance(const void*,const void* type,uint64_t,reflect::LookupBudget&,
                         std::initializer_list<reflect::PropertyRequest> fields,bool nested=false) {
            if (!type) return 0;
            unsigned mask=0, bit=1;
            for (const auto& q : fields) {
                for (const auto& f : static_cast<const Type*>(type)->fields) {
                    if (std::strcmp(f.name,*q.names.begin()) || std::strcmp(f.type,q.type) ||
                        (!f.offset && (!q.allowZero || !nested))) continue;
                    *q.offset = f.offset;
                    if (q.bit) *q.bit = f.bit;
                    if (q.metadata) *q.metadata = f.property;
                    mask |= bit;
                }
                bit <<= 1;
            }
            return mask;
        }
    };
};
}

void TestMenuMetadata() {
    using namespace menu_fixture;
    using namespace bsi_ds::hooks::exploration;
    static_assert(sizeof(void*) == 4);
    g_currentSuite = "Guarded menu stack, focused list and actual option values";
    BasicMenuReader<Metadata> reader;
    Block pc,manager,options,tab,row,stackProperty,stackArray,element,inner,rows;
    Type entry{"XMovieStackElement",{}};
    Type stack{"XMovieStack",{{"MovieStack","ArrayProperty",0,0,&stackArray}}};
    Type controller{"XPlayerController",{{"UserInterfaceScreenManagerInstance","ObjectProperty",48}}};
    Type pageManager{"XScreenManager",{{"ActiveMovies","StructProperty",52,0,&stackProperty},
                                       {"PlayerOwner","ObjectProperty",48}}};
    Type movie{"XOptionsMenu",{{"bIsLoadedAndReady","BoolProperty",48,1},
        {"bBlockInputProcessing","BoolProperty",48,2},{"bIsTransitioningBetweenViews","BoolProperty",48,4},
        {"bIsOnMovieStack","BoolProperty",48,8},{"OptionTabs","ArrayProperty",52},
        {"ActiveOptionTab","IntProperty",64}}};
    Type tabType{"Tab",{{"LastHighlightedOptionsData","IntProperty",48},
        {"ParentOptionsMenu","ObjectProperty",52},{"CurrentGameOption","ByteProperty",56},
        {"OptionsData","ArrayProperty",60,0,&rows}}};
    Type option{"XOptionData",{{"OptionID","IntProperty",0},{"SelectedOption","IntProperty",4},
        {"GameOption","ByteProperty",8},{"OptionListIndexNumber","IntProperty",12},
        {"bOptionDisabled","BoolProperty",16,1},{"bIsHidden","BoolProperty",16,2},
        {"bIsHeader","BoolProperty",16,4}}};
    pc.Put(0x20,&controller); pc.Put(48,&manager);
    manager.Put(0x20,&pageManager); manager.Put(48,&pc);
    stackProperty.Put(0x58,&stack); stackProperty.Put(0x30,16);
    stackArray.Put(0x58,&element); element.Put(0x58,&entry); element.Put(0x30,4);
    Block* top = &options;
    Block* currentTab = &tab;
    manager.Array(52,&top,1,1);
    options.Put(0x20,&movie); options.Put(48,9);
    options.Array(52,&currentTab,1,1);
    tab.Put(0x20,&tabType); tab.Put(52,&options); tab.Put(56,7);
    rows.Put(0x58,&inner); inner.Put(0x58,&option); inner.Put(0x30,32);
    tab.Array(60,&row,1,1);
    row.Put(0,17); row.Put(4,2); row.Put(8,7); row.Put(12,3);
    const auto first = reader.Read(&pc,1000);
    CHECK(first.Selected() && first.option==17 && first.row==3 && first.value==2);
    row.Put(4,3);
    CHECK(reader.Read(&pc,1010).value==3);
    for (int flags : {1,2,4}) {
        row.Put(16,flags);
        CHECK(!reader.Read(&pc,1020).Selected());
        CHECK(!std::strcmp(reader.Reason(),"disabled"));
    }
    row.Put(16,0);
    for (int flags : {0,1,8,11,13}) {
        options.Put(48,flags);
        CHECK(!reader.Read(&pc,1030).page);
        CHECK(!std::strcmp(reader.Reason(),"not-ready"));
    }
    options.Put(48,9);
    tab.Put(48,-1);
    CHECK(!reader.Read(&pc,1040).Selected());
    tab.Put(48,0); tab.Put(56,8);
    CHECK(!reader.Read(&pc,1050).Selected());
    tab.Put(56,7); tab.Array(60,&row,2,1);
    CHECK(!reader.Read(&pc,1060).Selected());
    tab.Array(60,nullptr,1,1);
    CHECK(!reader.Read(&pc,1070).Selected());
    manager.Put(48,&options);
    CHECK(!reader.Read(&pc,1080).page);
    manager.Put(48,&pc);
    // A single ready, bound list is observable. Two possible owners are ambiguous.
    Block listPage,list,second,handlerField,widgetArray,widgetInner,bound;
    Type main = movie;
    main.fields.resize(4);
    main.fields.push_back({"ClikWidgetBindingHandler","StructProperty",52,0,&handlerField});
    Type handler{"XClikWidgetBindingHandler",{{"BoundClikWidgets","ArrayProperty",0,0,&widgetArray}}};
    Type widget{"XBoundClikWidget",{{"XClikWidget","ObjectProperty",8}}};
    Type listType{"XClikDataProviderList",{{"CurrentSelectedIndex","IntProperty",0xcc},
        {"bIsWidgetLoadedAndReady","BoolProperty",48,1},{"bIsClosed","BoolProperty",48,2},
        {"bSuppressingNotificationToListeners","BoolProperty",48,4}}};
    handlerField.Put(0x58,&handler); handlerField.Put(0x30,24);
    widgetArray.Put(0x58,&widgetInner); widgetInner.Put(0x58,&widget); widgetInner.Put(0x30,12);
    listPage.Put(0x20,&main); listPage.Put(48,9); top = &listPage;
    list.Put(0x20,&listType); list.Put(48,1); list.Put(0xcc,4);
    second.Put(0x20,&listType);
    bound.Put(8,&list); bound.Put(20,&second);
    listPage.Array(52,&bound,1,2);
    auto visible = reader.Read(&pc,1100);
    CHECK(visible.Selected() && visible.row==4);
    listPage.Array(52,&bound,2,2);
    CHECK(!reader.Read(&pc,1110).Selected());
    CHECK(!std::strcmp(reader.Reason(),"ambiguous"));
    listPage.Array(52,&bound,1,2);
    list.Put(48,5);
    CHECK(!reader.Read(&pc,1120).Selected());
    manager.Array(52,&top,2,1);
    CHECK(!reader.Read(&pc,1130).page);
    CHECK(!std::strcmp(reader.Reason(),"stack"));
}
