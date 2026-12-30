#pragma once
#if defined(BSI_NAME_FIXTURE)
void TestLookupBudget() {
    g_currentSuite = "Shared reflection deadline, resume and retry with synthetic names";
    using menu_fixture::Block;
    using namespace reflect;
    // All actors, fields and FNames are ordinary x86 buffers in this test
    // executable. No game process, RVAs, virtual calls or process hooks.
    std::array<Block,10> entries{};
    std::array<const uint8_t*,1100> table{};
    auto label = [&](int slot,int index,const char* name) {
        entries[slot].Put(patterns::kFNameEntryIndexFlagsOffset,index*2);
        auto* text = reinterpret_cast<char*>(entries[slot].bytes+patterns::kFNameEntryTextOffset);
        strcpy_s(text,128,name);
        table[index] = entries[slot].bytes;
    };
    label(0,1,"Class");
    label(1,2,"XPlayerController");
    label(2,3,"IntProperty");
    label(3,4,"Health");
    label(4,5,"Unrelated");
    label(5,6,"Actor");
    label(6,1023,"IsMoveInputIgnored");
    label(7,1040,"IsLookInputIgnored");
    patterns::SetTestNames(table.data(),1024);
    int32_t move = -1, look = -1, cursor = 0;
    CHECK(!patterns::FindInputNames(move,look,cursor,0) && cursor == 0);
    CHECK(patterns::FindInputNames(move,look,cursor,UINT64_MAX) && move==1023 && look==-1 && cursor==1024);
    patterns::SetTestNames(table.data(),int32_t(table.size()));
    CHECK(patterns::FindInputNames(move,look,cursor,UINT64_MAX) && look==1040);

    Block actor, cls, meta, base, property, local1, local2, inherited;
    auto init = [](Block& obj,const Block& type,int name) {
        obj.Put(patterns::kUObjectNameIndexOffset,name);
        obj.Put(patterns::kUObjectClassOffset,&type);
    };
    init(meta,meta,1);
    init(cls,meta,2);
    init(actor,cls,5);
    init(base,meta,6);
    init(property,meta,3);
    init(local1,property,5);
    init(local2,property,5);
    init(inherited,property,4);
    cls.Put(0x88,&local1);
    cls.Put(0x54,&base);
    local1.Put(0x28,&local2);
    base.Put(0x88,&inherited);
    inherited.Put(0x48,0xAC);
    CHECK(EnsureDerived(&actor));
    PropertyScan scanner;
    uint32_t offset = 0;
    auto walk = [&](uint64_t now,LookupBudget& budget) {
        return scanner.Advance(&actor,&cls,now,budget,{{{"Health"},"IntProperty",&offset}});
    };
    LookupBudget expired{0,64};
    CHECK(!walk(1000,expired) && expired.remaining==64);
    unsigned steps=0;
    for (; steps<128 && !offset; ++steps) {
        LookupBudget single{UINT64_MAX,1};
        walk(1100+steps,single);
        CHECK(!single.remaining);
    }
    CHECK(steps>24 && steps<128 && offset==0xAC);
    offset=0;
    CHECK(walk(1400,expired) == 1 && offset==0xAC);
    scanner = {};
    cls.Put(0x88,0);
    for (unsigned retry=0;retry<6;++retry) {
        LookupBudget budget{UINT64_MAX,64};
        CHECK(!walk(2000+20000*retry,budget) && budget.remaining==40);
        CHECK(!walk(2001+20000*retry,budget) && budget.remaining>=16);
    }
    cls.Put(0x88,&local1);
    for (unsigned i=0;i<6 && !offset;++i) {
        LookupBudget budget{UINT64_MAX,64};
        walk(150000+i,budget);
    }
    CHECK(offset==0xAC);
    patterns::SetTestNames(nullptr,0);
}
#endif
