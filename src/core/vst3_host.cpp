#include "vst3_host.h"

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivsthostapplication.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "pluginterfaces/vst/vsttypes.h"

namespace fs = std::filesystem;

namespace axon::vst3 {
namespace {

using namespace Steinberg;

// ------------------------------------------------------------------ utils ---

std::string utf16ToUtf8(const char16_t* s, int maxLen = 128) {
    std::string out;
    for (int i = 0; i < maxLen && s[i] != 0; ++i) {
        const uint32_t cp = s[i];
        if (cp < 0x80) out.push_back((char) cp);
        else if (cp < 0x800) {
            out.push_back((char) (0xC0 | (cp >> 6)));
            out.push_back((char) (0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char) (0xE0 | (cp >> 12)));
            out.push_back((char) (0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char) (0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

void setString128(Steinberg::Vst::String128 dest, const std::string& s) {
    size_t i = 0;
    for (; i < 127 && i < s.size(); ++i) dest[i] = (char16_t) (unsigned char) s[i];
    dest[i] = 0;
}

std::string cidToString(const TUID cid) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(32);
    for (int i = 0; i < 16; ++i) {
        out.push_back(hex[(cid[i] >> 4) & 0xF]);
        out.push_back(hex[cid[i] & 0xF]);
    }
    return out;
}

bool stringToCid(const std::string& s, TUID out) {
    if (s.size() != 32) return false;
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (int i = 0; i < 16; ++i) {
        const int hi = hexVal(s[(size_t) i * 2]);
        const int lo = hexVal(s[(size_t) i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (char) ((hi << 4) | lo);
    }
    return true;
}

// ------------------------------------------------------------------- refs ---

template <typename T>
class Ref {
public:
    Ref() = default;
    explicit Ref(T* p) : p_(p) { if (p_) p_->addRef(); }
    Ref(const Ref& o) : p_(o.p_) { if (p_) p_->addRef(); }
    Ref(Ref&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    Ref& operator=(const Ref& o) { if (this != &o) { if (p_) p_->release(); p_ = o.p_; if (p_) p_->addRef(); } return *this; }
    Ref& operator=(Ref&& o) noexcept { if (this != &o) { if (p_) p_->release(); p_ = o.p_; o.p_ = nullptr; } return *this; }
    ~Ref() { if (p_) p_->release(); }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void reset() { reset(nullptr); }
    void reset(T* p) { if (p_) p_->release(); p_ = p; if (p_) p_->addRef(); }
private:
    T* p_ = nullptr;
};

// ------------------------------------------------------------- host ifaces ---

struct HostApplication final : Steinberg::Vst::IHostApplication {
    tresult PLUGIN_API getName(Steinberg::Vst::String128 name) override {
        setString128(name, "AXON");
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(TUID, TUID, void** obj) override {
        if (obj) *obj = nullptr;
        return kNotImplemented;
    }
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override {
        if (obj) *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs_; }
    uint32 PLUGIN_API release() override {
        const uint32 r = --refs_;
        if (r == 0) delete this;
        return r;
    }
    std::atomic<uint32> refs_ { 1 };
};

struct MemStream final : Steinberg::IBStream {
    explicit MemStream(std::vector<uint8_t>* external = nullptr) : ext_(external) {}
    tresult PLUGIN_API read(void* buffer, int32 numBytes, int32* numBytesRead) override {
        const size_t avail = data_.size() - std::min(pos_, data_.size());
        const int32 n = (int32) std::min<size_t>((size_t) std::max(numBytes, 0), avail);
        if (n > 0 && buffer) std::memcpy(buffer, data_.data() + pos_, (size_t) n);
        pos_ += (size_t) n;
        if (numBytesRead) *numBytesRead = n;
        return kResultOk;
    }
    tresult PLUGIN_API write(void* buffer, int32 numBytes, int32* numBytesWritten) override {
        if (numBytes <= 0 || buffer == nullptr) { if (numBytesWritten) *numBytesWritten = 0; return kResultOk; }
        if (pos_ + (size_t) numBytes > data_.size()) data_.resize(pos_ + (size_t) numBytes);
        std::memcpy(data_.data() + pos_, buffer, (size_t) numBytes);
        pos_ += (size_t) numBytes;
        if (numBytesWritten) *numBytesWritten = numBytes;
        return kResultOk;
    }
    tresult PLUGIN_API seek(int64 pos, int32 mode, int64* result) override {
        int64 np = pos;
        if (mode == kIBSeekCur) np = (int64) pos_ + pos;
        else if (mode == kIBSeekEnd) np = (int64) data_.size() + pos;
        if (np < 0) np = 0;
        pos_ = (size_t) np;
        if (result) *result = np;
        return kResultOk;
    }
    tresult PLUGIN_API tell(int64* pos) override {
        if (pos) *pos = (int64) pos_;
        return kResultOk;
    }
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override { if (obj) *obj = nullptr; return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return ++refs_; }
    uint32 PLUGIN_API release() override { const uint32 r = --refs_; if (r == 0) delete this; return r; }
    std::vector<uint8_t> data_;
    std::vector<uint8_t>* ext_ = nullptr;
    size_t pos_ = 0;
    std::atomic<uint32> refs_ { 1 };
};

struct EventList final : Steinberg::Vst::IEventList {
    std::vector<Steinberg::Vst::Event> events;
    tresult PLUGIN_API getEventCount() override { return (tresult) events.size(); }
    tresult PLUGIN_API getEvent(int32 index, Steinberg::Vst::Event& e) override {
        if (index < 0 || (size_t) index >= events.size()) return kInvalidArgument;
        e = events[(size_t) index];
        return kResultOk;
    }
    tresult PLUGIN_API addEvent(Steinberg::Vst::Event& e) override { events.push_back(e); return kResultOk; }
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override { if (obj) *obj = nullptr; return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
    uint32 refs = 100;   // never freed by plugins; owned by us
};

struct ParamQueue final : Steinberg::Vst::IParamValueQueue {
    Steinberg::Vst::ParamID id = 0;
    struct Point { int32 sampleOffset; double value; };
    std::vector<Point> points;

    Steinberg::Vst::ParamID PLUGIN_API getParameterId() override { return id; }
    int32 PLUGIN_API getPointCount() override { return (int32) points.size(); }
    tresult PLUGIN_API getPoint(int32 index, int32& sampleOffset, double& value) override {
        if (index < 0 || (size_t) index >= points.size()) return kInvalidArgument;
        sampleOffset = points[(size_t) index].sampleOffset;
        value = points[(size_t) index].value;
        return kResultOk;
    }
    tresult PLUGIN_API addPoint(int32 sampleOffset, double value, int32& index) override {
        points.push_back({ sampleOffset, value });
        index = (int32) points.size() - 1;
        return kResultOk;
    }
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override { if (obj) *obj = nullptr; return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
    uint32 refs = 100;
};

struct ParamChanges final : Steinberg::Vst::IParameterChanges {
    std::vector<ParamQueue> queues;
    tresult PLUGIN_API getParameterCount() override { return (int32) queues.size(); }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
        if (index < 0 || (size_t) index >= queues.size()) return nullptr;
        return &queues[(size_t) index];
    }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API addParameterData(const Steinberg::Vst::ParamID& id, int32& index) override {
        for (size_t i = 0; i < queues.size(); ++i)
            if (queues[i].id == id) { index = (int32) i; return &queues[i]; }
        queues.emplace_back();
        queues.back().id = id;
        index = (int32) queues.size() - 1;
        return &queues.back();
    }
    tresult PLUGIN_API queryInterface(const TUID, void** obj) override { if (obj) *obj = nullptr; return kNoInterface; }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
    uint32 refs = 100;
};

// ------------------------------------------------------------------ module ---

struct ModuleHandle {
    void* dl = nullptr;
    IPluginFactory* factory = nullptr;
    using GetFactoryFn = Steinberg::IPluginFactory* (*)();
    bool open(const std::string& binary, std::string& err) {
        dl = ::dlopen(binary.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (dl == nullptr) {
            const char* e = ::dlerror();
            err = e ? e : "dlopen failed";
            return false;
        }
        auto getFactory = (GetFactoryFn) ::dlsym(dl, "GetPluginFactory");
        if (getFactory == nullptr) { err = "no GetPluginFactory export"; return false; }
        factory = getFactory();
        if (factory == nullptr) { err = "GetPluginFactory returned null"; return false; }
        return true;
    }
    void close() {
        if (factory) { factory->release(); factory = nullptr; }
        if (dl) { ::dlclose(dl); dl = nullptr; }
    }
    ~ModuleHandle() { close(); }
};

std::string resolveBinary(const fs::path& bundle) {
    if (!fs::is_directory(bundle)) return bundle.string();
    const fs::path contents = bundle / "Contents";
    if (fs::exists(contents)) {
        for (const char* arch : { "x86_64-linux", "aarch64-linux", "i386-linux" }) {
            const fs::path dir = contents / arch;
            if (!fs::is_directory(dir)) continue;
            for (const auto& e : fs::directory_iterator(dir))
                if (e.path().extension() == ".so") return e.path().string();
        }
    }
    return bundle.string();
}

} // namespace

// ================================================================ scanning

std::vector<PluginInfo> scanBundle(const std::string& path) {
    std::vector<PluginInfo> out;
    const fs::path bundle(path);
    if (!fs::exists(bundle)) return out;
    const std::string binary = resolveBinary(bundle);
    if (binary.empty()) return out;

    ModuleHandle mod;
    std::string err;
    if (!mod.open(binary, err)) return out;

    const int32 count = mod.factory->countClasses();
    for (int32 i = 0; i < count; ++i) {
        Steinberg::PClassInfo ci {};
        if (mod.factory->getClassInfo(i, &ci) != kResultOk) continue;
        const std::string cat = ci.category;
        if (cat.find("Audio Module Class") == std::string::npos) continue;

        PluginInfo info;
        info.bundle = path;
        info.binary = binary;
        info.name = ci.name;
        info.category = cat;
        info.cid = cidToString(ci.cid);
        info.isInstrument = cat.find("Instrument") != std::string::npos;
        Steinberg::PFactoryInfo fi {};
        if (mod.factory->getFactoryInfo(&fi) == kResultOk) info.vendor = fi.vendor;

        if (auto* f2 = [&]() -> IPluginFactory2* {
                Steinberg::IPluginFactory2* p = nullptr;
                if (mod.factory->queryInterface(Steinberg::IPluginFactory2::iid, (void**) &p) == kResultOk) return p;
                return nullptr;
            }()) {
            Steinberg::PClassInfo2 ci2 {};
            if (f2->getClassInfo2(i, &ci2) == kResultOk) {
                info.subCategories = ci2.subCategories;
                if (info.isInstrument && info.subCategories.find("Instrument") == std::string::npos)
                    info.isInstrument = true;
            }
            f2->release();
        }
        out.push_back(std::move(info));
    }
    return out;
}

std::vector<PluginInfo> scanPath(const std::string& root) {
    std::vector<PluginInfo> out;
    std::error_code ec;
    if (root.empty() || !fs::exists(root, ec)) return out;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        const auto& p = it->path();
        if (p.extension() != ".vst3") continue;
        if (it->is_directory()) it.disable_recursion_pending();
        for (auto& info : scanBundle(p.string())) out.push_back(std::move(info));
    }
    return out;
}

std::vector<PluginInfo> scanRoots() {
    std::vector<std::string> roots;
    if (const char* env = std::getenv("AXON_VST3_PATH")) {
        std::string s(env);
        size_t start = 0;
        while (start <= s.size()) {
            const size_t sep = s.find(':', start);
            const std::string part = s.substr(start, sep == std::string::npos ? std::string::npos : sep - start);
            if (!part.empty()) roots.push_back(part);
            if (sep == std::string::npos) break;
            start = sep + 1;
        }
    }
    const char* home = std::getenv("HOME");
    if (home) roots.push_back(std::string(home) + "/.vst3");
    roots.push_back("/usr/lib/vst3");
    roots.push_back("/usr/local/lib/vst3");
    roots.push_back("/usr/lib/x86_64-linux-gnu/vst3");
    roots.push_back("/opt/vst3");

    std::vector<PluginInfo> all;
    for (const auto& r : roots) {
        for (auto& info : scanPath(r)) all.push_back(std::move(info));
    }
    std::sort(all.begin(), all.end(), [](const PluginInfo& a, const PluginInfo& b) {
        if (a.isInstrument != b.isInstrument) return a.isInstrument;
        return a.name < b.name;
    });
    return all;
}

// ================================================================= Instance

struct Instance::Impl {
    PluginInfo info;
    ModuleHandle module;
    Ref<Steinberg::Vst::IComponent> component;
    Ref<Steinberg::Vst::IAudioProcessor> processor;
    Ref<Steinberg::Vst::IEditController> controller;
    Ref<Steinberg::IPlugView> view;
    Ref<HostApplication> hostApp;
    Ref<MemStream> stateStream;
    EventList events;
    ParamChanges changes_[2];            // double-buffered UI->audio param changes
    std::atomic<size_t> changesWriteIdx { 0 };  // UI (producer) commits here
    std::atomic<size_t> changesReadIdx  { 0 };  // audio (consumer) consumes here

    struct Handler final : Steinberg::Vst::IComponentHandler {
        Impl* owner = nullptr;
        tresult PLUGIN_API beginEdit(Steinberg::Vst::ParamID) override { return kResultOk; }
        tresult PLUGIN_API performEdit(Steinberg::Vst::ParamID id, double value) override {
            owner->onEdit(id, value);
            return kResultOk;
        }
        tresult PLUGIN_API endEdit(Steinberg::Vst::ParamID) override { return kResultOk; }
        tresult PLUGIN_API restartComponent(int32) override { return kResultOk; }
        tresult PLUGIN_API queryInterface(const TUID, void** obj) override { if (obj) *obj = nullptr; return kNoInterface; }
        uint32 PLUGIN_API addRef() override { return ++refs; }
        uint32 PLUGIN_API release() override { return --refs; }
        uint32 refs = 100;
    } handler;
    Handler* handlerPtr = nullptr;

    struct Frame final : Steinberg::IPlugFrame {
        Impl* owner = nullptr;
        tresult PLUGIN_API resizeView(Steinberg::IPlugView* v, Steinberg::ViewRect* newSize) override {
            if (newSize == nullptr) return kInvalidArgument;
            if (v && v->onSize(newSize) != kResultOk) return kResultFalse;
            if (owner->onResizeRequest) owner->onResizeRequest(newSize->getWidth(), newSize->getHeight());
            return kResultOk;
        }
        tresult PLUGIN_API queryInterface(const TUID, void** obj) override { if (obj) *obj = nullptr; return kNoInterface; }
        uint32 PLUGIN_API addRef() override { return ++refs; }
        uint32 PLUGIN_API release() override { return --refs; }
        uint32 refs = 100;
    } frame;

    std::vector<ParamInfo> params;
    std::vector<std::atomic<double>> paramCache;   // indexed like params
    std::atomic<bool> active { false };
    std::vector<float> silence;                     // input bus feed
    int ioInChannels = 0, ioOutChannels = 2;
    double sampleRate = 48000.0;
    int maxBlock = 512;
    bool editorOpen = false;
    std::string error;
    std::function<void(int, int)> onResizeRequest;

    void onEdit(Steinberg::Vst::ParamID id, double value) {
        const size_t wi = changesWriteIdx.load(std::memory_order_relaxed) % 2;
        auto& q = changes_[wi];
        q.queues.clear();
        ParamQueue pq;
        pq.id = id;
        int32 idx = 0;
        pq.addPoint(0, value, idx);
        q.queues.push_back(std::move(pq));
        changesWriteIdx.store((wi + 1) % 2, std::memory_order_release);
        if (controller) controller->setParamNormalized(id, value);
        for (size_t i = 0; i < params.size(); ++i)
            if (params[i].id == id) paramCache[i].store(value, std::memory_order_relaxed);
    }

    bool setupBuses() {
        if (!component || !processor) return false;
        const int32 numOut = component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput);
        const int32 numIn = component->getBusCount(Steinberg::Vst::kAudio, Steinberg::Vst::kInput);
        ioOutChannels = numOut > 0 ? 2 : 0;
        ioInChannels = numIn > 0 ? 2 : 0;

        Steinberg::Vst::SpeakerArrangement inArr = Steinberg::Vst::SpeakerArr::kStereo;
        Steinberg::Vst::SpeakerArrangement outArr = Steinberg::Vst::SpeakerArr::kStereo;
        if (numIn > 0 && numOut > 0) processor->setBusArrangements(&inArr, 1, &outArr, 1);
        else if (numOut > 0) processor->setBusArrangements(nullptr, 0, &outArr, 1);

        for (int32 i = 0; i < numIn; ++i) component->activateBus(Steinberg::Vst::kAudio, Steinberg::Vst::kInput, i, true);
        for (int32 i = 0; i < numOut; ++i) component->activateBus(Steinberg::Vst::kAudio, Steinberg::Vst::kOutput, i, true);
        const int32 numEventsIn = component->getBusCount(Steinberg::Vst::kEvent, Steinberg::Vst::kInput);
        for (int32 i = 0; i < numEventsIn; ++i)
            component->activateBus(Steinberg::Vst::kEvent, Steinberg::Vst::kInput, i, true);
        return true;
    }

    bool applySetup() {
        Steinberg::Vst::ProcessSetup setup {};
        setup.processMode = Steinberg::Vst::kRealtime;
        setup.symbolicSampleSize = Steinberg::Vst::kSample32;
        setup.maxSamplesPerBlock = maxBlock;
        setup.sampleRate = sampleRate;
        return processor->setupProcessing(setup) == kResultOk;
    }
};

Instance::Instance() : impl_(std::make_unique<Impl>()) {}
Instance::~Instance() { closeEditor(); }

std::string Instance::lastError() const { return impl_->error; }
const std::vector<ParamInfo>& Instance::params() const { return impl_->params; }
const PluginInfo& Instance::info() const { return impl_->info; }
bool Instance::hasEditor() const {
    auto& im = *impl_;
    if (!im.controller) return false;
    Steinberg::IPlugView* v = im.controller->createView(Steinberg::Vst::ViewType::kEditor);
    if (v == nullptr) return false;
    const bool ok = v->isPlatformTypeSupported(Steinberg::kPlatformTypeX11EmbedWindowID) == kResultOk;
    v->release();
    return ok;
}

std::unique_ptr<Instance> Instance::create(const PluginInfo& info, double sampleRate, int maxBlock,
                                           std::string& err) {
    auto inst = std::unique_ptr<Instance>(new Instance());
    auto& im = *inst->impl_;
    im.info = info;
    im.sampleRate = sampleRate;
    im.maxBlock = std::max(64, maxBlock);
    // Pre-allocate the VST3 event buffer once at startup so Instance::process
    // never reallocates in the audio callback (F3: RT allocation fix).
    im.events.events.reserve((size_t) std::max(im.maxBlock, 128));

    if (!im.module.open(info.binary, err)) return nullptr;

    TUID cid {};
    if (!stringToCid(info.cid, cid)) { err = "invalid class id"; return nullptr; }

    void* obj = nullptr;
    if (im.module.factory->createInstance(cid, Steinberg::Vst::IComponent::iid, &obj) != kResultOk || obj == nullptr) {
        err = "createInstance(IComponent) failed";
        return nullptr;
    }
    im.component.reset(static_cast<Steinberg::Vst::IComponent*>(obj));

    // Host application context is mandatory before initialize().
    im.hostApp = Ref<HostApplication>(new HostApplication());
    {
        Steinberg::PFactoryInfo fi {};
        im.module.factory->getFactoryInfo(&fi);
        im.info.vendor = fi.vendor;
    }
    Steinberg::Vst::IHostApplication* ha = im.hostApp.get();
    if (im.component->initialize(ha) != kResultOk) { err = "component.initialize failed"; return nullptr; }

    void* procObj = nullptr;
    if (im.component->queryInterface(Steinberg::Vst::IAudioProcessor::iid, &procObj) != kResultOk || procObj == nullptr) {
        err = "plugin has no IAudioProcessor";
        return nullptr;
    }
    im.processor.reset(static_cast<Steinberg::Vst::IAudioProcessor*>(procObj));

    // Controller: separate class or the component itself (single-component plugins).
    TUID controllerCid {};
    if (im.component->getControllerClassId(controllerCid) == kResultOk) {
        void* ctrlObj = nullptr;
        if (im.module.factory->createInstance(controllerCid, Steinberg::Vst::IEditController::iid, &ctrlObj) == kResultOk && ctrlObj) {
            im.controller.reset(static_cast<Steinberg::Vst::IEditController*>(ctrlObj));
        }
    }
    if (!im.controller) {
        void* ctrlObj = nullptr;
        if (im.component->queryInterface(Steinberg::Vst::IEditController::iid, &ctrlObj) == kResultOk && ctrlObj)
            im.controller.reset(static_cast<Steinberg::Vst::IEditController*>(ctrlObj));
    }
    if (im.controller && im.controller->initialize(ha) != kResultOk) {
        im.controller.reset();
    }

    if (im.controller) {
        im.handler.owner = &im;
        im.handlerPtr = &im.handler;
        im.frame.owner = &im;
        im.controller->setComponentHandler(&im.handler);
        // Connect component <-> controller (parameter/property sync).
        Steinberg::Vst::IConnectionPoint* cpComp = nullptr;
        Steinberg::Vst::IConnectionPoint* cpCtrl = nullptr;
        if (im.component->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**) &cpComp) == kResultOk)
            if (im.controller->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**) &cpCtrl) == kResultOk) {
                cpComp->connect(cpCtrl);
                cpCtrl->connect(cpComp);
            }
        if (cpComp) cpComp->release();
        if (cpCtrl) cpCtrl->release();
    }

    if (!im.setupBuses()) { err = "bus setup failed"; return nullptr; }
    if (!im.applySetup()) { err = "setupProcessing failed"; return nullptr; }

    im.component->setActive(true);
    im.processor->setProcessing(true);
    im.active.store(true);

    // Parameter list + cache.
    if (im.controller) {
        const int32 pc = im.controller->getParameterCount();
        im.params.reserve((size_t) std::max<int32>(pc, 0));
        for (int32 i = 0; i < pc; ++i) {
            Steinberg::Vst::ParameterInfo pi {};
            if (im.controller->getParameterInfo(i, pi) != kResultOk) continue;
            ParamInfo out;
            out.id = pi.id;
            out.title = utf16ToUtf8(pi.title);
            out.units = utf16ToUtf8(pi.units);
            out.def = pi.defaultNormalizedValue;
            out.stepCount = pi.stepCount;
            out.readOnly = (pi.flags & Steinberg::Vst::ParameterInfo::kIsReadOnly) != 0;
            im.params.push_back(std::move(out));
        }
        im.paramCache = std::vector<std::atomic<double>>(im.params.size());
        for (size_t i = 0; i < im.params.size(); ++i) {
            im.paramCache[i].store(im.controller->getParamNormalized(im.params[i].id),
                                   std::memory_order_relaxed);
        }
    }

    im.silence.assign((size_t) std::max(im.maxBlock, 512) * 2, 0.0f);
    return inst;
}

bool Instance::process(float* l, float* r, int n, const Event* eventsIn, int numEvents) {
    auto& im = *impl_;
    if (!im.processor || !im.active.load()) return false;
    if (n <= 0 || n > im.maxBlock) return false;

    im.events.events.clear();
    // Capacity pre-reserved in Instance::create(); no reserve() here to avoid
    // RT heap allocation. Cap event count at capacity for determinism.
    const int evCap = (int) im.events.events.capacity();
    int evCount = numEvents;
    if (evCount > evCap) evCount = evCap;
    for (int i = 0; i < evCount; ++i) {
        const Event& e = eventsIn[i];
        Steinberg::Vst::Event ev {};
        ev.busIndex = 0;
        ev.sampleOffset = std::clamp(e.sampleOffset, 0, n - 1);
        if (e.type == 0) {
            ev.type = Steinberg::Vst::Event::kNoteOnEvent;
            ev.noteOn.channel = e.channel;
            ev.noteOn.pitch = e.note;
            ev.noteOn.velocity = std::clamp(e.velocity, 0.0f, 1.0f);
            ev.noteOn.noteId = -1;
            ev.noteOn.length = 0;
            ev.noteOn.tuning = 0.0f;
        } else if (e.type == 1) {
            ev.type = Steinberg::Vst::Event::kNoteOffEvent;
            ev.noteOff.channel = e.channel;
            ev.noteOff.pitch = e.note;
            ev.noteOff.velocity = std::clamp(e.velocity, 0.0f, 1.0f);
            ev.noteOff.noteId = -1;
            ev.noteOff.tuning = 0.0f;
        } else {
            continue;
        }
        im.events.events.push_back(ev);
    }

    // Lock-free SPSC: consume UI-committed param changes (UI = producer,
    // audio = consumer). No mutex in the RT path.
    Steinberg::Vst::IParameterChanges* paramChanges = nullptr;
    const size_t ri = im.changesReadIdx.load(std::memory_order_relaxed) % 2;
    if (im.changesWriteIdx.load(std::memory_order_acquire) != ri) {
        paramChanges = &im.changes_[ri];
        im.changesReadIdx.store((ri + 1) % 2, std::memory_order_release);
    }

    Steinberg::Vst::ProcessData data {};
    data.processMode = Steinberg::Vst::kRealtime;
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    data.numSamples = n;
    data.numInputs = 0;
    data.numOutputs = 1;
    data.inputEvents = &im.events;
    data.inputParameterChanges = paramChanges;

    Steinberg::Vst::AudioBusBuffers out {};
    out.numChannels = 2;
    out.silenceFlags = 0;
    float* outs[2] = { l, r };
    out.channelBuffers32 = outs;
    data.outputs = &out;

    // NOTE: always describe an input bus, even for a pure instrument. JUCE's
    // VST3 wrapper copies from inputs[0] whenever the plugin declared an
    // input bus (NEURON-X does), regardless of silenceFlags. Passing null
    // inputs[0] makes processAudio() memcpy from address 0 -> SIGSEGV.
    Steinberg::Vst::AudioBusBuffers in {};
    in.numChannels = 2;
    in.silenceFlags = 3;   // both channels silent
    float* ins[2] = { im.silence.data(), im.silence.data() + im.maxBlock };
    in.channelBuffers32 = ins;
    data.inputs = &in;
    data.numInputs = 1;

    Steinberg::Vst::ProcessContext ctx {};
    ctx.state = Steinberg::Vst::ProcessContext::kPlaying;
    ctx.sampleRate = im.sampleRate;
    ctx.projectTimeSamples = 0;
    ctx.tempo = 130.0;
    ctx.timeSigNumerator = 4;
    ctx.timeSigDenominator = 4;
    data.processContext = &ctx;

    const tresult res = im.processor->process(data);
    return res == kResultOk || res == kResultTrue;
}

void Instance::setParam(uint32_t id, double normalized) {
    auto& im = *impl_;
    if (!im.controller) return;
    const double v = std::clamp(normalized, 0.0, 1.0);
    im.controller->setParamNormalized(id, v);
    const size_t wi = im.changesWriteIdx.load(std::memory_order_relaxed) % 2;
    auto& q = im.changes_[wi];
    q.queues.clear();
    ParamQueue pq;
    pq.id = id;
    int32 idx = 0;
    pq.addPoint(0, v, idx);
    q.queues.push_back(std::move(pq));
    im.changesWriteIdx.store((wi + 1) % 2, std::memory_order_release);
    for (size_t i = 0; i < im.params.size(); ++i)
        if (im.params[i].id == id) im.paramCache[i].store(v, std::memory_order_relaxed);
}

double Instance::getParam(uint32_t id) const {
    auto& im = *impl_;
    for (size_t i = 0; i < im.params.size(); ++i)
        if (im.params[i].id == id) return im.paramCache[i].load(std::memory_order_relaxed);
    if (im.controller) return im.controller->getParamNormalized(id);
    return 0.0;
}

void Instance::refreshParams() {
    auto& im = *impl_;
    if (!im.controller) return;
    const int32 pc = im.controller->getParameterCount();
    im.params.clear();
    for (int32 i = 0; i < pc; ++i) {
        Steinberg::Vst::ParameterInfo pi {};
        if (im.controller->getParameterInfo(i, pi) != kResultOk) continue;
        ParamInfo out;
        out.id = pi.id;
        out.title = utf16ToUtf8(pi.title);
        out.units = utf16ToUtf8(pi.units);
        out.def = pi.defaultNormalizedValue;
        out.stepCount = pi.stepCount;
        out.readOnly = (pi.flags & Steinberg::Vst::ParameterInfo::kIsReadOnly) != 0;
        im.params.push_back(std::move(out));
    }
    im.paramCache = std::vector<std::atomic<double>>(im.params.size());
    for (size_t i = 0; i < im.params.size(); ++i)
        im.paramCache[i].store(im.controller->getParamNormalized(im.params[i].id));
}

bool Instance::editorSize(int& w, int& h) const {
    auto& im = *impl_;
    if (!im.controller) return false;
    Steinberg::IPlugView* v = im.controller->createView(Steinberg::Vst::ViewType::kEditor);
    if (v == nullptr) return false;
    Steinberg::ViewRect r {};
    const bool ok = v->getSize(&r) == kResultOk;
    if (ok) { w = r.getWidth(); h = r.getHeight(); }
    v->release();
    return ok;
}

bool Instance::openEditor(void* x11Window, std::string& err) {
    auto& im = *impl_;
    if (!im.controller) { err = "no edit controller"; return false; }
    closeEditor();

    Steinberg::IPlugView* v = im.controller->createView(Steinberg::Vst::ViewType::kEditor);
    if (v == nullptr) { err = "plugin has no editor view"; return false; }
    im.view.reset(v);
    if (im.view->isPlatformTypeSupported(Steinberg::kPlatformTypeX11EmbedWindowID) != kResultOk) {
        err = "plugin does not support X11 embedded UI";
        im.view.reset();
        return false;
    }
    im.view->setFrame(&im.frame);
    const tresult res = im.view->attached(x11Window, Steinberg::kPlatformTypeX11EmbedWindowID);
    if (res != kResultOk) {
        err = "IPlugView::attached failed";
        im.view.reset();
        return false;
    }
    im.editorOpen = true;
    return true;
}

void Instance::closeEditor() {
    auto& im = *impl_;
    if (im.view) {
        im.view->removed();
        im.view->setFrame(nullptr);
        im.view.reset();
    }
    im.editorOpen = false;
}

void Instance::updateEditorSize(int w, int h) {
    auto& im = *impl_;
    if (!im.view) return;
    Steinberg::ViewRect r(0, 0, w, h);
    im.view->onSize(&r);
}

bool Instance::saveState(std::vector<uint8_t>& out) {
    auto& im = *impl_;
    if (!im.component) return false;
    MemStream* stream = new MemStream();
    const tresult res = im.component->getState(stream);
    if (res == kResultOk) out = stream->data_;
    stream->release();
    return res == kResultOk;
}

bool Instance::loadState(const std::vector<uint8_t>& in) {
    auto& im = *impl_;
    if (!im.component) return false;
    MemStream* stream = new MemStream();
    stream->data_ = in;
    stream->pos_ = 0;
    const tresult res = im.component->setState(stream);
    if (res == kResultOk && im.controller) {
        stream->pos_ = 0;
        im.controller->setComponentState(stream);
    }
    stream->release();
    return res == kResultOk;
}

} // namespace axon::vst3
