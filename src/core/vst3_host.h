#pragma once
// AXON — minimal but real VST3 host: bundle scanning, component/controller
// instantiation, stereo processing with MIDI + parameter automation, editor
// embedding into a native X11 window, and full state save/load.
//
// Deliberately no JUCE, no SDK "hosting" helpers: the module is loaded with
// dlopen, the factory is queried through IPluginFactory, and every host-side
// interface (IComponentHandler, IHostApplication, IPlugFrame, IEventList,
// IParameterChanges, IParamValueQueue, IBStream) is implemented here.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace axon::vst3 {

struct Event {
    int32_t sampleOffset = 0;
    uint16_t type = 0;      // 0 = note on, 1 = note off, 2 = cc
    uint8_t channel = 0;
    uint8_t note = 60;
    float velocity = 1.0f;
    uint8_t cc = 0;
    uint8_t ccValue = 0;
};

struct ParamInfo {
    uint32_t id = 0;
    std::string title;
    std::string units;
    double def = 0.0;
    int32_t stepCount = 0;
    bool readOnly = false;
};

struct PluginInfo {
    std::string bundle;        // .vst3 bundle/dir/file
    std::string binary;        // resolved shared object
    std::string name;
    std::string vendor;
    std::string category;
    std::string subCategories;
    std::string cid;           // 32 hex chars
    bool isInstrument = false;
};

// Scans one .vst3 bundle (dir or file). Returns one entry per audio class.
std::vector<PluginInfo> scanBundle(const std::string& path);

// Recursively scans a directory tree for .vst3 bundles.
std::vector<PluginInfo> scanPath(const std::string& root);

// Standard VST3 locations + $AXON_VST3_PATH / $VST3_PATH.
std::vector<PluginInfo> scanRoots();

class Instance {
public:
    static std::unique_ptr<Instance> create(const PluginInfo& info, double sampleRate,
                                            int maxBlock, std::string& err);
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    // Renders n frames additively into l/r (plugin output is summed).
    bool process(float* l, float* r, int n, const Event* events, int numEvents);

    void   setParam(uint32_t id, double normalized);
    double getParam(uint32_t id) const;
    void   refreshParams();
    const std::vector<ParamInfo>& params() const;
    const PluginInfo& info() const;

    bool hasEditor() const;
    bool editorSize(int& w, int& h) const;
    bool openEditor(void* x11Window, std::string& err);
    void closeEditor();
    void updateEditorSize(int w, int h);

    bool saveState(std::vector<uint8_t>& out);
    bool loadState(const std::vector<uint8_t>& in);

    std::string lastError() const;

    // Called from the host when the plugin asks for a window resize.
    std::function<void(int, int)> onResizeRequest;

private:
    Instance();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace axon::vst3
