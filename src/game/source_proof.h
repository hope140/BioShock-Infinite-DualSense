#pragma once

#include "game/struct_layout.h"
#include "game/ue3_reflect.h"
#include "game/encounters.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string_view>

namespace bsi_ds::hooks::proof {

enum class Family { Unknown, Main, DLC2, DLCC };
inline Family Classify(std::string_view cls) {
    if (cls == "XPlayerController") return Family::Main;
    if (cls == "XDLC2PlayerController") return Family::DLC2;
    if (cls == "XDLCCPlayerController") return Family::DLCC;
    return Family::Unknown;
}
inline const char* Name(Family family) {
    constexpr const char* labels[]{"unknown","main","dlc2","dlcc"};
    return labels[unsigned(family)];
}
enum class Topic { Session, Menu, Wave, Sample, Support, Wind, Rain, Count };
inline const char* Name(Topic topic) {
    constexpr const char* labels[]{"session","menu","wave","sample","support","wind","rain"};
    static_assert(std::size(labels) == unsigned(Topic::Count));
    return labels[unsigned(topic)];
}
using Values = std::array<int,6>;
struct Record {
    uint64_t ms = 0;
    uint32_t world = 0;
    Family family{};
    Topic topic{};
    const char* state = ""; // literal labels only, never UE strings
    const char* owner = "";
    const char* reason = "";
    Values data{};
};

// One game-thread writer, one worker reader. A saturated trace never takes
// a slot from the scene mailbox and never blocks the game thread.
class Journal {
    std::array<Record,128> queue_{};
    std::atomic<unsigned> head_{0}, tail_{0}, lost_{0};
    std::array<Record,unsigned(Topic::Count)> previous_{};
    Family family_{};
    uint64_t lastBudget_ = 0;
    std::atomic<unsigned> budgetMisses_{0};
    uint32_t world_ = 0;
public:
    unsigned BudgetMisses() { return budgetMisses_.exchange(0); }
    void BudgetMiss(uint64_t now) {
        budgetMisses_.fetch_add(1,std::memory_order_relaxed);
        if (lastBudget_ && now>=lastBudget_ && now-lastBudget_<2000) return;
        lastBudget_=now;
        Note(now,Topic::Wave,"missing","unknown","budget",{},true);
    }
    void Begin(Family family, uint32_t world) {
        if (family != family_ || world != world_) { previous_ = {}; lastBudget_ = 0; }
        family_ = family;
        world_ = world;
    }
    void Note(uint64_t now, Topic topic, const char* state, const char* owner,
              const char* reason, Values values = {}, bool edge = false) {
        auto& prev = previous_[unsigned(topic)];
        const bool same = prev.ms && !std::strcmp(prev.state,state) &&
            !std::strcmp(prev.owner,owner) && !std::strcmp(prev.reason,reason);
        if (!edge && same && now >= prev.ms &&
            now-prev.ms < (prev.data == values ? 2000u : topic == Topic::Wave ? 64u : 200u)) return;
        const auto w = head_.load(std::memory_order_relaxed);
        if (w-tail_.load(std::memory_order_acquire) >= queue_.size()) {
            lost_.fetch_add(1,std::memory_order_relaxed);
            return;
        }
        prev = {now,world_,family_,topic,state,owner,reason,values};
        queue_[w % queue_.size()] = prev;
        head_.store(w+1,std::memory_order_release);
    }
    template<class Sink>
    unsigned Drain(Sink sink) {
        const auto end = head_.load(std::memory_order_acquire);
        auto r = tail_.load(std::memory_order_relaxed);
        for (; r!=end; ++r) sink(queue_[r%queue_.size()]);
        tail_.store(r,std::memory_order_release);
        return lost_.exchange(0);
    }
};

struct Live {
    using Scan = reflect::PropertyScan;
    static bool Is(const void* obj, const char* expected) {
        char name[96]{};
        return reflect::ClassNameOf(obj,name,sizeof(name)) && !std::strcmp(name,expected);
    }
    static bool Named(const void* obj, const char* expected) {
        char name[96]{};
        return reflect::ObjectName(obj,name,sizeof(name)) && !std::strcmp(name,expected);
    }
};

// Shared bounded sampler. The optional journal never feeds the decision path.
// Cache metadata by class, keep weak identities only for local edge detection.
template<class Metadata = Live>
class Reader {
    using Scan = typename Metadata::Scan;
    using Ptr = const void*;
    using Layout = StructLayout<Metadata>;
    struct Vector {
        float x,y,z;
        bool Valid() const {
            return std::isfinite(x) && std::isfinite(y) && std::isfinite(z) &&
                std::max({std::abs(x),std::abs(y),std::abs(z)}) <= 1000000.f;
        }
        int Speed() const { return int(std::sqrt(x*x+y*y+z*z)); }
    };
    struct Bit {
        uint32_t offset = 0, mask = 0;
        int Get(Ptr obj) const {
            uint32_t v = 0;
            return offset && mask && patterns::ReadField(obj,offset,v) ? int(bool(v & mask)) : -1;
        }
    };
    static Ptr Class(Ptr obj) {
        Ptr cls = nullptr;
        return patterns::ReadField(obj, patterns::kUObjectClassOffset,cls) ? cls : nullptr;
    }
    static int Milli(float v) { return int(std::round(std::clamp(v,-100000.f,100000.f)*1000.f)); }
    struct Sink {
        Journal* log;
        void Note(uint64_t now, Topic topic, const char* state, const char* owner,
                  const char* reason, Values data = {}, bool edge = false) const {
            if (log) log->Note(now,topic,state,owner,reason,data,edge);
        }
    };
    Scan pawn_, volume_, manager_, wave_, sample_;
    struct FloorClass { Ptr type = nullptr; Scan scan{}; };
    std::array<FloorClass,6> floors_{};
    unsigned replacement_ = 0;
    Scan& FloorScan(Ptr type) {
        for (auto& entry : floors_) if (entry.type == type) return entry.scan;
        auto& entry = floors_[replacement_++ % floors_.size()];
        entry.type = type;
        entry.scan = {};
        return entry.scan;
    }
    Layout location_;
    Vector lastPosition_{};
    uint64_t positionAt_ = 0, motionAt_ = 0;
    int movingSamples_ = 0;
    WaveObservation observation_{};
    uint64_t segmentAt_ = 0;
    int segmentMs_ = 0;
    SupportObservation support_{};
    WeatherObservation weather_{};
    uint32_t waveSerial_ = 0;
    uint64_t waveOnset_ = 0;
    bool eligible_ = false, sustained_ = false;
    Layout direction_, velocity_, relative_, samples_;
    Ptr lastWave_ = nullptr, lastBase_ = nullptr, lastVolume_ = nullptr;
    int lastIndex_ = -1, lastElapsed_ = -1;
    bool continuous_ = false;
    unsigned serial_ = 0;
    uint64_t nextMotion_ = 0, nextWave_ = 0;
    static bool VectorAt(Ptr obj, uint32_t off, Ptr field, Layout& layout, Vector& value) {
        return off && layout.Resolve(field,"Vector",false) && layout.stride == sizeof(Vector) &&
            patterns::ReadField(obj,off,value) && value.Valid();
    }
    void Sample(Ptr wave, Ptr prop, uint32_t array, int index, uint64_t now,
                reflect::LookupBudget& budget, Sink out, bool edge, bool usable, bool textured) {
        struct List { Ptr data; int count, capacity; } list{};
        if (!array || !samples_.Resolve(prop,"WaveformSample",true)) {
            out.Note(now,Topic::Sample,"missing","wave","layout");
            return;
        }
        if (!patterns::ReadField(wave,array,list) || !list.data || index < 0 || index >= list.count ||
            list.count > list.capacity || list.capacity > 4096 || samples_.stride > 64) {
            out.Note(now,Topic::Sample,"missing","wave","bounds");
            return;
        }
        uint32_t duration{}, left{}, right{}, lf{}, rf{};
        uint8_t bytes[64]{};
        if (sample_.Advance(samples_.type,samples_.type,now,budget,{
            {{"Duration"},"FloatProperty",&duration,nullptr,nullptr,true},
            {{"LeftAmplitude"},"ByteProperty",&left,nullptr,nullptr,true},
            {{"RightAmplitude"},"ByteProperty",&right,nullptr,nullptr,true},
            {{"LeftFunction"},"ByteProperty",&lf,nullptr,nullptr,true},
            {{"RightFunction"},"ByteProperty",&rf,nullptr,nullptr,true}},true) != 31 ||
            !samples_.Fits(duration) || !samples_.Fits(left,1) || !samples_.Fits(right,1) ||
            !samples_.Fits(lf,1) || !samples_.Fits(rf,1) ||
            !patterns::ReadFieldBytes(list.data,size_t(index)*samples_.stride,bytes,samples_.stride)) {
            out.Note(now,Topic::Sample,"missing","wave","fields");
            return;
        }
        float length = 0;
        std::memcpy(&length,bytes+duration,4);
        if (!std::isfinite(length) || length < 0 || length > 3600) {
            out.Note(now,Topic::Sample,"missing","wave","duration");
            return;
        }
        if (textured && length>=.008f && length<=10.f && (bytes[left] || bytes[right])) {
            segmentMs_ = Milli(length);
            segmentAt_ = now;
        }
        // A different channel or function may be unrelated mixed feedback.
        if (usable && index == 0 && length >= .35f) sustained_ = true;
        if (usable && sustained_ && length>0)
            observation_ = {now,waveOnset_,waveSerial_,Milli(length),0,0,true};
        else if (usable && bytes[left] == bytes[right] && bytes[lf] == bytes[rf] && length <= .2f)
            observation_ = {now,waveOnset_,waveSerial_,Milli(length),bytes[left],bytes[lf]};
        out.Note(now,Topic::Sample,"read","wave","segment",
                 {index,Milli(length),bytes[left],bytes[right],bytes[lf],bytes[rf]},edge);
    }
    void Wave(Ptr pc, uint32_t offset, uint64_t now, reflect::LookupBudget& budget, Sink out) {
        observation_ = {};
        segmentAt_ = 0;
        const bool previousValid = continuous_;
        continuous_ = false;
        Ptr mgr = nullptr, wave = nullptr;
        uint32_t active{}, sample{}, elapsed{}, scale{};
        Bit paused, allowed;
        if (!offset || !patterns::ReadField(pc,offset,mgr) || !mgr) {
            out.Note(now,Topic::Wave,"missing","unknown",offset ? "manager" : "property");
            return;
        }
        const auto mask = manager_.Advance(mgr,Class(mgr),now,budget,{
            {{"FFWaveform"},"ObjectProperty",&active},
            {{"CurrentSample"},"IntProperty",&sample},
            {{"ElapsedTime"},"FloatProperty",&elapsed},
            {{"ScaleAllWaveformsBy"},"FloatProperty",&scale},
            {{"bIsPaused"},"BoolProperty",&paused.offset,&paused.mask},
            {{"bAllowsForceFeedback"},"BoolProperty",&allowed.offset,&allowed.mask}});
        if (!(mask&1) || !patterns::ReadField(mgr,active,wave)) {
            out.Note(now,Topic::Wave,"missing","manager","wave-field");
            return;
        }
        if (!wave) {
            out.Note(now,Topic::Wave,lastWave_ && previousValid ? "stop" : "idle","manager","empty");
            lastWave_ = nullptr;
            lastIndex_ = lastElapsed_ = -1;
            continuous_ = true;
            return;
        }
        int index = -1;
        float time = 0, gain = 0;
        if ((mask & 7) != 7 || !patterns::ReadField(mgr,sample,index) || index < 0 || index >= 4096 ||
            !patterns::ReadField(mgr,elapsed,time) || !std::isfinite(time) || time < 0 || time > 86400) {
            out.Note(now,Topic::Wave,"missing","manager","clock");
            return;
        }
        uint32_t affected{}, array{}, effect{};
        Bit looping;
        Ptr field = nullptr, target = nullptr, source = nullptr;
        const auto found = wave_.Advance(wave,Class(wave),now,budget,{
            {{"AffectedPlayerController"},"ObjectProperty",&affected},
            {{"Samples"},"ArrayProperty",&array,nullptr,&field},
            {{"bIsLooping"},"BoolProperty",&looping.offset,&looping.mask},
            {{"EffectOwner"},"ObjectProperty",&effect}});
        const char* owner = (found&1) && patterns::ReadField(wave,affected,target) && target ?
                            (target == pc ? "player" : "foreign") : "manager";
        const int sourceKnown = (found&8) && patterns::ReadField(wave,effect,source) ? int(source!=nullptr) : -1;
        const int scaled = (mask&8) && patterns::ReadField(mgr,scale,gain) &&
            std::isfinite(gain) && gain >= 0 ? Milli(gain) : -1;
        const int ms = Milli(time);
        const int hold = paused.Get(mgr), enabled = allowed.Get(mgr), loop = looping.Get(wave);
        const bool changed = lastWave_ != wave;
        const bool rewind = previousValid && !changed &&
            (index < lastIndex_ || (index == lastIndex_ && ms+1 < lastElapsed_));
        const bool edge = changed || rewind || index != lastIndex_;
        // A time reset may be a loop or a replay. Never turn it into a pulse.
        const char* state = !previousValid ? "baseline" : changed ? "start" :
                            rewind ? "rewind" : hold == 1 ? "paused" : "active";
        const char* reason = enabled == 0 ? "disabled" : scaled == 0 ? "zero" :
            hold < 0 || enabled < 0 || loop < 0 || scaled < 0 ? "partial" : "clock";
        out.Note(now,Topic::Wave,state,owner,reason,{index,ms,scaled,hold,loop,sourceKnown},edge);
        if (!previousValid || changed || rewind) {
            if (!++waveSerial_) ++waveSerial_;
            waveOnset_ = uint64_t(ms) <= now ? now-ms : 0;
            eligible_ = previousValid && (changed || (rewind && loop==0)) && index==0 && ms<=40;
            sustained_ = false;
        }
        // The pause bit is absent on some builds. Require the live game
        // gate, an explicit owner and non-loop bit. Reject an explicit disable.
        if (hold == 1 || enabled == 0 || loop != 0 || target != pc || scaled <= 0 ||
            (!sustained_ && (index != 0 || now > waveOnset_+200))) eligible_ = false;
        const bool textured=target==pc && scaled>0 && hold!=1 && enabled!=0 && previousValid;
        if (out.log || eligible_ || textured)
            Sample(wave,field,array,index,now,budget,out,edge,eligible_,textured);
        lastWave_ = wave;
        lastIndex_ = index;
        lastElapsed_ = ms;
        continuous_ = true;
    }

    void Motion(Ptr pawn, uint64_t now, reflect::LookupBudget& budget, Sink out) {
        support_ = {};
        uint32_t base{}, volume{}, speed{};
        Ptr field = nullptr, floor = nullptr, zone = nullptr;
        const auto mask = pawn_.Advance(pawn,Class(pawn),now,budget,{
            {{"Base"},"ObjectProperty",&base},
            {{"PhysicsVolume"},"ObjectProperty",&volume},
            {{"Velocity"},"StructProperty",&speed,nullptr,&field}});
        if (!(mask&1) || !patterns::ReadField(pawn,base,floor) || floor == pawn)
            { lastBase_ = nullptr; out.Note(now,Topic::Support,"missing","pawn","base"); }
        else if (!floor) {
            out.Note(now,Topic::Support,lastBase_ ? "stop" : "idle","pawn","none");
            lastBase_ = nullptr;
        } else {
            uint32_t velocity{}, location{};
            Ptr prop = nullptr, posProp = nullptr;
            Vector v{}, player{}, pos{};
            const bool attached = lastBase_ != floor || now < motionAt_ || now-motionAt_ > 160;
            if (attached) {
                if (!++serial_) ++serial_;
                lastBase_ = floor;
                positionAt_ = 0;
                movingSamples_ = 0;
            }
            motionAt_ = now;
            const auto cls = Class(floor);
            const auto fields = cls ? FloorScan(cls).Advance(floor,cls,now,budget,{
                {{"Velocity"},"StructProperty",&velocity,nullptr,&prop},
                {{"Location"},"StructProperty",&location,nullptr,&posProp}}) : 0;
            bool valid = (fields&1) && VectorAt(floor,velocity,prop,velocity_,v);
            const bool located = (fields&2) && VectorAt(floor,location,posProp,location_,pos);
            const bool displaced = located && positionAt_ && now>positionAt_ && now-positionAt_<=160;
            if (displaced) {
                const float perSec = 1000.f/float(now-positionAt_);
                v = {(pos.x-lastPosition_.x)*perSec,(pos.y-lastPosition_.y)*perSec,
                     (pos.z-lastPosition_.z)*perSec};
                valid = v.Valid();
            }
            positionAt_ = located ? now : 0;
            lastPosition_ = pos;
            const bool local = (mask&4) && VectorAt(pawn,speed,field,relative_,player);
            Vector relative{player.x-v.x,player.y-v.y,player.z-v.z};
            const int rate = valid ? v.Speed() : 0;
            // Base is an attachment, not evidence of motion by itself.
            // Two successive observations reject an isolated teleport.
            movingSamples_ = rate >= 18 && rate <= 2200 ? std::min(movingSamples_+1,3) : 0;
            if (!attached && movingSamples_ >= 2)
                support_ = {now,serial_,float(rate),v.z,local ? float(relative.Speed()) : -1.f,displaced};
            out.Note(now,Topic::Support,attached ? "attach" : !valid ? "missing" :
                     v.Speed() ? "moving" : "still","base",!valid ? "velocity" : !local ? "partial" : "velocity",
                     {int(serial_),valid ? v.Speed() : -1,valid && local ? relative.Speed() : -1,
                      valid ? int(v.z) : 0},attached);
        }
        weather_ = {};
        if (!(mask&2) || !patterns::ReadField(pawn,volume,zone)) {
            out.Note(now,Topic::Wind,"missing","pawn","volume");
            return;
        }
        if (zone && !Class(zone)) {
            out.Note(now,Topic::Wind,"missing","pawn","volume-class");
            return;
        }
        if (!zone || !Metadata::Is(zone,"XWeatherVolume")) {
            out.Note(now,Topic::Wind,lastVolume_ ? "stop" : "idle","pawn",zone ? "other-volume" : "none");
            lastVolume_ = nullptr;
            return;
        }
        uint32_t intensity{}, gust{}, direction{};
        Bit pushes;
        Ptr prop = nullptr;
        const auto fields = volume_.Advance(zone,Class(zone),now,budget,{
            {{"CachedValue_CurrentWindIntensity"},"FloatProperty",&intensity},
            {{"CurrentGustState"},"ByteProperty",&gust},
            {{"NormalizedWindDirection"},"StructProperty",&direction,nullptr,&prop},
            {{"WindPushesPlayers"},"BoolProperty",&pushes.offset,&pushes.mask}});
        float value = 0;
        uint8_t state = 0;
        Vector v{};
        if ((fields&3) != 3 || !patterns::ReadField(zone,intensity,value) || !std::isfinite(value) ||
            value < 0 || !patterns::ReadField(zone,gust,state)) {
            out.Note(now,Topic::Wind,"missing","volume","fields");
            return;
        }
        const bool axis = (fields&4) && VectorAt(zone,direction,prop,direction_,v) &&
            v.x*v.x+v.y*v.y+v.z*v.z <= 1.05f;
        if (!axis) v = {};
        const int push = pushes.Get(zone);
        // A volume on another actor, an arbitrary wind sound or the
        // presence of a gust enum alone is not local exposure.
        if (axis && value>0 && push==1 && zone==lastVolume_ &&
            v.x*v.x+v.y*v.y+v.z*v.z >= .90f && value<=10000.f)
            weather_ = {now,value,v.x,v.y,state};
        out.Note(now,Topic::Wind,lastVolume_ != zone ? "enter" : value > 0 ? "active" : "calm",
                 "volume",axis && push >= 0 ? "local" : "partial",
                 {Milli(value),state,push,Milli(v.x),Milli(v.y),Milli(v.z)});
        lastVolume_ = zone;
    }
public:
    void Invalidate() {
        lastVolume_ = lastBase_ = lastWave_ = nullptr;
        weather_ = {};
        continuous_ = eligible_ = sustained_ = false;
        observation_ = {};
        segmentAt_ = 0;
        support_ = {};
        nextWave_ = nextMotion_ = 0;
    }
    void SamplePlayer(Ptr pc, Ptr pawn, uint32_t manager, uint64_t now,
                      reflect::LookupBudget& budget, Journal* out, bool waves, bool motion,
                      GameStateSnapshot& snapshot) {
        if (waves && now >= nextWave_) {
            if (nextWave_ && now > nextWave_+100) continuous_ = false;
            nextWave_ = now+12;
            if (budget.Available()) Wave(pc,manager,now,budget,{out});
            else {
                observation_ = {};
                segmentAt_ = 0;
                if (out) out->BudgetMiss(now);
            }
        }
        if (motion && now >= nextMotion_) {
            nextMotion_ = now+64;
            if (budget.Available()) Motion(pawn,now,budget,{out});
            else { support_ = {}; weather_ = {}; }
        }
        snapshot.nativeSampleAt = waves ? segmentAt_ : 0;
        snapshot.nativeSegmentMs = waves && segmentAt_ ? segmentMs_ : 0;
        snapshot.wave = waves ? observation_ : WaveObservation{};
        snapshot.support = motion ? support_ : SupportObservation{};
        snapshot.weather = motion ? weather_ : WeatherObservation{};
    }
    void SamplePlayer(Ptr pc, Ptr pawn, uint32_t manager, uint64_t now,
                      reflect::LookupBudget& budget, Journal& out) {
        GameStateSnapshot scratch{};
        SamplePlayer(pc,pawn,manager,now,budget,&out,true,true,scratch);
    }
};

} // namespace bsi_ds::hooks::proof
