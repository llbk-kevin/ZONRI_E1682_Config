// Read a local WPR CPU trace for the tested UI thread and QPC interval only.
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
// Kernel ImageLoad, PerfInfo, Thread and StackWalk event providers.
constexpr GUID image{0x2cb15d1d,0x5fc1,0x11d2,{0xab,0xe1,0,0xa0,0xc9,0x11,0xf5,0x18}};
constexpr GUID perf{0xce1dbfb4,0x137e,0x4da6,{0x87,0xb0,0x3f,0x59,0xaa,0x10,0x2c,0xbc}};
constexpr GUID thread{0x3d6fa8d1,0xfe05,0x11d0,{0x9d,0xda,0,0xc0,0x4f,0xd7,0xba,0x7c}};
constexpr GUID stack{0xdef2fe46,0x7bd6,0x4b80,{0xbd,0x94,0xf5,0x7f,0xe2,0x0d,0x0c,0xe3}};
struct Module {std::uint64_t address,size; std::wstring name;};
struct Callstack {std::uint64_t time; std::vector<std::uint64_t> frames;};
struct Sample {std::uint64_t time, ip; char event;};
std::vector<Module> modules;
std::vector<Callstack> stacks;
std::vector<Sample> samples;
std::uint32_t process, tid;
std::uint64_t first,last;

template<class T> T load(const EVENT_RECORD& e, unsigned offset) {
    T x{};
    if (offset + sizeof(T) <= e.UserDataLength)
        std::memcpy(&x, static_cast<const char*>(e.UserData) + offset, sizeof(T));
    return x;
}

void WINAPI receive(PEVENT_RECORD e) {
    const auto& h = e->EventHeader;
    const auto type = h.EventDescriptor.Opcode;
    const auto time=static_cast<std::uint64_t>(h.TimeStamp.QuadPart);
    const bool x64=(h.Flags&EVENT_HEADER_FLAG_32_BIT_HEADER)==0;
    const unsigned word=x64?8:4;
    const auto ptr = [&](unsigned at) -> std::uint64_t {
        return x64 ? load<std::uint64_t>(*e, at) : load<std::uint32_t>(*e, at);
    };
    if (IsEqualGUID(h.ProviderId,image)&&(type==10||type==3||type==4)) {
        const auto address=ptr(0),size=ptr(word); const auto pid=load<std::uint32_t>(*e,word*2);
        if (pid!=process && address<0x8000000000000000llu) return;
        unsigned offset=h.EventDescriptor.Version>=2?word*3+32:word*2+4;
        if (offset>=e->UserDataLength) return;
        std::wstring text;
        for (; offset+2 <= e->UserDataLength; offset+=2) {
            const auto c = load<wchar_t>(*e, offset);
            if (!c) break;
            text += c;
        }
        if (auto slash=text.find_last_of(L"\\/");slash!=std::wstring::npos) text.erase(0,slash+1);
        if (!text.empty()) modules.push_back({address,size,text});
        return;
    }
    // A StackWalk event can arrive later than the sampled instruction or context switch.
    if (IsEqualGUID(h.ProviderId,stack) && type==32) {
        const auto original=load<std::uint64_t>(*e,0);
        if (load<std::uint32_t>(*e,8)!=process||load<std::uint32_t>(*e,12)!=tid||original<first||original>last) return;
        Callstack call{original,{}};
        for(unsigned offset=16;offset+word<=e->UserDataLength;offset+=word) call.frames.push_back(ptr(offset));
        stacks.push_back(std::move(call));
    } else if (time>=first&&time<=last) {
        if (IsEqualGUID(h.ProviderId,perf)&&type==46&&load<std::uint32_t>(*e,word)==tid) samples.push_back({time,ptr(0),'P'});
        if (IsEqualGUID(h.ProviderId,thread)&&type==36) {
            if (load<std::uint32_t>(*e,4)==tid) samples.push_back({time,0,'O'});
            if (load<std::uint32_t>(*e,0)==tid) samples.push_back({time,0,'I'});
        }
    }
}
std::wstring resolve(std::uint64_t ip) {
    for(const auto& m:modules) if (ip>=m.address&&ip-m.address<m.size) {
        wchar_t offset[32]; swprintf(offset,32,L"+%llx",ip-m.address);
        return m.name+offset;
    }
    wchar_t value[32];swprintf(value,32,L"0x%llx",ip);return value;
}

void writeSample(const Sample& sample, const Callstack* stackRecord) {
    std::wprintf(L"%llu,%lc,%ls", sample.time, sample.event, sample.ip ? resolve(sample.ip).c_str() : L"");
    if (stackRecord)
        for (auto address : stackRecord->frames)
            std::wprintf(L",%ls", resolve(address).c_str());
    std::wprintf(L"\n");
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 6) return 1;
    process = wcstoul(argv[2],nullptr,10);
    tid = wcstoul(argv[3],nullptr,10);
    first = wcstoull(argv[4],nullptr,10);
    last = wcstoull(argv[5],nullptr,10);
    if (!process || !tid || last <= first) return 1;
    EVENT_TRACE_LOGFILEW log{};
    log.LogFileName = argv[1];
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    log.EventRecordCallback = receive;
    auto handle = OpenTraceW(&log);
    if (handle == INVALID_PROCESSTRACE_HANDLE) return 2;
    const auto result = ProcessTrace(&handle,1,nullptr,nullptr);
    CloseTrace(handle);
    if (result) return 3;

    std::unordered_multimap<std::uint64_t,const Callstack*> byTime;
    for (const auto& s : stacks) byTime.emplace(s.time,&s);
    for (const auto& s : samples) {
        const auto [a,b] = byTime.equal_range(s.time);
        if (a == b) writeSample(s, nullptr);
        for (auto it = a; it != b; ++it) writeSample(s, it->second);
    }
    std::fprintf(stderr,"modules=%zu samples=%zu stacks=%zu dropped=%lu freq=%lld\n",
                 modules.size(), samples.size(), stacks.size(), log.EventsLost, log.LogfileHeader.PerfFreq.QuadPart);
    return samples.empty() || log.EventsLost ? 4 : 0;
}
