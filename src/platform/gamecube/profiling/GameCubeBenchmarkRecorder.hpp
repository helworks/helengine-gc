#pragma once
#include <cstddef>
#include <cstdint>
#include "platform/gamecube/profiling/GameCubeBenchmarkGuard.hpp"

namespace helengine::gamecube {
// Independent of Core/SDK/GPU. Callers supply actual clock reads and ready state.
struct GameCubeBenchmarkConfig {
    const char* Scene;
    const char* SceneGuid;
    const char* CaptureId;
    std::uint32_t WarmupFrames;
    std::uint32_t RequestedFrames;
    std::uint32_t Iteration;
};
struct GameCubeBenchmarkEndpoints {
    std::uint64_t UpdateStart, UpdateEnd, PreDrawStart, PreDrawEnd, DrawStart, DrawEnd, ServiceStart, ServiceEnd;
};
struct GameCubeBenchmarkSpan {
    std::uint64_t Start, End;
    std::uint32_t Id, Parent, Kind, Code, TypeHash, Owner;
    std::int32_t Index;
};
struct GameCubeBenchmarkFrame {
    std::uint64_t Id = 0, Start = 0, End = 0, PresentConfirm = 0;
    GameCubeBenchmarkEndpoints Phases{};
    std::uint32_t VblankFirst = 0, VblankLast = 0, SubmitViBefore = 0, SubmitViAfter = 0;
    std::uint32_t SceneDraws = 0;
    std::uint64_t SubmissionSequence = 0, ConfirmLoopSequence = 0;
    std::uint32_t FramebufferIndex = 0;
};
struct GameCubeBenchmarkNoTrace {};
struct GameCubeBenchmarkTraceStore {
    GameCubeBenchmarkSpan Spans[3][256]{};
    std::uint32_t Count[3]{};
};

// Language-only conditional storage: no hosted C/C++ standard-library dependency.
template<bool Detailed> struct GameCubeBenchmarkStorage {};
template<> struct GameCubeBenchmarkStorage<true> : GameCubeBenchmarkTraceStore {};
inline bool GameCubeBenchmarkTokenEqual(const char* left, const char* right) {
    if (left==nullptr || right==nullptr) return left==right;
    while (*left && *left==*right) { ++left; ++right; }
    return *left==*right;
}
// Fixed JSON line formatter used only after the window stops; never allocates or uses stdio.
class GameCubeBenchmarkJsonLine final {
public:
    void Begin(const char* type) { Length=0; Good=true; Text("HE_GC_BENCH_V1 {\"type\":"); Quoted(type); }
    void String(const char* key, const char* value) { Field(key); Quoted(value); }
    void Number(const char* key, std::uint64_t value) { Field(key); Unsigned(value); }
    void Time(const char* key, std::uint64_t value) { Field(key); Character('"'); Unsigned(value); Character('"'); }
    void Signed(const char* key, std::int32_t value) {
        Field(key);
        if(value<0) { Character('-'); Unsigned(static_cast<std::uint64_t>(-static_cast<std::int64_t>(value))); }
        else Unsigned(static_cast<std::uint64_t>(value));
    }
    void Clock() { Text(",\"clock\":{\"domain\":\"guest\",\"source\":\"libogc gettime / PPC timebase\",\"kind\":\"wall\",\"resolution_ns\":1000,\"representation\":\"floor_microseconds\",\"raw_tick_hz\":40500000,\"raw_tick_ns_num\":2000,\"raw_tick_ns_den\":81}"); }
    void Null(const char* key) { Field(key); Text("null"); }
    void Boolean(const char* key, bool value) { Field(key); Text(value?"true":"false"); }
    bool Emit(bool (*line)(void*,const char*), void* context) { Character('}'); return Good && line(context,Buffer); }
private:
    void Character(char value) {
        if(Length+1>=sizeof(Buffer)) { Good=false; return; }
        Buffer[Length++]=value; Buffer[Length]='\0';
    }
    void Text(const char* value) { while(*value) Character(*value++); }
    void Quoted(const char* value) {
        Character('"');
        while(*value) {
            const auto c=static_cast<unsigned char>(*value++);
            if(c<32u || c>=127u) { Good=false; return; }
            if(c=='"' || c=='\\') Character('\\');
            Character(static_cast<char>(c));
        }
        Character('"');
    }
    void Field(const char* key) { Character(','); Quoted(key); Character(':'); }
    void Unsigned(std::uint64_t value) {
        char digits[24]; unsigned count=0;
        do { digits[count++]=static_cast<char>('0'+value%10u); value/=10u; } while(value);
        while(count) Character(digits[--count]);
    }
    char Buffer[506]{};
    std::size_t Length=0;
    bool Good=true;
};

// Template physically omits all detailed storage from the baseline executable.
template<bool Detailed> class GameCubeBenchmarkRecorder final {
public:
    static constexpr std::uint32_t MaxFrames = Detailed ? 3 : 30;
    static constexpr std::uint32_t MaxSpans = Detailed ? 256 : 0;
    enum Fault : std::uint32_t { Overflow=1, Clock=2, Incomplete=4, SceneChanged=8, Ordering=16, Configuration=32 };
    enum Kind : std::uint32_t { Frame=0, Update=1, PreDraw=2, Draw=3, CoreStage=4, Updateable=5 };
    using EmitLine = bool (*)(void*, const char*);

    explicit GameCubeBenchmarkRecorder(GameCubeBenchmarkConfig config) : Config(config) {
        if (!Token(config.Scene) || !Token(config.SceneGuid) || !Token(config.CaptureId)
            || config.RequestedFrames==0 || config.RequestedFrames>MaxFrames
            || config.WarmupFrames>30u) Fail(Configuration);
    }
    bool IsWindowActive() const { return Pending && !Finished; }
    bool IsMeasuring() const { return Pending && Measured && !Finished; }
    bool IsDone() const { return Finished; }
    bool WasExported() const { return Exported; }
    bool NeedsGuardConfirmation() const { return GuardPending; }
    std::uint32_t Faults() const { return FaultMask; }
    std::uint32_t FrameCount() const { return Captured; }
    const GameCubeBenchmarkFrame& GetFrame(std::uint32_t index) const { return Frames[index]; }
    std::uint32_t SpanCount(std::uint32_t frame) const {
        if constexpr(Detailed) return Trace.Count[frame];
        return 0;
    }
    const GameCubeBenchmarkSpan* Spans(std::uint32_t frame) const {
        if constexpr(Detailed) return Trace.Spans[frame];
        return nullptr;
    }
    // Confirmation is a following normal app-loop entry after the unchanged VI wait, never an invented acquire.
    void ConfirmPresent(std::uint32_t vi, std::uint64_t actualReadUs, std::uint64_t nextLoop,
                        std::uint64_t submission, std::uint32_t framebuffer) {
        if (Finished) return;
        if (Pending) { Fail(Incomplete); return; }
        if (!GuardPending) return;
        const auto progress = static_cast<std::uint32_t>(vi - Current.SubmitViBefore);
        if (!progress || progress >= 0x80000000u || actualReadUs < Current.End
            || static_cast<std::uint32_t>(Current.SubmitViAfter - Current.SubmitViBefore) > progress) { Fail(Clock); return; }
        if (Current.Id == UINT64_MAX || nextLoop != Current.Id + 1u || submission != Current.SubmissionSequence
            || framebuffer != Current.FramebufferIndex) { Fail(Ordering); return; }
        if (Measured) {
            auto& frame = Frames[Captured - 1u];
            frame.VblankLast = vi; frame.PresentConfirm = actualReadUs; frame.ConfirmLoopSequence = nextLoop;
        } else ++Warmed;
        PreviousId = Current.Id; PreviousVblankEnd = vi; PreviousConfirmUs = actualReadUs;
        PreviousSubmission = submission; HavePrevious = true; GuardPending = false;
        if (Captured == Config.RequestedFrames) Finished = true;
    }
    void SetMemory(std::uint32_t boot, std::uint32_t busClock) {
        if (Finished || Pending || GuardPending || Warmed || Captured) { Fail(Ordering); return; }
        if (!GameCubeBenchmarkOriginalProfile(boot, busClock)) { Fail(Configuration); return; }
        BootMemory = boot; BootBusClock = busClock; MemoryReady = true;
    }
    void Begin(std::uint64_t id, bool ready, std::uint64_t start, std::uint32_t vi) {
        if (Finished) return;
        if (Pending || GuardPending) { Fail(Incomplete); return; }
        if (!ready) {
            if (Captured) Fail(SceneChanged);
            Warmed = 0; Attempted = 0; HavePrevious = false; Skipped = true; return;
        }
        if (!MemoryReady || id == 0) { Fail(Configuration); return; }
        if (HavePrevious && (start < PreviousConfirmUs || static_cast<std::uint32_t>(vi - PreviousVblankEnd) >= 0x80000000u)) { Fail(Clock); return; }
        if (HavePrevious && (PreviousId == UINT64_MAX || id != PreviousId + 1u)) { Fail(Ordering); return; }
        Skipped = false; Pending = true; Measured = Warmed >= Config.WarmupFrames;
        Current = {}; Current.Id = id; Current.Start = start; Current.VblankFirst = vi;
        HaveRead = false; LastSample = start; ++Attempted;
    }
    void Read(std::uint64_t actualRead) {
        if (!Pending || Finished) return;
        if (actualRead<LastSample) { Fail(Clock); return; }
        LastSample=actualRead; LastRead=actualRead; HaveRead=true;
    }
    void RecordCore(std::uint32_t stage, std::uint64_t elapsed) {
        if (!IsMeasuring()) return;
        if (stage<1 || stage>17) { Fail(Incomplete); return; }
        if constexpr(Detailed) {
            std::uint64_t start, end;
            if (!Consume(elapsed,start,end)) return;
            AddSpan(start,end,CoreStage,stage,stage<=7?2:4,0,0,-1);
        }
    }
    void RecordComponent(std::int32_t index, std::uint32_t hash, std::uint32_t owner, std::uint64_t elapsed) {
        if (!IsMeasuring()) return;
        if constexpr(Detailed) {
            std::uint64_t start,end;
            if (index<0) { Fail(Incomplete); return; }
            if (!Consume(elapsed,start,end)) return;
            AddSpan(start,end,Updateable,0,UINT32_MAX,hash,owner,index);
        }
    }
    void ClockFault() { if (!Finished) Fail(Clock); }
    void CancelIncomplete() { if (!Finished) Fail(Incomplete); }
    void End(bool ready,std::uint32_t draws,std::uint64_t end,std::uint32_t submitViBefore,std::uint32_t submitViAfter,
             std::uint64_t submission,std::uint32_t framebuffer,GameCubeBenchmarkEndpoints phases) {
        if (Finished) return;
        if (!Pending) { if (Skipped) { Skipped=false;return; } Fail(Incomplete);return; }
        if (!ready) { Fail(SceneChanged);return; }
        if (!draws) { Fail(Incomplete);return; }
        if (!submission || framebuffer>1u || (HavePrevious && (PreviousSubmission==UINT64_MAX || submission!=PreviousSubmission+1u))) { Fail(Ordering);return; }
        if (static_cast<std::uint32_t>(submitViBefore-Current.VblankFirst)>=0x80000000u
            || static_cast<std::uint32_t>(submitViAfter-submitViBefore)>=0x80000000u || end<LastSample) { Fail(Clock);return; }
        const std::uint64_t points[]={Current.Start,phases.UpdateStart,phases.UpdateEnd,phases.PreDrawStart,phases.PreDrawEnd,
            phases.DrawStart,phases.DrawEnd,phases.ServiceStart,phases.ServiceEnd,end};
        if (phases.ServiceEnd!=end) { Fail(Ordering);return; }
        for (unsigned i=1;i<10;++i) if (points[i]<points[i-1]) { Fail(Ordering);return; }
        Current.End=end;Current.Phases=phases;Current.SubmissionSequence=submission;Current.SceneDraws=draws;Current.FramebufferIndex=framebuffer;
        Current.SubmitViBefore=submitViBefore;Current.SubmitViAfter=submitViAfter;
        if (!Measured) { Pending=false;GuardPending=true;return; }
        if constexpr(Detailed) {
            AddSpan(Current.Start,end,Frame,0,0,0,0,-1,1);
            AddSpan(phases.UpdateStart,phases.UpdateEnd,Update,0,1,0,0,-1,2);
            AddSpan(phases.PreDrawStart,phases.PreDrawEnd,PreDraw,0,1,0,0,-1,3);
            AddSpan(phases.DrawStart,phases.DrawEnd,Draw,0,1,0,0,-1,4);
            if (Finished || !ValidateSpans()) return;
        }
        Frames[Captured++]=Current;Pending=false;GuardPending=true;
    }
    // No formatting or callback is reachable while a window or its final guard is pending.
    bool Emit(EmitLine line, void* context) {
        if (!Finished || Pending || GuardPending || Exported || line==nullptr) return false;
        Exported=true;GameCubeBenchmarkJsonLine out;
        MetaPart(out,0);out.Number("version",1);out.String("platform","gamecube");out.String("mode",Detailed?"trace":"baseline");
        out.String("capture_id",Safe(Config.CaptureId));out.Number("iteration",Config.Iteration);if(!out.Emit(line,context))return false;
        MetaPart(out,1);out.String("scene",Safe(Config.Scene));out.String("scene_guid",Safe(Config.SceneGuid));
        out.Number("warmup_app_frames",Config.WarmupFrames);out.Number("requested_app_frames",Config.RequestedFrames);if(!out.Emit(line,context))return false;
        MetaPart(out,2);out.Clock();out.String("frame_end_boundary","after_GX_DrawDone_before_VI_wait");out.String("vi_wait_scope","outside_CPU_frame");if(!out.Emit(line,context))return false;
        MetaPart(out,3);out.Number("configured_ram_bytes",25165824);out.Null("physical_ram_bytes");
        if(MemoryReady) { out.Number("boot_reported_ram_bytes",BootMemory);out.Number("boot_reported_bus_hz",BootBusClock); }
        else { out.Null("boot_reported_ram_bytes");out.Null("boot_reported_bus_hz"); }
        out.Null("heap_total_bytes");out.Null("heap_used_bytes");out.Null("heap_free_bytes");
        out.String("memory_availability","boot_MEM1_no_heap_snapshot");if(!out.Emit(line,context))return false;
        MetaPart(out,4);out.Time("timestamp_origin_us",Captured?Frames[0].Start:0);out.Number("frame_capacity",MaxFrames);out.Number("span_capacity_per_frame",MaxSpans);out.Number("recorder_bytes",sizeof(*this));
        out.String("frame_start_boundary","before_update_service");out.String("present_guard","next_loop_after_VI_wait");out.String("type_legend","hash_only");
        out.String("diagnostic_io","native_infos_suppressed_export_after_window");if(!out.Emit(line,context))return false;
        std::uint32_t spans=0;
        if(!FaultMask)for(std::uint32_t f=0;f<Captured;++f) {
            const auto& r=Frames[f];FramePart(out,r,f,0);out.Time("start_us",r.Start);out.Time("end_us",r.End);out.Time("present_confirm_us",r.PresentConfirm);
            out.Number("vi_first",r.VblankFirst);out.Number("vi_submit_before",r.SubmitViBefore);out.Number("vi_submit_after",r.SubmitViAfter);out.Number("vi_confirm",r.VblankLast);if(!out.Emit(line,context))return false;
            FramePart(out,r,f,1);out.Time("update_start_us",r.Phases.UpdateStart);out.Time("update_end_us",r.Phases.UpdateEnd);out.Time("predraw_start_us",r.Phases.PreDrawStart);out.Time("predraw_end_us",r.Phases.PreDrawEnd);if(!out.Emit(line,context))return false;
            FramePart(out,r,f,2);out.Time("draw_start_us",r.Phases.DrawStart);out.Time("draw_end_us",r.Phases.DrawEnd);out.Time("service_start_us",r.Phases.ServiceStart);out.Time("service_end_us",r.Phases.ServiceEnd);if(!out.Emit(line,context))return false;
            FramePart(out,r,f,3);out.Number("scene_draws",r.SceneDraws);out.Number("framebuffer_index",r.FramebufferIndex);out.Time("submission_sequence",r.SubmissionSequence);out.Time("confirm_loop_sequence",r.ConfirmLoopSequence);if(!out.Emit(line,context))return false;
            if constexpr(Detailed)for(std::uint32_t i=0;i<Trace.Count[f];++i) {
                const auto& event=Trace.Spans[f][i];const char* kinds[]={"frame","update","pre_draw","draw","core_stage","updateable"};
                out.Begin("span");out.Number("group",f+1);out.Time("frame_id",r.Id);out.Number("id",event.Id);out.Number("parent_id",event.Parent);
                out.String("kind",kinds[event.Kind]);out.Number("code",event.Code);out.Time("start_us",event.Start);out.Time("end_us",event.End);
                out.Signed("index",event.Index);out.Number("type_hash",event.TypeHash);out.Number("owner",event.Owner);if(!out.Emit(line,context))return false;++spans;
            }
        }
        out.Begin("end");out.Number("group",0);out.Boolean("complete",FaultMask==0);out.Number("faults",FaultMask);
        out.Number("frames",FaultMask?0:Captured);out.Number("frame_parts",FaultMask?0:Captured*4);out.Number("meta_parts",5);out.Number("spans",spans);
        out.Number("metrics",0);out.Number("attempted_frames",Attempted);out.Number("warmup_frames",Warmed);return out.Emit(line,context);
    }
private:
    static void MetaPart(GameCubeBenchmarkJsonLine& out,std::uint32_t part) {
        out.Begin("meta");out.Number("group",0);out.Number("part",part);out.Number("parts",5);
    }
    static void FramePart(GameCubeBenchmarkJsonLine& out,const GameCubeBenchmarkFrame& frame,std::uint32_t sample,std::uint32_t part) {
        out.Begin("frame");out.Number("group",sample+1);out.Number("part",part);out.Number("parts",4);out.Time("frame_id",frame.Id);out.Number("sample",sample);
    }
    static bool Token(const char* value) {
        if (!value || !*value) return false;
        for (unsigned i=0;;++i) {
            const char c=value[i]; if(!c) return i<=80;
            if(i>=80 || !((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.')) return false;
        }
    }
    static const char* Safe(const char* token) { return Token(token)?token:"invalid"; }
    void Fail(std::uint32_t reason) { FaultMask|=reason; Finished=true; Pending=false; GuardPending=false; }
    bool Consume(std::uint64_t elapsed,std::uint64_t& start,std::uint64_t& end) {
        if (!HaveRead || elapsed>LastRead || LastRead-elapsed<Current.Start) { Fail(Clock); return false; }
        start=LastRead-elapsed;end=LastRead;HaveRead=false;return true;
    }
    void AddSpan(std::uint64_t start,std::uint64_t end,std::uint32_t kind,std::uint32_t code,
        std::uint32_t parent,std::uint32_t hash,std::uint32_t owner,std::int32_t index,std::uint32_t fixedId=0) {
        if constexpr(Detailed) {
            if (Finished) return;
            auto& count=Trace.Count[Captured];
            if(count>=256 || (fixedId==0 && count>=252)) { Fail(Overflow); return; }
            Trace.Spans[Captured][count]={start,end,fixedId?fixedId:5+count,parent,kind,code,hash,owner,index};++count;
        }
    }
    bool ValidateSpans() {
        if constexpr(Detailed) {
            auto* events=Trace.Spans[Captured];const auto count=Trace.Count[Captured];
            unsigned objectManagerObserved=0, renderManagerObserved=0, boundaryObserved=0;
            for(std::uint32_t i=0;i<count;++i) {
                auto& event=events[i];
                if(event.Kind==CoreStage && event.Code==3) ++objectManagerObserved;
                if(event.Kind==CoreStage && event.Code==9) ++renderManagerObserved;
                if(event.Kind==CoreStage && event.Code==8) ++boundaryObserved;
                if(event.Parent==UINT32_MAX) {
                    const GameCubeBenchmarkSpan* best=nullptr;
                    for(std::uint32_t p=0;p<count;++p) {
                        const auto& candidate=events[p];
                        if(candidate.Kind==CoreStage && candidate.Code==3 && candidate.Start<=event.Start && event.End<=candidate.End
                            && (!best || candidate.End-candidate.Start<best->End-best->Start)) best=&candidate;
                    }
                    if(!best) { Fail(Incomplete); return false; } event.Parent=best->Id;
                }
                if(event.End<event.Start || event.Start<Current.Start || event.End>Current.End) { Fail(Ordering);return false; }
                if(event.Parent) {
                    const GameCubeBenchmarkSpan* parent=nullptr;
                    for(std::uint32_t p=0;p<count;++p) if(events[p].Id==event.Parent) parent=&events[p];
                    if(!parent || parent->Start>event.Start || event.End>parent->End) { Fail(Ordering);return false; }
                }
            }
            // Root timers alone cannot establish that generated runtime probes executed.
            if(objectManagerObserved!=1 || renderManagerObserved!=1 || boundaryObserved!=1) { Fail(Incomplete); return false; }
        }
        return true;
    }
    GameCubeBenchmarkConfig Config;
    GameCubeBenchmarkFrame Frames[MaxFrames]{};
    GameCubeBenchmarkStorage<Detailed> Trace{};
    GameCubeBenchmarkFrame Current{};
    std::uint64_t LastRead=0,LastSample=0,PreviousId=0,PreviousConfirmUs=0,PreviousSubmission=0;
    std::uint32_t Captured=0,Warmed=0,Attempted=0,FaultMask=0,PreviousVblankEnd=0;
    std::uint32_t BootMemory=0,BootBusClock=0;
    bool MemoryReady=false;
    bool Pending=false,Measured=false,Finished=false,Exported=false,HaveRead=false,HavePrevious=false,Skipped=false,GuardPending=false;
};

} // namespace helengine::gamecube
