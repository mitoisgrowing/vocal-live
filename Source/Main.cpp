#include <JuceHeader.h>
#include "Engine.h"

using namespace juce;

// Minimal Win32 prototypes (windows.h clashes with juce names like Rectangle).
extern "C" __declspec (dllimport) long __stdcall DwmSetWindowAttribute (void*, unsigned long, const void*, unsigned long);

static File appDir()   { return File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("VocalLive"); }
static File uiDir()    { return File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("ui"); }
bool vlCaptureScreen (int x, int y, int w, int h, std::vector<uint32_t>& out);  // WinCapture.cpp
static File snapsDir() { return appDir().getChildFile ("snaps"); }
static File shotsDir() { return File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("Rummage").getChildFile ("shots"); }
static File pluginCacheFile() { return appDir().getChildFile ("plugins.xml"); }

// JUCE may describe a VST3 bundle by the path of its inner binary.
static File vst3Bundle (File file)
{
    auto bundle = file;
    for (auto parent = file.getParentDirectory(); parent != file; parent = file.getParentDirectory())
    {
        if (parent.hasFileExtension ("vst3")) bundle = parent;
        file = parent;
    }
    return bundle;
}

static String scanStamp (const File& bundle)
{
    auto stamp = [] (const File& f) { return String (f.getLastModificationTime().toMilliseconds()) + ":" + String (f.getSize()); };
    if (! bundle.isDirectory()) return stamp (bundle);
    auto modules = bundle.findChildFiles (File::findFiles, true, "*.vst3");
    std::sort (modules.begin(), modules.end());
    String result = stamp (bundle.getChildFile ("Contents/Resources/moduleinfo.json"));
    for (const auto& module : modules)
        result += "|" + module.getRelativePathFrom (bundle) + ":" + stamp (module);
    return result;
}

static var obj (std::initializer_list<std::pair<const char*, var>> kv)
{
    auto* o = new DynamicObject();
    for (auto& [k, v] : kv) o->setProperty (k, v);
    return var (o);
}

//==============================================================================
// Child-process scan: `VOCAL LIVE --scan <plugin path> <out xml>`. A crashing plugin only kills this process.
static int runScanChild (const StringArray& args)
{
    const int i = args.indexOf ("--scan");
    if (i < 0 || args.size() < i + 3) return 2;
    VST3PluginFormat fmt;
    OwnedArray<PluginDescription> found;
    fmt.findAllTypesForFile (found, args[i + 1]);
    XmlElement root ("FOUND");
    for (auto* d : found) root.addChildElement (d->createXml().release());
    return root.writeTo (File (args[i + 2])) ? 0 : 3;
}

//==============================================================================
// Patcher engine: an AudioProcessorGraph the user edits as nodes + stereo cables.
// Fixed nodes: Micro (hardware in) and Salida (monitor + Discord). Inputs that receive several cables are summed.
class Host final : private ChangeListener, private Timer, private Thread
{
public:
    std::function<void (const Identifier&, const var&)> emit;
    std::function<void (uint32, AudioProcessor*)> onOpenEditor;  // MainComponent docks the plugin UI inside its node
    std::function<void (AudioProcessor*)> onNodeGone;            // close its editor before the processor dies

    Host() : Thread ("scanner")
    {
        appDir().createDirectory();
        PropertiesFile::Options o; o.applicationName = "VocalLive"; o.filenameSuffix = ".settings";
        o.folderName = "VocalLive"; o.osxLibrarySubFolder = "Application Support";
        props = std::make_unique<PropertiesFile> (o);

        formats.addFormat (new VST3PluginFormat());  // JUCE 8.0.4 takes ownership of a raw pointer
        if (auto xml = parseXML (pluginCacheFile()); xml && xml->hasTagName ("KNOWNPLUGINS"))
        {
            known.recreateFromXml (*xml);
            for (auto* entry : xml->getChildWithTagNameIterator ("SCANNED"))
                scanStamps[entry->getStringAttribute ("path")] = entry->getStringAttribute ("stamp");
        }

        input  = graph.addNode (std::make_unique<AudioProcessorGraph::AudioGraphIOProcessor> (AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode));
        output = graph.addNode (std::make_unique<AudioProcessorGraph::AudioGraphIOProcessor> (AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode));
        micNode = graph.addNode (std::make_unique<MicNode>());
        tapNode = graph.addNode (std::make_unique<TapNode>());
        info[micNode->nodeID.uid] = { "mic", {}, 80, 220 };
        info[tapNode->nodeID.uid] = { "out", {}, 980, 220 };
        mic().channel = props->getIntValue ("inputChannel", 0);
        mic().gain = (float) props->getDoubleValue ("inputGain", 1.0);
        tap().gain = (float) props->getDoubleValue ("outputGain", 1.0);
        tap().monitor = props->getBoolValue ("monitor", true);
        tap().discord = &discord;

        openMainDevice();
        player.setProcessor (&graph);
        devices.addAudioCallback (&player);
        devices.addChangeListener (this);

        discordDevices.initialiseWithDefaultDevices (0, 2);
        discordDevices.setCurrentAudioDeviceType ("Windows Audio", true);
        setDiscordDevice (props->getValue ("discordDevice", findVirtualMic()));
        discordDevices.addAudioCallback (&discord);

        if (auto xml = props->getXmlValue ("patch")) loadPatch (*xml);
        else if (auto old = props->getXmlValue ("chain")) loadOldChain (*old);  // v0.1 linear chain
        else link (micNode, tapNode);
        wireFixed();
        startTimerHz (30);
        startThread();  // discover new or changed files without loading cached modules
    }

    ~Host() override
    {
        stopThread (5000);
        scanCallbacks.reset();
        stopTimer();
        saveAll();
        devices.removeAudioCallback (&player);
        discordDevices.removeAudioCallback (&discord);
        player.setProcessor (nullptr);
    }

    //==========================================================================
    void command (const var& c)
    {
        const String t = c["type"];
        auto node = [&] (const char* k) { return graph.getNodeForId (AudioProcessorGraph::NodeID ((uint32) (int) c[k])); };
        if      (t == "getState")      { sendState(); return; }
        else if (t == "setDevice")     setDevice (c);
        else if (t == "setDiscord")    setDiscordDevice (c["name"]);
        else if (t == "inputChannel")  mic().channel = (int) c["value"];
        else if (t == "inputGain")     { mic().gain = dbToGain (c["db"]); queueSave(); return; }   // continuous: no state echo
        else if (t == "outputGain")    { tap().gain = dbToGain (c["db"]); queueSave(); return; }
        else if (t == "nodeGain")      { if (auto* g = gainOf (node ("node"))) g->gain = dbToGain (c["db"]); queueSave(); return; }
        else if (t == "musicLoad")     { chooseMusic (node ("node")); return; }
        else if (t == "musicPlay")     { if (auto* m = musicOf (node ("node"))) m->play ((bool) c["value"]); }
        else if (t == "musicLoop")     { if (auto* m = musicOf (node ("node"))) m->setLoop ((bool) c["value"]); }
        else if (t == "musicSeek")     { if (auto* m = musicOf (node ("node"))) m->seek ((double) c["value"]); return; }
        else if (t == "record")        toggleRecording ((bool) c["value"]);
        else if (t == "monitor")       tap().monitor = (bool) c["value"];
        else if (t == "scan")          { if (! isThreadRunning()) startThread(); return; }
        else if (t == "addNode")       userStep ([&] { addNode (c); });
        else if (t == "removeNode")    userStep ([&] { uRemove (node ("node"), true); });
        else if (t == "moveNode")      { userStep ([&] { uMove (node ("node"), c["x"], c["y"]); }); queueSave(); return; }
        else if (t == "link")          userStep ([&] { if (! uLink (node ("src"), node ("dst"), (int) c["port"]) && emit) emit ("toast", "Esa conexión crearía un bucle"); });
        else if (t == "unlink")        userStep ([&] { uUnlink (node ("src"), node ("dst"), c.hasProperty ("port") ? (int) c["port"] : -1); });
        else if (t == "undo")          replay (undoStack, redoStack);
        else if (t == "redo")          replay (redoStack, undoStack);
        else if (t == "duck")
        {
            if (auto* d = duckOf (node ("node")))
            {
                const String k = c["key"]; const float v = (float) (double) c["value"];
                if (k == "amount") d->amountDb = v; else if (k == "threshold") d->thresholdDb = v; else if (k == "release") d->releaseMs = v;
            }
            queueSave();
            return;
        }
        else if (t == "bypass")        userStep ([&] { uBypass (node ("node"), (bool) c["value"]); });
        else if (t == "openEditor")    openEditor (node ("node"));
        else if (t == "savePreset")    savePreset (c["name"]);
        else if (t == "loadPreset")    userStep ([&] { record (obj ({ { "op", "patch" }, { "xml", patchXml()->toString() } })); loadPreset (c["name"]); });
        else if (t == "unblacklist")
        {
            {
                const ScopedLock lock (cacheLock);
                for (const auto& file : known.getBlacklistedFiles()) scanStamps.erase (file);
                known.clearBlacklistedFiles();
                if (! saveKnown() && emit) emit ("toast", "No se pudo guardar la biblioteca VST3");
            }
            sendState();
            return;
        }
        saveAll();
        sendState();
    }

    void saveEditorState() { saveAll(); }

    void sendState()
    {
        if (! emit) return;
        auto* dev = devices.getCurrentAudioDevice();
        auto setup = devices.getAudioDeviceSetup();
        Array<var> types, outs, rates, bufs, inChans, nodes, links, plugs, presets, discordOuts, shots;
        for (auto* t : devices.getAvailableDeviceTypes()) types.add (t->getTypeName());
        if (auto* t = devices.getCurrentDeviceTypeObject()) for (auto& s : t->getDeviceNames (false)) outs.add (s);
        double latencyMs = 0;
        if (dev)
        {
            for (auto r : dev->getAvailableSampleRates()) rates.add (r);
            for (auto b : dev->getAvailableBufferSizes()) bufs.add (b);
            for (auto& s : dev->getInputChannelNames()) inChans.add (s);
            latencyMs = 1000.0 * (dev->getInputLatencyInSamples() + dev->getOutputLatencyInSamples() + dev->getCurrentBufferSizeSamples())
                        / dev->getCurrentSampleRate();
        }
        for (auto& [uid, i] : info)
        {
            auto n = graph.getNodeForId (AudioProcessorGraph::NodeID (uid));
            if (! n) continue;
            auto* g = gainOf (n);
            auto* m = musicOf (n);
            const String name = i.kind == "plugin" ? i.desc.name + (i.missing ? " (no disponible)" : "") : i.kind == "gain" ? String ("Ganancia") : i.kind == "duck" ? String ("Ducker") : i.kind == "music" ? String (CharPointer_UTF8 ("M\xc3\xbasica"))
                              : i.kind == "mic" ? String ("Micro") : String ("Salida");
            nodes.add (obj ({ { "id", (int) uid }, { "kind", i.kind }, { "x", i.x }, { "y", i.y }, { "name", name },
                              { "vendor", i.desc.manufacturerName }, { "bypass", n->isBypassed() },
                              { "hasEditor", i.kind == "plugin" && ! i.missing }, { "gainDb", g ? Decibels::gainToDecibels (g->gain.load()) : 0.0f },
                              { "file", m ? m->file.getFileNameWithoutExtension() : String() },
                              { "playing", m != nullptr && m->playing() }, { "loop", m != nullptr && m->loop.load() },
                              { "sc", hasSidechain (n) }, { "snap", snapUrl (uid) },
                              { "duck", duckState (n) } }));
        }
        for (auto& [a, b, port] : userLinks()) links.add (obj ({ { "src", (int) a }, { "dst", (int) b }, { "port", port } }));
        for (auto& d : known.getTypes())
            plugs.add (obj ({ { "id", d.createIdentifierString() }, { "name", d.name }, { "vendor", d.manufacturerName },
                              { "category", d.category }, { "instrument", d.isInstrument } }));
        for (auto& f : presetDir().findChildFiles (File::findFiles, false, "*.xml")) presets.add (f.getFileNameWithoutExtension());
        if (auto* t = discordDevices.getCurrentDeviceTypeObject()) for (auto& s : t->getDeviceNames (false)) discordOuts.add (s);
        for (auto& f : shotsDir().findChildFiles (File::findFiles, false, "p*.jpg")) shots.add (f.getFileNameWithoutExtension());

        int blacklisted = 0;
        {
            const ScopedLock lock (cacheLock);
            blacklisted = known.getBlacklistedFiles().size();
        }
        emit ("state", obj ({
            { "deviceType", devices.getCurrentAudioDeviceType() }, { "types", types }, { "outputs", outs },
            { "output", setup.outputDeviceName },
            { "rate", dev ? dev->getCurrentSampleRate() : 0.0 }, { "buffer", dev ? dev->getCurrentBufferSizeSamples() : 0 },
            { "rates", rates }, { "buffers", bufs }, { "inputChannels", inChans }, { "latencyMs", latencyMs },
            { "deviceError", lastDeviceError },
            { "inputChannel", mic().channel.load() }, { "inputGainDb", Decibels::gainToDecibels (mic().gain.load()) },
            { "outputGainDb", Decibels::gainToDecibels (tap().gain.load()) }, { "monitor", tap().monitor.load() },
            { "discordOutputs", discordOuts }, { "discordDevice", discordDevices.getAudioDeviceSetup().outputDeviceName },
            { "nodes", nodes }, { "links", links }, { "plugins", plugs }, { "presets", presets }, { "shots", shots },
            { "blacklisted", blacklisted }, { "recording", tap().isRecording() } }));
    }

private:
    struct Info
    {
        String kind;
        PluginDescription desc;
        double x = 0, y = 0;
        bool missing = false;
        MemoryBlock savedState;
    };
    using NodePtr = AudioProcessorGraph::Node::Ptr;

    AudioDeviceManager devices, discordDevices;
    AudioProcessorGraph graph;
    AudioProcessorPlayer player;
    AudioPluginFormatManager formats;
    KnownPluginList known;
    CriticalSection cacheLock;
    std::map<String, String> scanStamps;
    std::shared_ptr<int> scanCallbacks = std::make_shared<int> (0);
    DiscordOut discord;
    std::unique_ptr<PropertiesFile> props;
    NodePtr input, output, micNode, tapNode;
    std::map<uint32, Info> info;  // every user-visible node, keyed by graph uid
    String lastDeviceError;

    static float dbToGain (const var& db) { return (float) Decibels::decibelsToGain ((double) db, -60.0); }
    MicNode& mic() { return *static_cast<MicNode*> (micNode->getProcessor()); }
    TapNode& tap() { return *static_cast<TapNode*> (tapNode->getProcessor()); }
    HasGain* gainOf (const NodePtr& n) { return n ? dynamic_cast<HasGain*> (n->getProcessor()) : nullptr; }
    MusicNode* musicOf (const NodePtr& n) { return n ? dynamic_cast<MusicNode*> (n->getProcessor()) : nullptr; }
    DuckNode* duckOf (const NodePtr& n) { return n ? dynamic_cast<DuckNode*> (n->getProcessor()) : nullptr; }
    // A second stereo input pair = a sidechain bus (enableAllBuses turned it on for plugins that have one).
    bool hasSidechain (const NodePtr& n) { return n && info.count (n->nodeID.uid) && ! isFixed (n) && n->getProcessor()->getTotalNumInputChannels() >= 4; }
    var duckState (const NodePtr& n)
    {
        auto* d = duckOf (n);
        if (! d) return {};
        return obj ({ { "amount", d->amountDb.load() }, { "threshold", d->thresholdDb.load() }, { "release", d->releaseMs.load() } });
    }

public:
    // Snapshot of a plugin's UI, shown in its node while closed. One per plugin type, survives restarts.
    File snapFile (uint32 uid)
    {
        auto it = info.find (uid);
        if (it == info.end() || it->second.kind != "plugin") return {};
        const auto& desc = it->second.desc;
        auto key = desc.createIdentifierString();
        // Pre-fix WaveShell previews may show the UI of a different plugin.
        if (File (desc.fileOrIdentifier).getFileName().startsWithIgnoreCase ("WaveShell")) key += "-class-cid";
        return snapsDir().getChildFile ("s" + String::toHexString (key.hashCode64()) + ".jpg");
    }
    void snapTaken() { sendState(); }
    String nodeName (uint32 uid) { auto it = info.find (uid); return it != info.end() ? it->second.desc.name : String(); }
private:
    String snapUrl (uint32 uid)
    {
        auto f = snapFile (uid);
        return f.existsAsFile() ? "snaps/" + f.getFileName() + "?v=" + String (f.getLastModificationTime().toMilliseconds()) : String();
    }
    std::map<uint32, NodePtr> meters;  // user node uid -> its hidden MeterSink
    std::unique_ptr<FileChooser> chooser;
    Time recStart;
    File lastRec;
    static File presetDir() { auto d = appDir().getChildFile ("Presets"); d.createDirectory(); return d; }
    bool isFixed (const NodePtr& n) const { return n == micNode || n == tapNode || n == input || n == output; }

    //==========================================================================
    void openMainDevice()
    {
        auto saved = props->getXmlValue ("audioDevice");
        lastDeviceError = devices.initialise (2, 2, saved.get(), true);
        if (saved == nullptr)  // first run: prefer the Focusrite over ASIO at 48 kHz / 128
        {
            devices.setCurrentAudioDeviceType ("ASIO", true);
            if (auto* t = devices.getCurrentDeviceTypeObject())
            {
                auto setup = devices.getAudioDeviceSetup();
                for (auto& n : t->getDeviceNames()) if (n.containsIgnoreCase ("Focusrite")) setup.inputDeviceName = setup.outputDeviceName = n;
                setup.sampleRate = 48000; setup.bufferSize = 128;
                setup.useDefaultInputChannels = setup.useDefaultOutputChannels = true;
                lastDeviceError = devices.setAudioDeviceSetup (setup, true);
            }
        }
    }

    void setDevice (const var& c)
    {
        if (c.hasProperty ("deviceType") && c["deviceType"].toString() != devices.getCurrentAudioDeviceType())
            devices.setCurrentAudioDeviceType (c["deviceType"], true);
        auto setup = devices.getAudioDeviceSetup();
        if (c.hasProperty ("output")) setup.outputDeviceName = c["output"];
        setup.inputDeviceName = setup.outputDeviceName;  // one interface for in + out
        if (c.hasProperty ("rate"))   setup.sampleRate = c["rate"];
        if (c.hasProperty ("buffer")) setup.bufferSize = c["buffer"];
        setup.useDefaultInputChannels = setup.useDefaultOutputChannels = true;
        lastDeviceError = devices.setAudioDeviceSetup (setup, true);
    }

    String findVirtualMic()
    {
        if (auto* t = discordDevices.getCurrentDeviceTypeObject())
            for (auto key : { "CABLE Input", "Voicemeeter Input", "Voicemeeter" })  // VB-Cable needs no app running
                for (auto& n : t->getDeviceNames (false)) if (n.containsIgnoreCase (key)) return n;
        return {};
    }

    void setDiscordDevice (const String& name)
    {
        auto setup = discordDevices.getAudioDeviceSetup();
        setup.inputDeviceName = {};
        setup.outputDeviceName = name;
        setup.sampleRate = 48000;
        setup.useDefaultOutputChannels = true;
        discordDevices.setAudioDeviceSetup (setup, true);
    }

    void changeListenerCallback (ChangeBroadcaster*) override  // main device changed: hardware channel counts may differ
    {
        if (auto* d = devices.getCurrentAudioDevice()) discord.srcRate = d->getCurrentSampleRate();
        wireFixed();
        saveAll();
        sendState();
    }

    //==========================================================================
    // Stereo cable a -> b, adapting mono ends. Returns false if nothing could be connected (e.g. a loop).
    // port 0 = main input (channels 0-1), port 1 = sidechain (channels 2-3).
    bool link (const NodePtr& a, const NodePtr& b, int port = 0)
    {
        if (! a || ! b || a == b) return false;
        const int outs = a->getProcessor()->getTotalNumOutputChannels(), ins = b->getProcessor()->getTotalNumInputChannels();
        const int off = jlimit (0, 1, port) * 2;
        bool any = false;
        for (int c = 0; outs > 0 && c < 2 && off + c < ins; ++c)
            any |= graph.addConnection ({ { a->nodeID, jmin (c, outs - 1) }, { b->nodeID, off + c } });
        return any;
    }

    void unlink (const NodePtr& a, const NodePtr& b, int port = -1)  // -1 = every cable between them
    {
        if (! a || ! b) return;
        for (auto& c : graph.getConnections())
            if (c.source.nodeID == a->nodeID && c.destination.nodeID == b->nodeID
                && (port < 0 || (c.destination.channelIndex >= 2) == (port == 1)))
                graph.removeConnection (c);
    }

    // Hidden plumbing: hardware in -> Micro, Salida -> hardware out.
    void wireFixed()
    {
        for (auto& c : graph.getConnections())
            if (c.source.nodeID == input->nodeID || c.destination.nodeID == output->nodeID) graph.removeConnection (c);
        const int hwIn = input->getProcessor()->getTotalNumOutputChannels();
        for (int c = 0; c < jmin (2, hwIn); ++c) graph.addConnection ({ { input->nodeID, c }, { micNode->nodeID, c } });
        link (tapNode, output);
        for (auto& [uid, i] : info)  // one meter per user node (mic and out have their own)
        {
            auto n = graph.getNodeForId (AudioProcessorGraph::NodeID (uid));
            if (! n || isFixed (n)) continue;
            auto& m = meters[uid];
            if (! m) m = graph.addNode (std::make_unique<MeterSink>());
            if (! graph.isConnected (n->nodeID, m->nodeID)) link (n, m);
        }
    }

    void dropMeter (uint32 uid)
    {
        if (auto it = meters.find (uid); it != meters.end()) { graph.removeNode (it->second->nodeID); meters.erase (it); }
    }

    std::vector<std::tuple<uint32, uint32, int>> userLinks()
    {
        std::set<std::tuple<uint32, uint32, int>> s;
        for (auto& c : graph.getConnections())
            if (info.count (c.source.nodeID.uid) && info.count (c.destination.nodeID.uid))
                s.insert ({ c.source.nodeID.uid, c.destination.nodeID.uid, c.destination.channelIndex >= 2 ? 1 : 0 });
        return { s.begin(), s.end() };
    }

    void addNode (const var& c)
    {
        NodePtr n;
        const String kind = c["kind"];
        if (kind == "gain" || kind == "music" || kind == "duck")
        {
            const bool music = kind == "music";
            n = music ? graph.addNode (std::make_unique<MusicNode>())
              : kind == "duck" ? graph.addNode (std::make_unique<DuckNode>()) : graph.addNode (std::make_unique<GainNode>());
            info[n->nodeID.uid] = { kind, {}, c["x"], c["y"] };
            record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
            if (music) { gainOf (n)->gain = 0.5f; uLink (n, tapNode, 0); MessageManager::callAsync ([this, n] { chooseMusic (n); }); }
        }
        else
            for (auto& d : known.getTypes())
                if (d.createIdentifierString() == c["id"].toString())
                {
                    n = insertPlugin (d, nullptr, false, c["x"], c["y"]);
                    if (n) record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
                    break;
                }
        if (n) wireFixed();
        // dropped onto a cable: splice it in
        if (n && c.hasProperty ("splice"))
        {
            auto a = graph.getNodeForId (AudioProcessorGraph::NodeID ((uint32) (int) c["splice"]["src"]));
            auto b = graph.getNodeForId (AudioProcessorGraph::NodeID ((uint32) (int) c["splice"]["dst"]));
            const int port = (int) c["splice"]["port"];
            uUnlink (a, b, port); uLink (a, n, 0); uLink (n, b, port);
        }
    }

    NodePtr insertPlugin (const PluginDescription& d, const MemoryBlock* state, bool bypass, double x, double y)
    {
        String err;
        auto* dev = devices.getCurrentAudioDevice();
        auto inst = formats.createPluginInstance (d, dev ? dev->getCurrentSampleRate() : 48000.0,
                                                  dev ? dev->getCurrentBufferSizeSamples() : 512, err);
        if (inst == nullptr) { if (emit) emit ("toast", "No se pudo cargar " + d.name + ": " + err); return nullptr; }
        inst->enableAllBuses();
        if (state && state->getSize() > 0) inst->setStateInformation (state->getData(), (int) state->getSize());
        auto n = graph.addNode (std::move (inst));
        n->setBypassed (bypass);
        info[n->nodeID.uid] = { "plugin", d, x, y };
        return n;
    }

    void removeNode (const NodePtr& n)
    {
        if (! n || isFixed (n)) return;
        if (onNodeGone) onNodeGone (n->getProcessor());
        info.erase (n->nodeID.uid);
        dropMeter (n->nodeID.uid);
        graph.removeNode (n->nodeID);
    }

    void chooseMusic (NodePtr n)
    {
        if (! musicOf (n)) return;
        chooser = std::make_unique<FileChooser> (CharPointer_UTF8 ("Elige la m\xc3\xbasica de fondo"), File::getSpecialLocation (File::userMusicDirectory),
                                                 "*.mp3;*.wav;*.flac;*.ogg;*.aif;*.aiff");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles, [this, n] (const FileChooser& fc)
        {
            auto* m = musicOf (n);
            if (! m || fc.getResult() == File() || info.count (n->nodeID.uid) == 0) return;
            if (m->load (fc.getResult())) m->play (true);
            else if (emit) emit ("toast", "No se pudo abrir " + fc.getResult().getFileName());
            saveAll();
            sendState();
        });
    }

    void toggleRecording (bool on)
    {
        if (! on)
        {
            tap().stopRecording();
            if (emit && lastRec.existsAsFile()) emit ("toast", String (CharPointer_UTF8 ("Grabaci\xc3\xb3n guardada en M\xc3\xbasica\\VOCAL LIVE")));
            return;
        }
        auto* dev = devices.getCurrentAudioDevice();
        lastRec = File::getSpecialLocation (File::userMusicDirectory).getChildFile ("VOCAL LIVE")
                      .getChildFile ("Sesion " + Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S") + ".wav");
        if (dev && tap().startRecording (lastRec, dev->getCurrentSampleRate())) recStart = Time::getCurrentTime();
        else if (emit) emit ("toast", "No se pudo empezar a grabar");
    }

    void openEditor (const NodePtr& n)
    {
        if (n && info[n->nodeID.uid].kind == "plugin" && ! info[n->nodeID.uid].missing && onOpenEditor)
            onOpenEditor (n->nodeID.uid, n->getProcessor());
    }

    //==========================================================================
    std::unique_ptr<XmlElement> nodeXml (uint32 uid)
    {
        auto it = info.find (uid);
        auto n = graph.getNodeForId (AudioProcessorGraph::NodeID (uid));
        if (it == info.end() || ! n) return nullptr;
        auto& i = it->second;
        auto e = std::make_unique<XmlElement> ("NODE");
        e->setAttribute ("uid", (int) uid); e->setAttribute ("kind", i.kind);
        e->setAttribute ("x", i.x); e->setAttribute ("y", i.y);
        e->setAttribute ("bypass", n->isBypassed());
        if (auto* g = gainOf (n)) e->setAttribute ("gain", g->gain.load());
        if (auto* m = musicOf (n)) { e->setAttribute ("file", m->file.getFullPathName()); e->setAttribute ("loop", m->loop.load()); }
        if (auto* d = duckOf (n))
        {
            e->setAttribute ("amount", d->amountDb.load()); e->setAttribute ("threshold", d->thresholdDb.load());
            e->setAttribute ("release", d->releaseMs.load());
        }
        if (i.kind == "plugin")
        {
            e->addChildElement (i.desc.createXml().release());
            MemoryBlock m;
            if (i.missing) m = i.savedState;
            else n->getProcessor()->getStateInformation (m);
            e->createNewChildElement ("STATE")->addTextElement (m.toBase64Encoding());
        }
        return e;
    }

    // Re-creates a user node (not mic/out) from its saved XML.
    NodePtr nodeFromXml (const XmlElement& e)
    {
        const String kind = e.getStringAttribute ("kind");
        const double x = e.getDoubleAttribute ("x"), y = e.getDoubleAttribute ("y");
        NodePtr n;
        if (kind == "duck")
        {
            n = graph.addNode (std::make_unique<DuckNode>());
            auto* d = duckOf (n);
            d->amountDb = (float) e.getDoubleAttribute ("amount", 12); d->thresholdDb = (float) e.getDoubleAttribute ("threshold", -35);
            d->releaseMs = (float) e.getDoubleAttribute ("release", 300);
        }
        else if (kind == "gain" || kind == "music")
        {
            n = kind == "music" ? graph.addNode (std::make_unique<MusicNode>()) : graph.addNode (std::make_unique<GainNode>());
            gainOf (n)->gain = (float) e.getDoubleAttribute ("gain", 1.0);
            if (auto* m = musicOf (n))  // loads paused: music never starts on its own
            {
                m->setLoop (e.getBoolAttribute ("loop", true));
                const auto path = e.getStringAttribute ("file");
                if (path.isNotEmpty())
                {
                    m->file = File (path);
                    if (m->file.existsAsFile()) m->load (m->file);
                }
            }
        }
        else if (kind == "plugin")
        {
            PluginDescription d;
            if (auto* x2 = e.getChildByName ("PLUGIN"); x2 && d.loadFromXml (*x2))
            {
                MemoryBlock m;
                if (auto* st = e.getChildByName ("STATE")) m.fromBase64Encoding (st->getAllSubText());
                n = restorePlugin (d, m, e.getBoolAttribute ("bypass"), x, y);
            }
            return n;
        }
        if (n) info[n->nodeID.uid] = { kind, {}, x, y };
        return n;
    }

    NodePtr restorePlugin (const PluginDescription& d, const MemoryBlock& state, bool bypass, double x, double y)
    {
        if (auto n = insertPlugin (d, &state, bypass, x, y)) return n;

        // Keep the original state and both cable destinations so the next launch can retry.
        auto n = graph.addNode (std::make_unique<MissingPluginNode> (d.isInstrument));
        n->setBypassed (bypass);
        info[n->nodeID.uid] = { "plugin", d, x, y, true, state };
        return n;
    }

    std::unique_ptr<XmlElement> patchXml()
    {
        auto root = std::make_unique<XmlElement> ("PATCH");
        for (auto& [uid, i] : info)
            if (auto e = nodeXml (uid)) root->addChildElement (e.release());
        for (auto& [a, b, port] : userLinks())
        {
            auto* l = root->createNewChildElement ("LINK");
            l->setAttribute ("src", (int) a); l->setAttribute ("dst", (int) b);
            if (port) l->setAttribute ("port", port);
        }
        return root;
    }

    //==========================================================================
    // Undo / redo. Every user edit records its inverse ops; replaying a step records the inverse again,
    // so the same machinery gives redo. Re-created nodes get new uids, tracked in `moved`.
    using Step = std::vector<var>;
    std::vector<Step> undoStack, redoStack;
    Step* rec = nullptr;
    std::map<uint32, uint32> moved;

    void record (const var& op) { if (rec) rec->push_back (op); }
    uint32 resolve (uint32 u) const { for (int guard = 0; moved.count (u) && guard < 1000; ++guard) u = moved.at (u); return u; }
    NodePtr nodeAt (const var& v) { return graph.getNodeForId (AudioProcessorGraph::NodeID (resolve ((uint32) (int) v))); }

    template <typename Fn> void userStep (Fn&& fn)
    {
        Step st;
        rec = &st; fn(); rec = nullptr;
        if (st.empty()) return;
        undoStack.push_back (std::move (st));
        if (undoStack.size() > 100) undoStack.erase (undoStack.begin());
        redoStack.clear();
    }

    void replay (std::vector<Step>& from, std::vector<Step>& to)
    {
        if (from.empty()) { if (emit) emit ("toast", "Nada que deshacer"); return; }
        Step st = std::move (from.back()); from.pop_back();
        Step inv;
        rec = &inv;
        for (auto it = st.rbegin(); it != st.rend(); ++it) apply (*it);
        rec = nullptr;
        wireFixed();
        if (! inv.empty()) to.push_back (std::move (inv));
    }

    void apply (const var& op)
    {
        const String t = op["op"];
        if      (t == "link")    uLink (nodeAt (op["src"]), nodeAt (op["dst"]), (int) op["port"]);
        else if (t == "unlink")  uUnlink (nodeAt (op["src"]), nodeAt (op["dst"]), (int) op["port"]);
        else if (t == "remove")  uRemove (nodeAt (op["node"]), false);
        else if (t == "move")    uMove (nodeAt (op["node"]), op["x"], op["y"]);
        else if (t == "bypass")  uBypass (nodeAt (op["node"]), (bool) op["value"]);
        else if (t == "restore")
        {
            auto e = parseXML (op["xml"].toString());
            if (auto n = e ? nodeFromXml (*e) : nullptr)
            {
                moved[(uint32) e->getIntAttribute ("uid")] = n->nodeID.uid;
                record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
            }
        }
        else if (t == "patch")
        {
            record (obj ({ { "op", "patch" }, { "xml", patchXml()->toString() } }));
            if (auto e = parseXML (op["xml"].toString())) loadPatch (*e);
        }
    }

    bool uLink (const NodePtr& a, const NodePtr& b, int port)
    {
        if (! link (a, b, port)) return false;
        record (obj ({ { "op", "unlink" }, { "src", (int) a->nodeID.uid }, { "dst", (int) b->nodeID.uid }, { "port", port } }));
        return true;
    }

    void uUnlink (const NodePtr& a, const NodePtr& b, int port)  // -1 = every cable between them
    {
        if (! a || ! b) return;
        for (auto& [s, d, p] : userLinks())
            if (s == a->nodeID.uid && d == b->nodeID.uid && (port < 0 || p == port))
            {
                unlink (a, b, p);
                record (obj ({ { "op", "link" }, { "src", (int) s }, { "dst", (int) d }, { "port", p } }));
            }
    }

    // bridge: when a node in the middle of a chain goes, join what fed it to what it fed.
    void uRemove (const NodePtr& n, bool bridge)
    {
        if (! n || isFixed (n) || ! info.count (n->nodeID.uid)) return;
        const uint32 uid = n->nodeID.uid;
        std::vector<uint32> ins; std::vector<std::pair<uint32, int>> outs;
        for (auto& [s, d, p] : userLinks())
        {
            if (d == uid && p == 0) ins.push_back (s);
            if (s == uid) outs.push_back ({ d, p });
        }
        for (auto& [s, d, p] : userLinks())
            if (s == uid || d == uid)
                uUnlink (graph.getNodeForId (AudioProcessorGraph::NodeID (s)), graph.getNodeForId (AudioProcessorGraph::NodeID (d)), p);
        if (auto e = nodeXml (uid)) record (obj ({ { "op", "restore" }, { "xml", e->toString() } }));
        removeNode (n);
        if (bridge)
            for (auto s : ins)
                for (auto& [d, p] : outs)
                    uLink (graph.getNodeForId (AudioProcessorGraph::NodeID (s)), graph.getNodeForId (AudioProcessorGraph::NodeID (d)), p);
    }

    void uMove (const NodePtr& n, double x, double y)
    {
        if (! n || ! info.count (n->nodeID.uid)) return;
        auto& i = info[n->nodeID.uid];
        record (obj ({ { "op", "move" }, { "node", (int) n->nodeID.uid }, { "x", i.x }, { "y", i.y } }));
        i.x = x; i.y = y;
    }

    void uBypass (const NodePtr& n, bool v)
    {
        if (! n || info[n->nodeID.uid].kind != "plugin" || n->isBypassed() == v) return;
        record (obj ({ { "op", "bypass" }, { "node", (int) n->nodeID.uid }, { "value", n->isBypassed() } }));
        n->setBypassed (v);
    }

    void clearPatch()
    {
        for (auto it = info.begin(); it != info.end();)
        {
            auto n = graph.getNodeForId (AudioProcessorGraph::NodeID (it->first));
            if (n && ! isFixed (n)) { if (onNodeGone) onNodeGone (n->getProcessor()); dropMeter (it->first); graph.removeNode (n->nodeID); it = info.erase (it); }
            else ++it;
        }
        for (auto& c : graph.getConnections()) graph.removeConnection (c);
    }

    void loadPatch (const XmlElement& root)
    {
        clearPatch();
        std::map<int, NodePtr> remap;  // saved uid -> live node
        for (auto* e : root.getChildWithTagNameIterator ("NODE"))
        {
            const String kind = e->getStringAttribute ("kind");
            NodePtr n = kind == "mic" ? micNode : kind == "out" ? tapNode : nodeFromXml (*e);
            if (! n) continue;
            if (kind == "mic" || kind == "out") info[n->nodeID.uid] = { kind, {}, e->getDoubleAttribute ("x"), e->getDoubleAttribute ("y") };
            remap[e->getIntAttribute ("uid")] = n;
        }
        for (auto* l : root.getChildWithTagNameIterator ("LINK"))
            if (remap.count (l->getIntAttribute ("src")) && remap.count (l->getIntAttribute ("dst")))
                link (remap[l->getIntAttribute ("src")], remap[l->getIntAttribute ("dst")], l->getIntAttribute ("port"));
        wireFixed();
    }

    void loadOldChain (const XmlElement& root)
    {
        NodePtr prev = micNode;
        double x = 320;
        for (auto* e : root.getChildWithTagNameIterator ("SLOT"))
        {
            PluginDescription d;
            if (auto* x2 = e->getChildByName ("PLUGIN"); x2 && d.loadFromXml (*x2))
            {
                MemoryBlock m;
                if (auto* st = e->getChildByName ("STATE")) m.fromBase64Encoding (st->getAllSubText());
                if (auto n = restorePlugin (d, m, e->getBoolAttribute ("bypass"), x, 220)) { link (prev, n); prev = n; x += 240; }
            }
        }
        info[tapNode->nodeID.uid].x = x;
        link (prev, tapNode);
    }

    void savePreset (String name)
    {
        name = File::createLegalFileName (name.trim());
        if (name.isEmpty()) return;
        const bool ok = patchXml()->writeTo (presetDir().getChildFile (name + ".xml"));
        if (emit) emit ("toast", ok ? "Preset guardado: " + name : "No se pudo guardar el preset: " + name);
    }

    void loadPreset (const String& name)
    {
        auto xml = parseXML (presetDir().getChildFile (File::createLegalFileName (name) + ".xml"));
        if (xml && xml->hasTagName ("PATCH")) loadPatch (*xml);
        else if (xml) { clearPatch(); loadOldChain (*xml); wireFixed(); }
    }

    // Called with cacheLock held: descriptions and their scan records are committed together.
    bool saveKnown()
    {
        auto xml = known.createXml();
        for (const auto& [path, stamp] : scanStamps)
        {
            auto* entry = xml->createNewChildElement ("SCANNED");
            entry->setAttribute ("path", path);
            entry->setAttribute ("stamp", stamp);
        }
        return xml->writeTo (pluginCacheFile());
    }

    uint32 saveAt = 0;
    bool saveFailed = false;
    void queueSave() { saveAt = Time::getMillisecondCounter() + 500; }

    void saveAll()
    {
        if (auto x = devices.createStateXml()) props->setValue ("audioDevice", x.get());
        props->setValue ("discordDevice", discordDevices.getAudioDeviceSetup().outputDeviceName);
        props->setValue ("inputChannel", mic().channel.load());
        props->setValue ("inputGain", (double) mic().gain.load());
        props->setValue ("outputGain", (double) tap().gain.load());
        props->setValue ("monitor", tap().monitor.load());
        props->setValue ("patch", patchXml().get());
        props->removeValue ("chain");
        saveAt = 0;
        const bool ok = props->saveIfNeeded();
        if (! ok && ! saveFailed && emit) emit ("toast", "No se pudo guardar la sesión de VOCAL LIVE");
        saveFailed = ! ok;
    }

    //==========================================================================
    void timerCallback() override
    {
        if (emit)
        {
            auto* per = new DynamicObject();
            auto* music = new DynamicObject();
            for (auto& [uid, m] : meters) per->setProperty (String (uid), static_cast<MeterSink*> (m->getProcessor())->meter.take());
            for (auto& [uid, i] : info)
                if (auto* mu = musicOf (graph.getNodeForId (AudioProcessorGraph::NodeID (uid))))
                    music->setProperty (String (uid), Array<var> { mu->position(), mu->length(), mu->playing() });
            auto* ducks = new DynamicObject();
            for (auto& [uid, i] : info)
                if (auto* d = duckOf (graph.getNodeForId (AudioProcessorGraph::NodeID (uid)))) ducks->setProperty (String (uid), d->reductionDb.exchange (0));
            emit ("meters", obj ({ { "in", mic().meter.take() }, { "out", tap().meter.take() },
                                   { "cpu", devices.getCpuUsage() }, { "discordFill", discord.fill.load() },
                                   { "discordOn", discord.running.load() }, { "nodes", var (per) }, { "music", var (music) }, { "ducks", var (ducks) },
                                   { "rec", tap().isRecording() ? (Time::getCurrentTime() - recStart).inSeconds() : -1.0 } }));
        }
        if ((saveAt != 0 && (int32) (Time::getMillisecondCounter() - saveAt) >= 0) || ++saveTick % 300 == 0)
            saveAll();  // periodic snapshots also capture edits inside plugin windows
    }
    int saveTick = 0;

    // Scanner thread: one child process per plugin file, so a bad plugin is blacklisted instead of crashing us.
    void run() override
    {
        VST3PluginFormat fmt;
        auto files = fmt.searchPathsForPlugins (fmt.getDefaultLocationsToSearch(), true, false);
        files.removeDuplicates (true);
        std::vector<std::pair<String, String>> todo, shells;
        bool migrated = false;
        {
            const ScopedLock lock (cacheLock);
            std::map<File, bool> legacy;
            for (const auto& d : known.getTypes())
            {
                auto bundle = vst3Bundle (File (d.fileOrIdentifier));
                auto& current = legacy.try_emplace (bundle, true).first->second;
                current &= File (d.fileOrIdentifier).exists() && ! fmt.pluginNeedsRescanning (d);
            }
            for (const auto& path : files)
            {
                if (threadShouldExit()) return;
                const File file (path);
                const bool shell = file.getFileName().startsWithIgnoreCase ("WaveShell");
                if (shell && file.getFileName().containsIgnoreCase ("-ARA")) continue;
                auto stamp = scanStamp (file);
                const auto recorded = scanStamps.find (path);
                if (recorded != scanStamps.end())
                {
                    if (recorded->second == stamp) continue;
                }
                else if (known.getBlacklistedFiles().contains (path) || (legacy.count (file) && legacy.at (file)))
                {
                    scanStamps.emplace (path, std::move (stamp));
                    migrated = true;
                    continue;
                }
                (shell ? shells : todo).emplace_back (path, std::move (stamp));
            }
            if (migrated && ! saveKnown()) scanSaveError();
        }
        todo.insert (todo.end(), shells.begin(), shells.end()); // A slow shell must not block other plugins.
        const auto exe = File::getSpecialLocation (File::currentExecutableFile).getFullPathName();
        int done = 0;
        const int total = (int) todo.size();
        for (const auto& [path, stamp] : todo)
        {
            if (threadShouldExit()) return;
            progress (done, total, File (path).getFileNameWithoutExtension(), true);
            TemporaryFile out (".xml");
            ChildProcess cp;
            if (cp.start (StringArray { exe, "--scan", path, out.getFile().getFullPathName() }, 0))
            {
                const int timeoutMs = File (path).getFileName().startsWithIgnoreCase ("WaveShell") ? 1800000 : 60000;
                for (int waited = 0; cp.isRunning() && waited < timeoutMs && ! threadShouldExit(); waited += 100)
                    Thread::sleep (100);
                const bool timedOut = cp.isRunning();
                if (timedOut) cp.kill();
                if (threadShouldExit()) return; // Closing the app does not cache an interrupted scan.
                auto xml = ! timedOut && cp.getExitCode() == 0 ? parseXML (out.getFile()) : nullptr;
                const ScopedLock lock (cacheLock);
                if (xml && xml->hasTagName ("FOUND"))
                {
                    known.removeFromBlacklist (path);
                    for (const auto& d : known.getTypes())
                        if (vst3Bundle (File (d.fileOrIdentifier)) == File (path)) known.removeType (d);
                    for (auto* entry : xml->getChildWithTagNameIterator ("PLUGIN"))
                    {
                        PluginDescription d;
                        if (d.loadFromXml (*entry)) known.addType (d);
                    }
                }
                else known.addToBlacklist (path);
                scanStamps[path] = stamp;
                if (! saveKnown()) scanSaveError();
            }
            else scanSaveError ("No se pudo iniciar el escáner VST3");
            ++done;
        }
        progress (done, total, {}, false);
    }

    void scanSaveError (String message = "No se pudo guardar la biblioteca VST3")
    {
        MessageManager::callAsync ([this, lifetime = std::weak_ptr<int> (scanCallbacks), message]
        {
            if (! lifetime.expired() && emit) emit ("toast", message);
        });
    }

    void progress (int done, int total, const String& current, bool running)
    {
        MessageManager::callAsync ([this, lifetime = std::weak_ptr<int> (scanCallbacks), done, total, current, running]
        {
            if (lifetime.expired()) return;
            if (emit) emit ("scan", obj ({ { "done", done }, { "total", total }, { "current", current }, { "running", running } }));
            if (! running) sendState();
        });
    }
};

//==============================================================================
class MainComponent final : public Component, private Timer, private ComponentListener
{
public:
    explicit MainComponent (Host& h) : host (h), web (options())
    {
        addAndMakeVisible (web);
        web.goToURL (WebBrowserComponent::getResourceProviderRoot());
        host.emit = [this] (const Identifier& id, const var& v) { web.emitEventIfBrowserIsVisible (id, v); };
        host.onOpenEditor = [this] (uint32 uid, AudioProcessor* p) { openEditor (uid, p); };
        host.onNodeGone = [this] (AudioProcessor* p) { if (editor && editor->getAudioProcessor() == p) closeEditor (false); };
        setSize (1280, 800);
        startTimerHz (60);
    }
    ~MainComponent() override  // host outlives the window
    {
        closeEditor (true);
        host.emit = nullptr; host.onOpenEditor = nullptr; host.onNodeGone = nullptr;
    }
    void resized() override { web.setBounds (getLocalBounds()); }

private:
    Host& host;
    WebBrowserComponent web;

    //==========================================================================
    // One plugin UI at a time, laid over the WebView exactly where its node's slot is.
    std::unique_ptr<AudioProcessorEditor> editor;
    uint32 editorUid = 0;
    int captureTick = 0;

    void openEditor (uint32 uid, AudioProcessor* p)
    {
        if (editor && editorUid == uid) { announceEditor(); return; }
        closeEditor (true);
        auto* ed = p->createEditorIfNeeded();
        if (! ed) return;
        editor.reset (ed);
        editorUid = uid;
        addChildComponent (*editor);  // hidden until the page tells us where the slot is
        editor->addComponentListener (this);
        captureTick = 150;  // first picture ~0.5 s after it shows, so the node never falls back to black
        announceEditor();
    }

    void announceEditor()
    {
        web.emitEventIfBrowserIsVisible ("editor", editor ? obj ({ { "node", (int) editorUid }, { "w", editor->getWidth() }, { "h", editor->getHeight() } })
                                                          : obj ({ { "node", 0 } }));
    }

    void closeEditor (bool snapshot)
    {
        if (! editor) return;
        if (snapshot) capture();
        editor->removeComponentListener (this);
        removeChildComponent (editor.get());
        editor.reset();
        editorUid = 0;
        announceEditor();
        if (snapshot) host.saveEditorState();
    }

    void componentMovedOrResized (Component&, bool, bool wasResized) override { if (wasResized) announceEditor(); }

    // Grab what is on screen (works for GPU-drawn plugins too) and keep it as the node's picture.
    void capture()
    {
        if (! editor || ! editor->isShowing() || ! Process::isForegroundProcess()) return;
        auto file = host.snapFile (editorUid);
        if (file == File()) return;
        const auto r = Desktop::getInstance().getDisplays().logicalToPhysical (editor->getScreenBounds());
        std::vector<uint32_t> px;
        if (! vlCaptureScreen (r.getX(), r.getY(), r.getWidth(), r.getHeight(), px)) return;
        Image img (Image::ARGB, r.getWidth(), r.getHeight(), false);
        {
            Image::BitmapData bd (img, Image::BitmapData::writeOnly);
            for (int y = 0; y < r.getHeight(); ++y)
            {
                auto* row = reinterpret_cast<uint32_t*> (bd.getLinePointer (y));
                for (int x = 0; x < r.getWidth(); ++x) row[x] = px[(size_t) y * (size_t) r.getWidth() + (size_t) x] | 0xff000000u;  // DIB BGRA = JUCE ARGB
            }
        }
        file.getParentDirectory().createDirectory();  // full physical resolution: stays sharp when zoomed
        file.deleteFile();
        FileOutputStream out (file);
        JPEGImageFormat jpg; jpg.setQuality (0.95f);
        if (out.openedOk() && jpg.writeImageToStream (img, out)) { out.flush(); host.snapTaken(); }
    }

    void editorCommand (const var& c)
    {
        const String t = c["type"];
        if (t == "close") closeEditor (true);
        else if (t == "rect" && editor && (int) c["node"] == (int) editorUid)
        {
            editor->setTopLeftPosition ((int) c["x"], (int) c["y"]);
            const bool show = (bool) c["visible"];
            if (show && ! editor->isVisible()) { editor->setVisible (true); editor->toFront (false); }
            else if (! show && editor->isVisible()) { capture(); editor->setVisible (false); }
        }
    }

    //==========================================================================
    // Window drag from the HTML title bar: follow the global mouse until the button is released.
    Point<int> dragMouse, dragWin;
    bool dragging = false;

    void timerCallback() override
    {
        if (dragging)
        {
            auto* w = getTopLevelComponent();
            if (! ModifierKeys::getCurrentModifiersRealtime().isLeftButtonDown() || w == nullptr) dragging = false;
            else w->setTopLeftPosition (dragWin + (Desktop::getMousePosition() - dragMouse));
        }
        if (editor && editor->isVisible() && ++captureTick % 180 == 0) capture();  // every ~3 s keep the picture fresh
    }

    // Custom title bar lives in HTML; these are its window controls.
    void windowCommand (const var& c)
    {
        auto* w = dynamic_cast<ResizableWindow*> (getTopLevelComponent());
        if (! w) return;
        const String t = c["type"];
        if (t == "drag")
        {
            if (w->isFullScreen()) return;
            dragMouse = Desktop::getMousePosition();
            dragWin = w->getPosition();
            dragging = true;
        }
        else if (t == "minimise") w->setMinimised (true);
        else if (t == "maximise") w->setFullScreen (! w->isFullScreen());
        else if (t == "close")    JUCEApplication::getInstance()->systemRequestedQuit();
    }

    WebBrowserComponent::Options options()
    {
        return WebBrowserComponent::Options {}
            .withBackend (WebBrowserComponent::Options::Backend::webview2)
            .withWinWebView2Options (WebBrowserComponent::Options::WinWebView2 {}
                                         .withUserDataFolder (appDir().getChildFile ("webview"))
                                         .withBackgroundColour (Colour (0xff0b0b0d))
                                         .withStatusBarDisabled())
            .withNativeIntegrationEnabled()
            .withEventListener ("cmd", [this] (const var& c) { host.command (c); })
            .withEventListener ("win", [this] (const var& c) { windowCommand (c); })
            .withEventListener ("ed", [this] (const var& c) { editorCommand (c); })
            .withResourceProvider ([this] (const String& url) -> std::optional<WebBrowserComponent::Resource>
            {
                auto path = url.upToFirstOccurrenceOf ("?", false, false).trimCharactersAtStart ("/");
                if (path.isEmpty()) path = "index.html";
                File f;
                if (path.startsWith ("snaps/"))  // our own plugin UI snapshots
                {
                    auto key = path.fromFirstOccurrenceOf ("snaps/", false, false).upToFirstOccurrenceOf (".", false, false);
                    if (key.length() < 2 || key.length() > 17 || ! key.startsWithChar ('s') || ! key.substring (1).containsOnly ("0123456789abcdef")) return std::nullopt;
                    f = snapsDir().getChildFile (key + ".jpg");
                }
                else if (path.startsWith ("shots/"))  // Rummage's plugin artwork, read-only, strict key format
                {
                    auto key = path.fromFirstOccurrenceOf ("shots/", false, false).upToFirstOccurrenceOf (".", false, false);
                    if (key.length() != 13 || ! key.startsWithChar ('p') || ! key.substring (1).containsOnly ("0123456789abcdef")) return std::nullopt;
                    f = shotsDir().getChildFile (key + ".jpg");
                }
                else
                {
                    f = uiDir().getChildFile (path);
                    if (! f.isAChildOf (uiDir())) return std::nullopt;  // no escaping the ui folder
                }
                if (! f.existsAsFile()) return std::nullopt;
                MemoryBlock m; f.loadFileAsData (m);
                std::vector<std::byte> data (m.getSize());
                std::memcpy (data.data(), m.getData(), m.getSize());
                static const std::map<String, String> mime { { "html", "text/html" }, { "js", "text/javascript" }, { "css", "text/css" },
                                                             { "svg", "image/svg+xml" }, { "png", "image/png" }, { "jpg", "image/jpeg" },
                                                             { "webp", "image/webp" }, { "woff2", "font/woff2" }, { "json", "application/json" } };
                auto it = mime.find (f.getFileExtension().substring (1).toLowerCase());
                return WebBrowserComponent::Resource { std::move (data), it != mime.end() ? it->second : "application/octet-stream" };
            });
    }
};

//==============================================================================
class App final : public JUCEApplication
{
public:
    const String getApplicationName() override { return "VOCAL LIVE"; }
    const String getApplicationVersion() override { return "0.3.2"; }
    bool moreThanOneInstanceAllowed() override { return getCommandLineParameterArray().contains ("--scan"); }
    void anotherInstanceStarted (const String&) override
    {
        if (window) { window->setMinimised (false); window->toFront (true); }
    }

    void initialise (const String&) override
    {
        auto args = getCommandLineParameterArray();
        if (args.contains ("--scan")) { setApplicationReturnValue (runScanChild (args)); quit(); return; }
        host = std::make_unique<Host>();
        window = std::make_unique<Window> (*host);
    }
    void shutdown() override { window = nullptr; host = nullptr; }
    void systemRequestedQuit() override { quit(); }

private:
    struct Window final : DocumentWindow
    {
        explicit Window (Host& h) : DocumentWindow ("VOCAL LIVE", Colour (0xff0b0b0d), 0)
        {
            setUsingNativeTitleBar (false);
            setTitleBarHeight (0);  // the HTML draws the title bar
            setContentOwned (new MainComponent (h), true);
            setResizable (true, false);
            setResizeLimits (960, 620, 6000, 4000);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
            if (auto* peer = getPeer())  // Windows 11 rounded corners
            {
                const int round = 2;  // DWMWCP_ROUND
                DwmSetWindowAttribute (peer->getNativeHandle(), 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &round, sizeof (round));
            }
        }
        BorderSize<int> getBorderThickness() const override { return isFullScreen() ? BorderSize<int>() : BorderSize<int> (5); }
        void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    std::unique_ptr<Host> host;
    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION (App)
