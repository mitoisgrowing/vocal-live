// Included once from Main.cpp, after its helpers (appDir, obj, scan helpers...).
#pragma once
#include "Analysis.h"

//==============================================================================
// The engine of a project: tracks on a timeline, each with its own patcher of effects.
//   hardware in -> [TrackIn -> user nodes ... -> TrackOut] -> Master -> headphones (+ Discord, + mix recorder)
//                                                 TrackOut -> send -> [Return TrackIn -> ... -> TrackOut] -> Master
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
        audioFormats.registerBasicFormats();
        if (auto xml = parseXML (pluginCacheFile()); xml && xml->hasTagName ("KNOWNPLUGINS"))
        {
            known.recreateFromXml (*xml);
            for (auto* entry : xml->getChildWithTagNameIterator ("SCANNED"))
                scanStamps[entry->getStringAttribute ("path")] = entry->getStringAttribute ("stamp");
        }

        diskThread.startThread();
        diskThread.addTimeSliceClient (&toucher);

        input  = graph.addNode (std::make_unique<AudioProcessorGraph::AudioGraphIOProcessor> (AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode));
        output = graph.addNode (std::make_unique<AudioProcessorGraph::AudioGraphIOProcessor> (AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode));
        masterNode = graph.addNode (std::make_unique<MasterNode>());
        master().discord = &discord;
        master().transport = &transport;
        master().rec.thread = &diskThread;
        master().analyzer = &analyzerTap;
        master().gain = (float) props->getDoubleValue ("masterGain", props->getDoubleValue ("outputGain", 1.0));
        master().monitor = props->getBoolValue ("monitor", true);

        openMainDevice();
        if (auto* d = devices.getCurrentAudioDevice()) transport.sampleRate = d->getCurrentSampleRate();
        player.setProcessor (&graph);
        devices.addAudioCallback (&engine);
        devices.addChangeListener (this);

        discordDevices.initialiseWithDefaultDevices (0, 2);
        discordDevices.setCurrentAudioDeviceType ("Windows Audio", true);
        setDiscordDevice (props->getValue ("discordDevice", findVirtualMic()));
        discordDevices.addAudioCallback (&discord);

        const File last (props->getValue ("project"));
        if (! (last.getChildFile ("project.vlive").existsAsFile() && openProject (last))) createFirstProject();
        startTimerHz (30);
        startThread();  // discover new or changed plugin files without loading cached modules
    }

    ~Host() override
    {
        stopThread (5000);
        scanCallbacks.reset();
        importPool.removeAllJobs (true, 10000);
        stopTimer();
        stopTransport();
        master().rec.stop();
        saveAll();
        diskThread.removeTimeSliceClient (&toucher);
        devices.removeAudioCallback (&engine);
        discordDevices.removeAudioCallback (&discord);
        player.setProcessor (nullptr);
    }

    //==========================================================================
    void command (const var& c)
    {
        const String t = c["type"];
        auto node = [&] (const char* k) { return graph.getNodeForId (AudioProcessorGraph::NodeID ((uint32) (int) c[k])); };
        auto track = [&] (const char* k = "track") { return trackById ((uint32) (int) c[k]); };
        if      (t == "getState")      {}
        // ---- devices / master
        else if (t == "setDevice")     setDevice (c);
        else if (t == "setDiscord")    setDiscordDevice (c["name"]);
        else if (t == "outputGain")    { master().gain = dbToGain (c["db"]); queueSave(); return; }   // continuous: no state echo
        else if (t == "monitor")       master().monitor = (bool) c["value"];
        else if (t == "recordMix")     toggleMixRecording ((bool) c["value"]);
        else if (t == "scan")          { if (! isThreadRunning()) startThread(); return; }
        else if (t == "analysis")
        {
            const bool want = (bool) c["on"];
            if (want && ! analyzerTap.enabled) { analysis.prepare (transport.sampleRate); AudioBuffer<float> drain (2, AnalyzerTap::cap); analyzerTap.pull (drain); }
            analyzerTap.enabled = want;
            return;
        }
        else if (t == "analysisReset") { analysis.reset(); return; }
        // ---- transport
        else if (t == "play")          { if (transport.playing) stopTransport (false); else transport.playing = true; }
        else if (t == "stop")          stopTransport (true);
        else if (t == "rec")           { if (transport.recording) stopRecording(); else startRecording(); }
        else if (t == "seek")          { transport.seekTo = jmax ((int64) 0, (int64) (double) c["pos"]); return; }
        else if (t == "loop")
        {
            if (c.hasProperty ("start")) transport.loopStart = jmax ((int64) 0, (int64) (double) c["start"]);
            if (c.hasProperty ("end"))   transport.loopEnd = jmax (transport.loopStart.load() + 1, (int64) (double) c["end"]);
            if (c.hasProperty ("on"))    transport.looping = (bool) c["on"];
        }
        else if (t == "bpm")           transport.bpm = jlimit (30.0, 300.0, (double) c["value"]);
        else if (t == "metronome")     transport.metronome = (bool) c["value"];
        // ---- project
        else if (t == "newProject")    newProject (c["name"].toString().isNotEmpty() ? c["name"].toString() : defaultProjectName());
        else if (t == "openProject")   { auto dir = projectsRoot().getChildFile (File::createLegalFileName (c["name"])); if (dir != projectDir && ! openProject (dir) && emit) emit ("toast", "No se pudo abrir ese proyecto"); }
        else if (t == "renameProject") renameProject (c["name"]);
        else if (t == "revealProject") { projectDir.revealToUser(); return; }
        // ---- tracks
        else if (t == "addTrack")      userStep ([&] { addTrack (c["kind"]); });
        else if (t == "removeTrack")   userStep ([&] { if (auto* tr = track()) removeTrack (tr->id); });
        else if (t == "moveTrack")     userStep ([&] { if (auto* tr = track()) moveTrack (tr->id, (int) c["index"]); });
        else if (t == "setTrack")
        {
            auto* tr = track();
            if (! tr) return;
            const String key = c["key"];
            if (key == "volume" || key == "pan" || key == "inGain") { setTrackProp (*tr, key, c["value"]); queueSave(); return; }
            userStep ([&] { setTrackProp (*tr, key, c["value"]); });
        }
        else if (t == "setSend")       { if (auto* tr = track()) { setSend (*tr, (uint32) (int) c["ret"], dbToGain (c["db"])); queueSave(); } return; }
        // ---- clips
        else if (t == "importAudio")   { if (auto* tr = track()) importAudio (tr->id, (int64) (double) c["at"]); return; }
        else if (t == "moveClip")      userStep ([&] { moveClip (c); });
        else if (t == "addClip")       userStep ([&] { pasteClip (c); });
        else if (t == "copyNode")      { if (auto e = nodeXml ((uint32) (int) c["node"]); e && isUserNode (node ("node"))) nodeClipboard = e->toString(); return; }
        else if (t == "pasteNode")     userStep ([&] { pasteNode (c); });
        else if (t == "trimClip")      userStep ([&] { editClip (c, [&] (Clip& k) { trimClip (k, (int64) (double) c["start"], (int64) (double) c["offset"], (int64) (double) c["length"]); }); });
        else if (t == "removeClip")    userStep ([&] { removeClip (c); });
        else if (t == "clipFade")      userStep ([&] { editClip (c, [&] (Clip& k) {
                                           if (c.hasProperty ("fadeIn"))   k.fadeIn = jlimit ((int64) 0, k.length, (int64) (double) c["fadeIn"]);
                                           if (c.hasProperty ("fadeOut"))  k.fadeOut = jlimit ((int64) 0, k.length, (int64) (double) c["fadeOut"]);
                                           if (c.hasProperty ("curveIn"))  k.curveIn = jlimit (0, 2, (int) c["curveIn"]);
                                           if (c.hasProperty ("curveOut")) k.curveOut = jlimit (0, 2, (int) c["curveOut"]); }); });
        else if (t == "clipGain")      userStep ([&] { editClip (c, [&] (Clip& k) { k.gain = (float) Decibels::decibelsToGain (jlimit (-60.0, 12.0, (double) c["db"]), -60.0); }); });
        else if (t == "splitClip")     userStep ([&] { splitClip (c); });
        else if (t == "getPeaks")      { sendPeaks (c["file"]); return; }
        else if (t == "getParams")     { sendParams (node ("node")); return; }
        else if (t == "autoAdd")       userStep ([&] { if (auto* tr = track()) { recordAutos (*tr); addLane (*tr, (uint32) (int) c["node"], (int) c["param"]); pushAutos(); } });
        else if (t == "autoSet")       userStep ([&] { if (auto* tr = track()) { recordAutos (*tr); setLanePoints (*tr, (uint32) (int) c["lane"], c["pts"]); pushAutos(); } });
        else if (t == "autoRemove")    userStep ([&] { if (auto* tr = track()) { recordAutos (*tr); tr->autos.erase (std::remove_if (tr->autos.begin(), tr->autos.end(), [&] (auto& l) { return l.id == (uint32) (int) c["lane"]; }), tr->autos.end()); pushAutos(); } });
        // ---- patcher (always inside one track)
        else if (t == "addNode")       userStep ([&] { addNode (c); });
        else if (t == "removeNode")    userStep ([&] { uRemove (node ("node"), true); });
        else if (t == "moveNode")      { userStep ([&] { uMove (node ("node"), c["x"], c["y"]); }); queueSave(); return; }
        else if (t == "link")          userStep ([&] { if (! uLink (node ("src"), node ("dst"), (int) c["port"]) && emit) emit ("toast", "Esa conexión crearía un bucle"); });
        else if (t == "unlink")        userStep ([&] { uUnlink (node ("src"), node ("dst"), c.hasProperty ("port") ? (int) c["port"] : -1); });
        else if (t == "setSc")         userStep ([&] { uSetSc (node ("node"), (uint32) (int) c["track"]); });
        else if (t == "nodeGain")      { if (auto* g = gainOf (node ("node"))) g->gain = dbToGain (c["db"]); queueSave(); return; }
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
        else if (t == "musicLoad")     { chooseMusic (node ("node")); return; }
        else if (t == "musicPlay")     { if (auto* m = musicOf (node ("node"))) m->play ((bool) c["value"]); }
        else if (t == "musicLoop")     { if (auto* m = musicOf (node ("node"))) m->setLoop ((bool) c["value"]); }
        else if (t == "musicSeek")     { if (auto* m = musicOf (node ("node"))) m->seek ((double) c["value"]); return; }
        else if (t == "bypass")        userStep ([&] { uBypass (node ("node"), (bool) c["value"]); });
        else if (t == "openEditor")    openEditor (node ("node"));
        else if (t == "savePreset")    { if (auto* tr = track()) saveChainPreset (*tr, c["name"]); }
        else if (t == "loadPreset")    userStep ([&] { if (auto* tr = track()) loadChainPreset (*tr, c["name"]); });
        else if (t == "undo")          replay (undoStack, redoStack);
        else if (t == "redo")          replay (redoStack, undoStack);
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
        queueSave();
        sendState();
    }

    void saveEditorState() { saveAll(); }

    void sendState()
    {
        if (! emit) return;
        auto* dev = devices.getCurrentAudioDevice();
        auto setup = devices.getAudioDeviceSetup();
        Array<var> types, outs, rates, bufs, inChans, nodes, links, plugs, presets, discordOuts, shots, trackList, projects;
        for (auto* ty : devices.getAvailableDeviceTypes()) types.add (ty->getTypeName());
        if (auto* ty = devices.getCurrentDeviceTypeObject()) for (auto& s : ty->getDeviceNames (false)) outs.add (s);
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
            auto* tr = trackById (i.track);
            const String name = i.kind == "plugin" ? i.desc.name + (i.missing ? " (no disponible)" : "")
                              : i.kind == "gain" ? String ("Ganancia") : i.kind == "duck" ? String ("Ducker")
                              : i.kind == "music" ? String (CharPointer_UTF8 ("M\xc3\xbasica"))
                              : i.kind == "in" ? (tr && tr->type == "return" ? String (CharPointer_UTF8 ("Desde env\xc3\xados")) : String ("Entrada"))
                              : String ("Salida");
            nodes.add (obj ({ { "id", (int) uid }, { "kind", i.kind }, { "track", (int) i.track }, { "x", i.x }, { "y", i.y }, { "name", name },
                              { "vendor", i.desc.manufacturerName }, { "bypass", n->isBypassed() },
                              { "hasEditor", i.kind == "plugin" && ! i.missing }, { "gainDb", g ? Decibels::gainToDecibels (g->gain.load()) : 0.0f },
                              { "file", m ? m->file.getFileNameWithoutExtension() : String() },
                              { "playing", m != nullptr && m->playing() }, { "loop", m != nullptr && m->loop.load() },
                              { "sc", hasSidechain (n) }, { "scTrack", (int) i.scTrack }, { "snap", snapUrl (uid) },
                              { "duck", duckState (n) } }));
        }
        for (auto& [a, b, port] : userLinks()) links.add (obj ({ { "src", (int) a }, { "dst", (int) b }, { "port", port } }));
        for (auto& d : known.getTypes())
            plugs.add (obj ({ { "id", d.createIdentifierString() }, { "name", d.name }, { "vendor", d.manufacturerName },
                              { "category", d.category }, { "instrument", d.isInstrument } }));
        for (auto& f : presetDir().findChildFiles (File::findFiles, false, "*.xml")) presets.add (f.getFileNameWithoutExtension());
        if (auto* ty = discordDevices.getCurrentDeviceTypeObject()) for (auto& s : ty->getDeviceNames (false)) discordOuts.add (s);
        for (auto& f : shotsDir().findChildFiles (File::findFiles, false, "p*.jpg")) shots.add (f.getFileNameWithoutExtension());
        for (auto& tr : tracks) trackList.add (trackState (tr));
        auto dirs = projectsRoot().findChildFiles (File::findDirectories, false);
        std::sort (dirs.begin(), dirs.end(), [] (const File& a, const File& b) { return a.getChildFile ("project.vlive").getLastModificationTime() > b.getChildFile ("project.vlive").getLastModificationTime(); });
        for (auto& d : dirs) if (d.getChildFile ("project.vlive").existsAsFile() && projects.size() < 40) projects.add (d.getFileName());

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
            { "outputGainDb", Decibels::gainToDecibels (master().gain.load()) }, { "monitor", master().monitor.load() },
            { "discordOutputs", discordOuts }, { "discordDevice", discordDevices.getAudioDeviceSetup().outputDeviceName },
            { "nodes", nodes }, { "links", links }, { "plugins", plugs }, { "presets", presets }, { "shots", shots },
            { "blacklisted", blacklisted }, { "recordingMix", master().rec.active() },
            { "project", obj ({ { "name", projectDir.getFileName() }, { "rate", projectRate } }) }, { "projects", projects },
            { "tracks", trackList },
            { "transport", obj ({ { "playing", transport.playing.load() }, { "recording", transport.recording.load() },
                                  { "looping", transport.looping.load() }, { "loopStart", (double) transport.loopStart.load() },
                                  { "loopEnd", (double) transport.loopEnd.load() }, { "bpm", transport.bpm.load() },
                                  { "metronome", transport.metronome.load() }, { "rate", transport.sampleRate.load() },
                                  { "pos", (double) transport.pos.load() } }) },
            { "canUndo", ! undoStack.empty() }, { "canRedo", ! redoStack.empty() } }));
    }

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

private:
    struct Info
    {
        String kind;
        PluginDescription desc;
        double x = 0, y = 0;
        bool missing = false;
        MemoryBlock savedState;
        uint32 track = 0, scTrack = 0;  // owning track; track whose output feeds this node's sidechain
    };
    struct Clip { uint32 id = 0; String file; int64 start = 0, length = 0, offset = 0; float gain = 1; int64 fadeIn = 0, fadeOut = 0; int curveIn = 1, curveOut = 1; };
    using NodePtr = AudioProcessorGraph::Node::Ptr;
    struct Track
    {
        uint32 id = 0;
        String name, type = "audio", colour;
        NodePtr in, out;
        std::vector<Clip> clips;
        std::map<uint32, float> sends;       // return track id -> linear gain
        std::map<uint32, NodePtr> sendNodes;
        int input = -1;                      // hardware channel, -1 = none
        bool stereo = false;
        struct Lane { uint32 id = 0, node = 0; int param = 0; std::vector<AutoPoint> pts; };  // node 0: param -1 volume, -2 pan
        std::vector<Lane> autos;
    };

    // Declaration order matters: the disk thread must outlive the graph (recorders flush into it).
    TimeSliceThread diskThread { "disk" };
    AnalyzerTap analyzerTap;
    Analysis analysis;
    ThreadPool importPool { 1 };
    AudioDeviceManager devices, discordDevices;
    AudioProcessorGraph graph;
    AudioProcessorPlayer player;
    Transport transport;
    EngineCallback engine { player, transport };
    std::atomic<bool> anySolo { false };
    AudioPluginFormatManager formats;
    AudioFormatManager audioFormats;
    KnownPluginList known;
    CriticalSection cacheLock;
    std::map<String, String> scanStamps;
    std::shared_ptr<int> scanCallbacks = std::make_shared<int> (0);
    DiscordOut discord;
    std::unique_ptr<PropertiesFile> props;
    NodePtr input, output, masterNode;
    std::map<uint32, Info> info;       // every node shown in a patcher (track in/out + user nodes), keyed by graph uid
    std::map<uint32, NodePtr> meters;  // user node uid -> its hidden MeterSink
    std::vector<Track> tracks;         // display order
    uint32 nextTrackId = 1, nextClipId = 1;
    File projectDir;
    double projectRate = 48000;
    String lastDeviceError;
    std::unique_ptr<FileChooser> chooser;
    Time mixRecStart;

    static float dbToGain (const var& db) { return (float) Decibels::decibelsToGain ((double) db, -60.0); }
    MasterNode& master() { return *static_cast<MasterNode*> (masterNode->getProcessor()); }
    static TrackInNode& tin (const Track& t) { return *static_cast<TrackInNode*> (t.in->getProcessor()); }
    static TrackOutNode& tout (const Track& t) { return *static_cast<TrackOutNode*> (t.out->getProcessor()); }
    HasGain* gainOf (const NodePtr& n) { return n ? dynamic_cast<HasGain*> (n->getProcessor()) : nullptr; }
    MusicNode* musicOf (const NodePtr& n) { return n ? dynamic_cast<MusicNode*> (n->getProcessor()) : nullptr; }
    DuckNode* duckOf (const NodePtr& n) { return n ? dynamic_cast<DuckNode*> (n->getProcessor()) : nullptr; }
    NodePtr nodeById (uint32 uid) { return graph.getNodeForId (AudioProcessorGraph::NodeID (uid)); }
    Track* trackById (uint32 id) { for (auto& t : tracks) if (t.id == id) return &t; return nullptr; }
    bool isUserNode (const NodePtr& n) const
    {
        if (! n) return false;
        auto it = info.find (n->nodeID.uid);
        return it != info.end() && it->second.kind != "in" && it->second.kind != "out";
    }
    // A second stereo input pair = a sidechain bus (enableAllBuses turned it on for plugins that have one).
    bool hasSidechain (const NodePtr& n) { return isUserNode (n) && n->getProcessor()->getTotalNumInputChannels() >= 4; }
    var duckState (const NodePtr& n)
    {
        auto* d = duckOf (n);
        if (! d) return {};
        return obj ({ { "amount", d->amountDb.load() }, { "threshold", d->thresholdDb.load() }, { "release", d->releaseMs.load() } });
    }
    String snapUrl (uint32 uid)
    {
        auto f = snapFile (uid);
        return f.existsAsFile() ? "snaps/" + f.getFileName() + "?v=" + String (f.getLastModificationTime().toMilliseconds()) : String();
    }
    static File presetDir() { auto d = appDir().getChildFile ("Presets"); d.createDirectory(); return d; }
    static File projectsRoot()
    {
        auto d = File::getSpecialLocation (File::userDocumentsDirectory).getChildFile ("VOCAL LIVE").getChildFile ("Proyectos");
        d.createDirectory();
        return d;
    }
    File audioDir() const { return projectDir.getChildFile ("Audio"); }
    static String defaultProjectName() { return "Proyecto " + Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M"); }

    var trackState (const Track& t)
    {
        Array<var> sends, clips, chain;
        for (auto& [ret, g] : t.sends) sends.add (obj ({ { "ret", (int) ret }, { "db", Decibels::gainToDecibels (g, -60.0f) } }));
        for (auto& k : t.clips)
            clips.add (obj ({ { "id", (int) k.id }, { "file", k.file }, { "start", (double) k.start }, { "length", (double) k.length },
                              { "offset", (double) k.offset }, { "gainDb", Decibels::gainToDecibels (k.gain, -60.0f) },
                              { "fadeIn", (double) k.fadeIn }, { "fadeOut", (double) k.fadeOut }, { "curveIn", k.curveIn }, { "curveOut", k.curveOut } }));
        std::vector<std::pair<double, String>> names;
        for (auto& [uid, i] : info) if (i.track == t.id && i.kind == "plugin") names.push_back ({ i.x, i.desc.name });
        std::sort (names.begin(), names.end());
        for (auto& [x, nm] : names) chain.add (nm);
        auto& a = tin (t); auto& o = tout (t);
        return obj ({ { "id", (int) t.id }, { "name", t.name }, { "type", t.type }, { "colour", t.colour },
                      { "input", t.input }, { "stereo", t.stereo }, { "inGainDb", Decibels::gainToDecibels (a.gain.load()) },
                      { "volumeDb", Decibels::gainToDecibels (o.volume.load(), -60.0f) }, { "pan", o.pan.load() },
                      { "mute", o.mute.load() }, { "solo", o.solo.load() }, { "arm", a.armed.load() }, { "monitor", a.monitor.load() },
                      { "recordWet", a.recordWet.load() }, { "inNode", (int) t.in->nodeID.uid }, { "outNode", (int) t.out->nodeID.uid },
                      { "sends", sends }, { "clips", clips }, { "chain", chain }, { "autos", lanesState (t) } });
    }

    //==========================================================================
    void openMainDevice()
    {
        auto saved = props->getXmlValue ("audioDevice");
        lastDeviceError = devices.initialise (16, 2, saved.get(), true);  // every input the interface has: several tracks, several mics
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
        if (auto* d = devices.getCurrentAudioDevice())
        {
            discord.srcRate = d->getCurrentSampleRate();
            warnRate();
        }
        wireAll();
        saveAll();
        sendState();
    }

    void warnRate()
    {
        const double rate = transport.sampleRate;
        if (emit && rate > 0 && std::abs (rate - projectRate) > 1 && hasAnyClip())
            emit ("toast", "Este proyecto es de " + String (projectRate / 1000.0, 1) + " kHz y la interfaz va a " + String (rate / 1000.0, 1)
                           + " kHz: el audio sonará a otra velocidad");
    }
    bool hasAnyClip() const { for (auto& t : tracks) if (! t.clips.empty()) return true; return false; }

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

    // Hidden plumbing, rebuilt from the track settings: inputs, track -> master, sends, master -> out, sidechains, meters.
    void wireAll()
    {
        std::set<uint32> hidden { input->nodeID.uid, output->nodeID.uid, masterNode->nodeID.uid };
        for (auto& t : tracks) for (auto& [r, n] : t.sendNodes) hidden.insert (n->nodeID.uid);
        for (auto& [u, m] : meters) hidden.insert (m->nodeID.uid);
        for (auto& c : graph.getConnections())
            if (hidden.count (c.source.nodeID.uid) || hidden.count (c.destination.nodeID.uid)) graph.removeConnection (c);

        const int hwIn = input->getProcessor()->getTotalNumOutputChannels();
        for (auto& t : tracks)
        {
            applyInputMode (t);
            if (t.type == "audio" && t.input >= 0 && t.input < hwIn)
            {
                graph.addConnection ({ { input->nodeID, t.input }, { t.in->nodeID, 0 } });
                if (t.stereo && t.input + 1 < hwIn) graph.addConnection ({ { input->nodeID, t.input + 1 }, { t.in->nodeID, 1 } });
            }
            link (t.out, masterNode);
            for (auto it = t.sendNodes.begin(); it != t.sendNodes.end();)  // sends to returns that no longer exist
            {
                auto* r = trackById (it->first);
                if (r && r->type == "return" && t.sends.count (it->first)) { ++it; continue; }
                graph.removeNode (it->second->nodeID);
                it = t.sendNodes.erase (it);
            }
            if (t.type == "return") continue;
            for (auto& [ret, g] : t.sends)
            {
                auto* r = trackById (ret);
                if (! r || r->type != "return") continue;
                auto& sn = t.sendNodes[ret];
                if (! sn) sn = graph.addNode (std::make_unique<GainNode>());
                gainOf (sn)->gain = g;
                link (t.out, sn);
                link (sn, r->in);
            }
        }
        link (masterNode, output);
        for (auto& [uid, i] : info)
        {
            auto n = nodeById (uid);
            if (! n) continue;
            if (i.scTrack != 0)
            {
                if (auto* src = trackById (i.scTrack); src && src->id != i.track) link (src->out, n, 1);
                else i.scTrack = 0;
            }
            if (! isUserNode (n)) continue;  // track in/out have their own meters
            auto& m = meters[uid];
            if (! m) m = graph.addNode (std::make_unique<MeterSink>());
            link (n, m);
        }
    }

    void applyInputMode (Track& t)
    {
        auto& a = tin (t);
        a.inputMode = t.type == "return" ? 2 : t.input < 0 ? 0 : t.stereo ? 2 : 1;
    }

    void dropMeter (uint32 uid)
    {
        if (auto it = meters.find (uid); it != meters.end()) { graph.removeNode (it->second->nodeID); meters.erase (it); }
    }

    std::vector<std::tuple<uint32, uint32, int>> userLinks()
    {
        std::set<std::tuple<uint32, uint32, int>> s;
        for (auto& c : graph.getConnections())
        {
            auto a = info.find (c.source.nodeID.uid), b = info.find (c.destination.nodeID.uid);
            if (a != info.end() && b != info.end() && a->second.track == b->second.track)  // cross-track sidechains are not cables
                s.insert ({ c.source.nodeID.uid, c.destination.nodeID.uid, c.destination.channelIndex >= 2 ? 1 : 0 });
        }
        return { s.begin(), s.end() };
    }

    //==========================================================================
    // Tracks
    static String paletteColour (uint32 id)
    {
        static const char* p[] = { "#ff6a3d", "#64d2ff", "#30d158", "#bf5af2", "#ffd60a", "#ff375f", "#5e5ce6", "#ac8e68" };
        return p[(id - 1) % 8];
    }

    Track& makeTrack (uint32 id, const String& name, const String& type, bool defaultLink = true)
    {
        Track t;
        t.id = id; nextTrackId = jmax (nextTrackId, id + 1);
        t.name = name; t.type = type; t.colour = paletteColour (id);
        t.in = graph.addNode (std::make_unique<TrackInNode>());
        t.out = graph.addNode (std::make_unique<TrackOutNode>());
        auto& a = tin (t); auto& o = tout (t);
        a.transport = &transport; a.rec.thread = &diskThread;
        o.transport = &transport; o.head = &a; o.anySolo = &anySolo; o.rec.thread = &diskThread;
        o.soloSafe = type == "return";  // returns stay audible when something is soloed
        info[t.in->nodeID.uid] = { "in", {}, 80, 200, false, {}, id, 0 };
        info[t.out->nodeID.uid] = { "out", {}, 920, 200, false, {}, id, 0 };
        if (defaultLink) link (t.in, t.out);
        tracks.push_back (std::move (t));
        applyInputMode (tracks.back());
        return tracks.back();
    }

    String uniqueTrackName (const String& base)
    {
        auto taken = [&] (const String& n) { for (auto& t : tracks) if (t.name == n) return true; return false; };
        if (! taken (base)) return base;
        for (int i = 2;; ++i) if (! taken (base + " " + String (i))) return base + " " + String (i);
    }

    void addTrack (const String& kind)
    {
        const bool ret = kind == "return", voice = kind == "voice";
        auto& t = makeTrack (nextTrackId, uniqueTrackName (ret ? "Retorno" : voice ? "Voz" : "Audio"), ret ? "return" : "audio");
        if (voice) { t.input = 0; tin (t).monitor = true; }
        else if (! ret) { t.input = -1; tin (t).monitor = false; }
        const uint32 id = t.id;
        record (obj ({ { "op", "trackRemove" }, { "track", (int) id } }));
        wireAll();
    }

    void removeTrack (uint32 id)
    {
        auto* t = trackById (id);
        if (! t) return;
        auto xml = trackXml (*t);
        xml->setAttribute ("index", indexOf (id));
        for (auto& o : tracks)  // sends into this return, and sidechains taken from this track
            if (o.sends.count (id)) setSend (o, id, -1.0f);
        for (auto& [uid, i] : info) if (i.scTrack == id) uSetSc (nodeById (uid), 0);
        record (obj ({ { "op", "trackRestore" }, { "xml", xml->toString() } }));
        destroyTrack (id);
        wireAll();
    }

    void destroyTrack (uint32 id)
    {
        auto* t = trackById (id);
        if (! t) return;
        t->autos.clear();
        pushAutos (true);
        tin (*t).setClips (nullptr);
        for (auto it = info.begin(); it != info.end();)
        {
            if (it->second.track != id) { ++it; continue; }
            auto n = nodeById (it->first);
            if (n && onNodeGone) onNodeGone (n->getProcessor());
            dropMeter (it->first);
            if (n) graph.removeNode (n->nodeID);
            it = info.erase (it);
        }
        for (auto& [r, n] : t->sendNodes) graph.removeNode (n->nodeID);
        tracks.erase (tracks.begin() + indexOf (id));
        updateSolo();
        refreshToucher();
    }

    int indexOf (uint32 id) const { for (int i = 0; i < (int) tracks.size(); ++i) if (tracks[(size_t) i].id == id) return i; return -1; }

    void moveTrack (uint32 id, int index)
    {
        const int from = indexOf (id);
        if (from < 0) return;
        index = jlimit (0, (int) tracks.size() - 1, index);
        if (index == from) return;
        record (obj ({ { "op", "order" }, { "track", (int) id }, { "index", from } }));
        auto t = std::move (tracks[(size_t) from]);
        tracks.erase (tracks.begin() + from);
        tracks.insert (tracks.begin() + index, std::move (t));
    }

    void setTrackProp (Track& t, const String& key, const var& v)
    {
        auto& a = tin (t); auto& o = tout (t);
        auto undoable = [&] (const var& old) { record (obj ({ { "op", "track" }, { "track", (int) t.id }, { "key", key }, { "value", old } })); };
        if      (key == "volume") o.volume = dbToGain (v);
        else if (key == "pan")    o.pan = jlimit (-1.0f, 1.0f, (float) (double) v);
        else if (key == "inGain") a.gain = (float) Decibels::decibelsToGain ((double) v);
        else if (key == "name")   { undoable (t.name); t.name = v.toString().trim().substring (0, 40); if (t.name.isEmpty()) t.name = "Pista"; }
        else if (key == "colour") { undoable (t.colour); t.colour = v.toString(); }
        else if (key == "input")  { undoable (t.input); t.input = (int) v; wireAll(); }
        else if (key == "stereo") { undoable (t.stereo); t.stereo = (bool) v; wireAll(); }
        else if (key == "mute")   { undoable (o.mute.load()); o.mute = (bool) v; }
        else if (key == "solo")   { undoable (o.solo.load()); o.solo = (bool) v; updateSolo(); }
        else if (key == "arm")    { undoable (a.armed.load()); a.armed = (bool) v; if ((bool) v && t.input >= 0) a.monitor = true; }
        else if (key == "monitor")   { undoable (a.monitor.load()); a.monitor = (bool) v; }
        else if (key == "recordWet") { undoable (a.recordWet.load()); a.recordWet = (bool) v; }
    }

    void updateSolo() { bool any = false; for (auto& t : tracks) any |= tout (t).solo.load(); anySolo = any; }

    // gain < 0 removes the send
    void setSend (Track& t, uint32 ret, float gain)
    {
        const bool existed = t.sends.count (ret) > 0;
        if (rec) record (obj ({ { "op", "send" }, { "track", (int) t.id }, { "ret", (int) ret }, { "gain", existed ? t.sends[ret] : -1.0f } }));
        if (gain < 0) t.sends.erase (ret); else t.sends[ret] = gain;
        if (! existed || gain < 0) wireAll();
        else if (auto it = t.sendNodes.find (ret); it != t.sendNodes.end()) gainOf (it->second)->gain = gain;
    }

    //==========================================================================
    // Automation lanes
    uint32 nextLaneId = 1;
    std::deque<std::shared_ptr<const AutoList>> retiredAutos;

    // Rebuilds what the audio thread reads. skipNodes/skipTrack: nodes about to be destroyed must not be referenced.
    void pushAutos (bool settle = false, uint32 skipTrack = 0, uint32 skipNode = 0)
    {
        auto list = std::make_shared<AutoList>();
        for (auto& t : tracks)
            for (auto& l : t.autos)
            {
                if (l.pts.empty() || (skipTrack && t.id == skipTrack && l.node != 0) || (skipNode && l.node == skipNode)) continue;
                AutoRT a; a.pts = l.pts;
                if (l.node == 0) { a.kind = l.param == -1 ? 1 : 2; a.target = l.param == -1 ? &tout (t).volume : &tout (t).pan; }
                else if (auto n = nodeById (l.node); n && isUserNode (n) && ! info[l.node].missing)
                {
                    auto& ps = n->getProcessor()->getParameters();
                    if (l.param < 0 || l.param >= ps.size()) continue;
                    a.param = ps[l.param];
                }
                else continue;
                list->push_back (std::move (a));
            }
        if (auto old = std::atomic_load (&engine.autos)) retiredAutos.push_back (old);
        while (retiredAutos.size() > 16) retiredAutos.pop_front();
        std::atomic_store (&engine.autos, std::shared_ptr<const AutoList> (list));
        // shortcut: wait out the block that may still hold the old list before a node dies; upgrade to an epoch counter if removals ever feel slow
        if (settle) Thread::sleep (15);
    }

    void dropAutosFor (uint32 uid)
    {
        bool any = false;
        for (auto& t : tracks) for (auto& l : t.autos) any |= l.node == uid;
        if (any) pushAutos (true, 0, uid);
    }

    void addLane (Track& t, uint32 node, int param)
    {
        for (auto& l : t.autos) if (l.node == node && l.param == param) return;
        Track::Lane l; l.id = nextLaneId++; l.node = node; l.param = param;
        float v = 0.5f;
        if (node == 0) v = param == -1 ? (Decibels::gainToDecibels (tout (t).volume.load(), -60.0f) + 60.0f) / 66.0f : (tout (t).pan.load() + 1.0f) / 2.0f;
        else if (auto n = nodeById (node)) { auto& ps = n->getProcessor()->getParameters(); if (param >= 0 && param < ps.size()) v = ps[param]->getValue(); }
        l.pts.push_back ({ 0, jlimit (0.0f, 1.0f, v) });
        t.autos.push_back (l);
    }

    void setLanePoints (Track& t, uint32 lane, const var& pts)
    {
        for (auto& l : t.autos)
        {
            if (l.id != lane) continue;
            l.pts.clear();
            if (auto* arr = pts.getArray())
                for (auto& p : *arr) l.pts.push_back ({ jmax ((int64) 0, (int64) (double) p[0]), jlimit (0.0f, 1.0f, (float) (double) p[1]) });
            std::sort (l.pts.begin(), l.pts.end(), [] (auto& a, auto& b) { return a.t < b.t; });
        }
    }

    String laneName (const Track& t, const Track::Lane& l)
    {
        if (l.node == 0) return l.param == -1 ? "Volumen" : "Panorama";
        auto n = nodeById (l.node);
        if (! n || ! info.count (l.node)) return "(sin plugin)";
        auto& ps = n->getProcessor()->getParameters();
        return info[l.node].desc.name + " · " + (l.param >= 0 && l.param < ps.size() ? ps[l.param]->getName (40) : String ("?"));
    }

    var lanesState (const Track& t)
    {
        Array<var> out;
        for (auto& l : t.autos)
        {
            Array<var> pts;
            for (auto& p : l.pts) pts.add (Array<var> { (double) p.t, p.v });
            out.add (obj ({ { "id", (int) l.id }, { "node", (int) l.node }, { "param", l.param }, { "name", laneName (t, l) }, { "pts", pts } }));
        }
        return out;
    }

    std::unique_ptr<XmlElement> autosXml (const Track& t)
    {
        auto e = std::make_unique<XmlElement> ("AUTOS");
        for (auto& l : t.autos)
        {
            auto* a = e->createNewChildElement ("AUTO");
            a->setAttribute ("id", (int) l.id); a->setAttribute ("node", (int) l.node); a->setAttribute ("param", l.param);
            for (auto& p : l.pts) { auto* q = a->createNewChildElement ("P"); q->setAttribute ("t", String (p.t)); q->setAttribute ("v", p.v); }
        }
        return e;
    }

    void autosFromXml (Track& t, const XmlElement& e, const std::map<int, NodePtr>* remap)
    {
        t.autos.clear();
        for (auto* a : e.getChildWithTagNameIterator ("AUTO"))
        {
            Track::Lane l;
            l.id = (uint32) a->getIntAttribute ("id"); nextLaneId = jmax (nextLaneId, l.id + 1);
            l.node = (uint32) a->getIntAttribute ("node"); l.param = a->getIntAttribute ("param");
            if (l.node != 0 && remap)  // saved uids belong to the previous session
            {
                auto it = remap->find ((int) l.node);
                if (it == remap->end()) continue;
                l.node = it->second->nodeID.uid;
            }
            for (auto* q : a->getChildWithTagNameIterator ("P")) l.pts.push_back ({ q->getStringAttribute ("t").getLargeIntValue(), (float) q->getDoubleAttribute ("v") });
            t.autos.push_back (l);
        }
    }

    void recordAutos (const Track& t) { record (obj ({ { "op", "autos" }, { "track", (int) t.id }, { "xml", autosXml (t)->toString() } })); }

    void sendParams (const NodePtr& n)
    {
        if (! emit || ! isUserNode (n)) return;
        Array<var> list;
        auto& ps = n->getProcessor()->getParameters();
        for (int i = 0; i < ps.size() && i < 512; ++i)
            if (ps[i]->isAutomatable()) list.add (obj ({ { "i", i }, { "name", ps[i]->getName (40) } }));
        emit ("params", obj ({ { "node", (int) n->nodeID.uid }, { "list", list } }));
    }

    //==========================================================================
    // Clips: memory-mapped WAVs inside the project's Audio folder
    std::map<String, std::shared_ptr<MemoryMappedAudioFormatReader>> readers;
    std::deque<std::shared_ptr<const ClipList>> retired;  // the audio thread may still hold the previous lists for a block
    std::map<String, String> peakCache;

    std::shared_ptr<MemoryMappedAudioFormatReader> readerFor (const String& name)
    {
        const auto f = audioDir().getChildFile (name);
        if (! f.isAChildOf (audioDir())) return nullptr;
        auto& r = readers[f.getFullPathName()];
        if (r) return r;
        WavAudioFormat wav;
        std::unique_ptr<MemoryMappedAudioFormatReader> m (wav.createMemoryMappedReader (f));
        if (m && m->mapEntireFile()) r.reset (m.release());
        return r;
    }

    void pushClips (Track& t)
    {
        auto list = std::make_shared<ClipList>();
        for (auto& k : t.clips)
            if (auto r = readerFor (k.file))
            {
                ClipData d;
                d.start = k.start; d.length = k.length; d.offset = k.offset; d.gain = k.gain; d.reader = r;
                d.fadeIn = jmin (k.fadeIn, k.length); d.fadeOut = jmin (k.fadeOut, k.length); d.curveIn = k.curveIn; d.curveOut = k.curveOut;
                list->push_back (d);
            }
        if (auto old = tin (t).getClips()) retired.push_back (old);
        while (retired.size() > 32) retired.pop_front();
        tin (t).setClips (list);
        refreshToucher();
    }

    // Keeps the pages of whatever is about to play warm, so the audio thread never waits for the disk.
    struct Toucher final : TimeSliceClient
    {
        Host& host;
        explicit Toucher (Host& h) : host (h) {}
        int useTimeSlice() override { host.touchAhead(); return 25; }
    };
    Toucher toucher { *this };
    CriticalSection touchLock;
    std::vector<std::shared_ptr<const ClipList>> touchLists;

    void refreshToucher()
    {
        std::vector<std::shared_ptr<const ClipList>> l;
        for (auto& t : tracks) if (auto c = tin (t).getClips()) l.push_back (c);
        const ScopedLock sl (touchLock);
        touchLists = std::move (l);
    }

    void touchAhead()
    {
        std::vector<std::shared_ptr<const ClipList>> lists;
        { const ScopedLock sl (touchLock); lists = touchLists; }
        const auto pos = transport.pos.load(), ahead = (int64) (transport.sampleRate * 4);
        for (auto& l : lists)
            for (auto& c : *l)
            {
                const auto s0 = jmax (pos, c.start), s1 = jmin (pos + ahead, c.start + c.length);
                for (auto s = s0; s < s1; s += 1024) c.reader->touchSample (c.offset + s - c.start);
            }
    }

    std::unique_ptr<XmlElement> clipsXml (const Track& t)
    {
        auto e = std::make_unique<XmlElement> ("CLIPS");
        for (auto& k : t.clips)
        {
            auto* c = e->createNewChildElement ("CLIP");
            c->setAttribute ("id", (int) k.id); c->setAttribute ("file", k.file);
            c->setAttribute ("start", String (k.start)); c->setAttribute ("length", String (k.length));
            c->setAttribute ("offset", String (k.offset)); c->setAttribute ("gain", k.gain);
            c->setAttribute ("fadeIn", String (k.fadeIn)); c->setAttribute ("fadeOut", String (k.fadeOut));
            c->setAttribute ("curveIn", k.curveIn); c->setAttribute ("curveOut", k.curveOut);
        }
        return e;
    }

    void clipsFromXml (Track& t, const XmlElement& e)
    {
        t.clips.clear();
        for (auto* c : e.getChildWithTagNameIterator ("CLIP"))
        {
            Clip k;
            k.id = (uint32) c->getIntAttribute ("id"); nextClipId = jmax (nextClipId, k.id + 1);
            k.file = c->getStringAttribute ("file");
            k.start = c->getStringAttribute ("start").getLargeIntValue(); k.length = c->getStringAttribute ("length").getLargeIntValue();
            k.offset = c->getStringAttribute ("offset").getLargeIntValue(); k.gain = (float) c->getDoubleAttribute ("gain", 1.0);
            k.fadeIn = c->getStringAttribute ("fadeIn").getLargeIntValue(); k.fadeOut = c->getStringAttribute ("fadeOut").getLargeIntValue();
            k.curveIn = c->getIntAttribute ("curveIn", 1); k.curveOut = c->getIntAttribute ("curveOut", 1);
            if (k.length > 0) t.clips.push_back (k);
        }
    }

    void recordClips (const Track& t) { record (obj ({ { "op", "clips" }, { "track", (int) t.id }, { "xml", clipsXml (t)->toString() } })); }

    template <typename Fn> void editClip (const var& c, Fn&& fn)
    {
        auto* t = trackById ((uint32) (int) c["track"]);
        if (! t) return;
        for (auto& k : t->clips)
            if (k.id == (uint32) (int) c["clip"]) { recordClips (*t); fn (k); pushClips (*t); return; }
    }

    // Move in time, and optionally to another track (same file, same id).
    void moveClip (const var& c)
    {
        auto* src = trackById ((uint32) (int) c["track"]);
        auto* dst = c.hasProperty ("toTrack") ? trackById ((uint32) (int) c["toTrack"]) : src;
        if (! src || ! dst || dst->type != "audio") dst = src;
        const auto start = jmax ((int64) 0, (int64) (double) c["start"]);
        for (auto it = src->clips.begin(); it != src->clips.end(); ++it)
        {
            if (it->id != (uint32) (int) c["clip"]) continue;
            recordClips (*src);
            if (dst != src) recordClips (*dst);
            Clip k = *it;
            k.start = start;
            if (dst == src) { it->start = start; pushClips (*src); return; }
            src->clips.erase (it);
            dst->clips.push_back (k);
            pushClips (*src); pushClips (*dst);
            return;
        }
    }

    void pasteClip (const var& c)
    {
        auto* t = trackById ((uint32) (int) c["track"]);
        if (! t || t->type != "audio" || ! readerFor (c["file"].toString())) return;
        Clip k;
        k.id = nextClipId++; k.file = c["file"].toString();
        k.start = jmax ((int64) 0, (int64) (double) c["start"]); k.length = jmax ((int64) 1, (int64) (double) c["length"]);
        k.offset = jmax ((int64) 0, (int64) (double) c["offset"]); k.gain = (float) Decibels::decibelsToGain ((double) c["gainDb"], -60.0);
        k.fadeIn = (int64) (double) c["fadeIn"]; k.fadeOut = (int64) (double) c["fadeOut"]; k.curveIn = (int) c["curveIn"]; k.curveOut = (int) c["curveOut"];
        recordClips (*t);
        t->clips.push_back (k);
        pushClips (*t);
    }

    String nodeClipboard;
    void pasteNode (const var& c)
    {
        auto e = parseXML (nodeClipboard);
        auto* t = trackById ((uint32) (int) c["track"]);
        if (! e || ! t) return;
        e->setAttribute ("x", (double) c["x"]); e->setAttribute ("y", (double) c["y"]);
        e->removeAttribute ("scTrack");
        if (auto n = nodeFromXml (*e, t->id))
        {
            record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
            wireAll();
        }
    }

    void trimClip (Clip& k, int64 start, int64 offset, int64 length)
    {
        auto r = readerFor (k.file);
        const int64 total = r ? r->lengthInSamples : k.offset + k.length;
        offset = jlimit ((int64) 0, jmax ((int64) 0, total - 1), offset);
        k.start = jmax ((int64) 0, start);
        k.offset = offset;
        k.length = jlimit ((int64) 1, total - offset, length);
    }

    void removeClip (const var& c)
    {
        auto* t = trackById ((uint32) (int) c["track"]);
        if (! t) return;
        for (auto it = t->clips.begin(); it != t->clips.end(); ++it)
            if (it->id == (uint32) (int) c["clip"]) { recordClips (*t); t->clips.erase (it); pushClips (*t); return; }
    }

    void splitClip (const var& c)
    {
        auto* t = trackById ((uint32) (int) c["track"]);
        const auto at = (int64) (double) c["at"];
        if (! t) return;
        for (size_t i = 0; i < t->clips.size(); ++i)
        {
            auto k = t->clips[i];
            if (k.id != (uint32) (int) c["clip"] || at <= k.start || at >= k.start + k.length) continue;
            recordClips (*t);
            Clip right = k;
            right.id = nextClipId++;
            right.start = at; right.offset = k.offset + (at - k.start); right.length = k.start + k.length - at;
            t->clips[i].length = at - k.start;
            t->clips.push_back (right);
            pushClips (*t);
            return;
        }
    }

    void sendPeaks (const String& file)
    {
        if (! emit) return;
        auto it = peakCache.find (file);
        if (it == peakCache.end())
        {
            const auto f = audioDir().getChildFile (file);
            std::unique_ptr<AudioFormatReader> r (f.isAChildOf (audioDir()) ? audioFormats.createReaderFor (f) : nullptr);
            if (! r) { emit ("toast", "No se pudo leer la onda de " + file); return; }
            constexpr int block = 256;
            const auto total = r->lengthInSamples;
            MemoryBlock data ((size_t) (total / block + 1));
            auto* out = static_cast<uint8*> (data.getData());
            AudioBuffer<float> buf ((int) r->numChannels, block * 64);
            for (int64 pos = 0, idx = 0; pos < total; pos += buf.getNumSamples())
            {
                const int n = (int) jmin ((int64) buf.getNumSamples(), total - pos);
                r->read (&buf, 0, n, pos, true, true);
                for (int b = 0; b < n; b += block, ++idx)
                {
                    float pk = 0;
                    for (int ch = 0; ch < buf.getNumChannels(); ++ch) pk = jmax (pk, buf.getMagnitude (ch, b, jmin (block, n - b)));
                    out[idx] = (uint8) jlimit (0, 255, (int) (std::sqrt (pk) * 255.0f));  // sqrt: quiet passages still show
                }
            }
            it = peakCache.emplace (file, Base64::toBase64 (data.getData(), data.getSize())).first;  // standard base64: the page decodes it with atob
        }
        emit ("peaks", obj ({ { "file", file }, { "block", 256 }, { "data", it->second } }));
    }

    //==========================================================================
    // Import: decode anything JUCE reads, resample to the project rate, keep it as a WAV inside the project.
    void importAudio (uint32 trackId, int64 at)
    {
        chooser = std::make_unique<FileChooser> ("Importar audio", File::getSpecialLocation (File::userMusicDirectory),
                                                 "*.wav;*.mp3;*.flac;*.ogg;*.aif;*.aiff");
        chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles | FileBrowserComponent::canSelectMultipleItems,
                              [this, trackId, at] (const FileChooser& fc)
        {
            auto files = fc.getResults();
            if (files.isEmpty()) return;
            if (emit) emit ("toast", "Importando " + String (files.size()) + (files.size() == 1 ? " archivo..." : " archivos..."));
            const double rate = projectRate;
            const File dir = audioDir();
            dir.createDirectory();
            importPool.addJob ([this, files, rate, dir, trackId, at, lifetime = std::weak_ptr<int> (scanCallbacks)]
            {
                int64 cursor = at;
                for (auto& src : files)
                {
                    int64 frames = 0;
                    const File dst = dir.getNonexistentChildFile (File::createLegalFileName (src.getFileNameWithoutExtension()), ".wav");
                    const bool ok = convertAudio (src, dst, rate, frames);
                    MessageManager::callAsync ([this, ok, dst, src, cursor, frames, trackId, lifetime]
                    {
                        if (lifetime.expired()) return;
                        if (! ok) { if (emit) emit ("toast", "No se pudo importar " + src.getFileName()); return; }
                        auto* t = trackById (trackId);
                        if (! t || dst.getParentDirectory() != audioDir()) return;
                        userStep ([&] { recordClips (*t); Clip k; k.id = nextClipId++; k.file = dst.getFileName(); k.start = cursor; k.length = frames; t->clips.push_back (k); pushClips (*t); });
                        queueSave();
                        sendState();
                    });
                    cursor += frames;
                }
            });
        });
    }

    bool convertAudio (const File& src, const File& dst, double rate, int64& frames)
    {
        std::unique_ptr<AudioFormatReader> r (audioFormats.createReaderFor (src));
        if (! r || r->lengthInSamples <= 0) return false;
        const int chans = (int) jlimit (1u, 2u, r->numChannels);
        const double srcRate = r->sampleRate;
        frames = (int64) ((double) r->lengthInSamples * rate / srcRate);
        AudioFormatReaderSource source (r.release(), true);
        ResamplingAudioSource rs (&source, false, chans);
        rs.setResamplingRatio (srcRate / rate);
        rs.prepareToPlay (8192, rate);
        auto stream = dst.createOutputStream();
        if (! stream) return false;
        WavAudioFormat wav;
        std::unique_ptr<AudioFormatWriter> w (wav.createWriterFor (stream.get(), rate, (unsigned int) chans, 24, {}, 0));
        if (! w) return false;
        stream.release();
        AudioBuffer<float> buf (chans, 8192);
        for (int64 done = 0; done < frames;)
        {
            const int n = (int) jmin ((int64) 8192, frames - done);
            AudioSourceChannelInfo ci (&buf, 0, n);
            rs.getNextAudioBlock (ci);
            if (! w->writeFromAudioSampleBuffer (buf, 0, n)) return false;
            done += n;
        }
        return true;
    }

    //==========================================================================
    // Transport and recording
    struct Take { uint32 track; File file; bool wet; };
    std::vector<Take> takes;
    int64 recStartPos = 0;

    void stopTransport (bool rewindIfStopped = true)
    {
        if (transport.recording) stopRecording();
        if (! transport.playing && rewindIfStopped) transport.seekTo = transport.looping ? transport.loopStart.load() : 0;
        transport.playing = false;
    }

    void startRecording()
    {
        if (transport.recording) return;
        auto* dev = devices.getCurrentAudioDevice();
        if (! dev) return;
        const double sr = dev->getCurrentSampleRate();
        audioDir().createDirectory();
        takes.clear();
        for (auto& t : tracks)
        {
            auto& a = tin (t);
            if (t.type != "audio" || ! a.armed) continue;
            const auto f = audioDir().getNonexistentChildFile (File::createLegalFileName (t.name) + " toma", ".wav");
            const bool wet = a.recordWet;
            const bool ok = wet ? tout (t).rec.start (f, sr, 2) : a.rec.start (f, sr, t.stereo ? 2 : 1);
            if (ok) takes.push_back ({ t.id, f, wet });
        }
        if (takes.empty()) { if (emit) emit ("toast", String (CharPointer_UTF8 ("Arma una pista (\xe2\x97\x8f) para grabar"))); return; }
        const auto pending = transport.seekTo.load();
        recStartPos = pending >= 0 ? pending : transport.pos.load();
        transport.recording = true;
        transport.playing = true;
    }

    void stopRecording()
    {
        if (! transport.recording) return;
        transport.recording = false;
        int64 latency = 0;
        if (auto* dev = devices.getCurrentAudioDevice()) latency = dev->getInputLatencyInSamples() + dev->getOutputLatencyInSamples();
        userStep ([&]
        {
            for (auto& tk : takes)
            {
                auto* t = trackById (tk.track);
                const int64 frames = t ? (tk.wet ? tout (*t).rec.stop() : tin (*t).rec.stop()) : 0;
                if (! t || frames <= 0) { tk.file.deleteFile(); continue; }
                recordClips (*t);
                Clip k; k.id = nextClipId++; k.file = tk.file.getFileName(); k.start = recStartPos - latency; k.length = frames;  // line up with what you heard
                if (k.start < 0) { k.offset = -k.start; k.length -= k.offset; k.start = 0; }
                if (k.length > 0) t->clips.push_back (k);
                pushClips (*t);
            }
        });
        takes.clear();
    }

    void toggleMixRecording (bool on)
    {
        if (! on)
        {
            master().rec.stop();
            if (emit) emit ("toast", String (CharPointer_UTF8 ("Mezcla guardada en M\xc3\xbasica\\VOCAL LIVE")));
            return;
        }
        auto* dev = devices.getCurrentAudioDevice();
        auto f = File::getSpecialLocation (File::userMusicDirectory).getChildFile ("VOCAL LIVE")
                     .getChildFile ("Mezcla " + Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S") + ".wav");
        if (dev && master().rec.start (f, dev->getCurrentSampleRate(), 2)) mixRecStart = Time::getCurrentTime();
        else if (emit) emit ("toast", "No se pudo empezar a grabar");
    }

    //==========================================================================
    // Patcher nodes
    void addNode (const var& c)
    {
        auto* t = trackById ((uint32) (int) c["track"]);
        if (! t) return;
        NodePtr n;
        const String kind = c["kind"];
        if (kind == "gain" || kind == "music" || kind == "duck")
        {
            const bool music = kind == "music";
            n = music ? graph.addNode (std::make_unique<MusicNode>())
              : kind == "duck" ? graph.addNode (std::make_unique<DuckNode>()) : graph.addNode (std::make_unique<GainNode>());
            info[n->nodeID.uid] = { kind, {}, c["x"], c["y"], false, {}, t->id, 0 };
            record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
            if (music) { gainOf (n)->gain = 0.5f; uLink (n, t->out, 0); MessageManager::callAsync ([this, n] { chooseMusic (n); }); }
        }
        else
            for (auto& d : known.getTypes())
                if (d.createIdentifierString() == c["id"].toString())
                {
                    n = insertPlugin (d, nullptr, false, c["x"], c["y"], t->id);
                    if (n) record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
                    break;
                }
        if (! n) return;
        if (c.hasProperty ("splice"))  // dropped onto a cable: splice it in
        {
            auto a = nodeById ((uint32) (int) c["splice"]["src"]), b = nodeById ((uint32) (int) c["splice"]["dst"]);
            const int port = (int) c["splice"]["port"];
            uUnlink (a, b, port); uLink (a, n, 0); uLink (n, b, port);
        }
        else if (c["append"])  // dropped on a track: goes last, just before the track output
        {
            std::vector<uint32> feeders;
            for (auto& [s, d, p] : userLinks()) if (d == t->out->nodeID.uid && p == 0) feeders.push_back (s);
            for (auto s : feeders) { uUnlink (nodeById (s), t->out, 0); uLink (nodeById (s), n, 0); }
            if (feeders.empty()) uLink (t->in, n, 0);
            uLink (n, t->out, 0);
        }
        if (c.hasProperty ("sc")) uSetSc (n, (uint32) (int) c["sc"]);  // dragged from a sidechain port in Mezcla
        wireAll();
    }

    NodePtr insertPlugin (const PluginDescription& d, const MemoryBlock* state, bool bypass, double x, double y, uint32 track)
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
        info[n->nodeID.uid] = { "plugin", d, x, y, false, {}, track, 0 };
        return n;
    }

    NodePtr restorePlugin (const PluginDescription& d, const MemoryBlock& state, bool bypass, double x, double y, uint32 track)
    {
        if (auto n = insertPlugin (d, &state, bypass, x, y, track)) return n;
        // Keep the original state and both cable destinations so the next launch can retry.
        auto n = graph.addNode (std::make_unique<MissingPluginNode> (d.isInstrument));
        n->setBypassed (bypass);
        info[n->nodeID.uid] = { "plugin", d, x, y, true, state, track, 0 };
        return n;
    }

    void removeNode (const NodePtr& n)
    {
        if (! isUserNode (n)) return;
        dropAutosFor (n->nodeID.uid);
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

    void openEditor (const NodePtr& n)
    {
        if (n && info.count (n->nodeID.uid) && info[n->nodeID.uid].kind == "plugin" && ! info[n->nodeID.uid].missing && onOpenEditor)
            onOpenEditor (n->nodeID.uid, n->getProcessor());
    }

    //==========================================================================
    // (De)serialisation
    std::unique_ptr<XmlElement> nodeXml (uint32 uid)
    {
        auto it = info.find (uid);
        auto n = nodeById (uid);
        if (it == info.end() || ! n) return nullptr;
        auto& i = it->second;
        auto e = std::make_unique<XmlElement> ("NODE");
        e->setAttribute ("uid", (int) uid); e->setAttribute ("kind", i.kind); e->setAttribute ("track", (int) i.track);
        e->setAttribute ("x", i.x); e->setAttribute ("y", i.y);
        e->setAttribute ("bypass", n->isBypassed());
        if (i.scTrack) e->setAttribute ("scTrack", (int) i.scTrack);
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

    // Re-creates a user node (not in/out) from its saved XML, inside `track` (0 = the track saved in the XML).
    NodePtr nodeFromXml (const XmlElement& e, uint32 track = 0)
    {
        const String kind = e.getStringAttribute ("kind");
        const double x = e.getDoubleAttribute ("x"), y = e.getDoubleAttribute ("y");
        if (track == 0) track = (uint32) e.getIntAttribute ("track");
        if (! trackById (track)) return nullptr;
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
                n = restorePlugin (d, m, e.getBoolAttribute ("bypass"), x, y, track);
            }
        }
        if (! n) return nullptr;
        if (kind != "plugin") info[n->nodeID.uid] = { kind, {}, x, y, false, {}, track, 0 };
        info[n->nodeID.uid].scTrack = (uint32) e.getIntAttribute ("scTrack");
        return n;
    }

    // A track's patcher: its nodes (in/out included, for positions) and the cables between them.
    std::unique_ptr<XmlElement> chainXml (const Track& t)
    {
        auto e = std::make_unique<XmlElement> ("CHAIN");
        for (auto& [uid, i] : info)
            if (i.track == t.id) if (auto ne = nodeXml (uid)) e->addChildElement (ne.release());
        for (auto& [a, b, port] : userLinks())
        {
            if (info[a].track != t.id) continue;
            auto* l = e->createNewChildElement ("LINK");
            l->setAttribute ("src", (int) a); l->setAttribute ("dst", (int) b);
            if (port) l->setAttribute ("port", port);
        }
        return e;
    }

    // Replaces a track's patcher. Understands old global patches too (mic/out = this track's in/out).
    std::map<int, NodePtr> loadChain (Track& t, const XmlElement& e, bool keepSidechains)
    {
        clearChain (t);
        std::map<int, NodePtr> remap;
        for (auto* ne : e.getChildWithTagNameIterator ("NODE"))
        {
            const String kind = ne->getStringAttribute ("kind");
            NodePtr n;
            if (kind == "in" || kind == "mic") n = t.in;
            else if (kind == "out") n = t.out;
            else n = nodeFromXml (*ne, t.id);
            if (! n) continue;
            auto& i = info[n->nodeID.uid];
            i.x = ne->getDoubleAttribute ("x", i.x); i.y = ne->getDoubleAttribute ("y", i.y);
            if (! keepSidechains) i.scTrack = 0;
            remap[ne->getIntAttribute ("uid")] = n;
        }
        bool any = false;
        for (auto* l : e.getChildWithTagNameIterator ("LINK"))
            if (remap.count (l->getIntAttribute ("src")) && remap.count (l->getIntAttribute ("dst")))
                any |= link (remap[l->getIntAttribute ("src")], remap[l->getIntAttribute ("dst")], l->getIntAttribute ("port"));
        if (! any) link (t.in, t.out);
        return remap;
    }

    void clearChain (Track& t)
    {
        pushAutos (true, t.id);
        for (auto it = info.begin(); it != info.end();)
        {
            auto n = nodeById (it->first);
            if (it->second.track != t.id || ! isUserNode (n)) { ++it; continue; }
            if (onNodeGone) onNodeGone (n->getProcessor());
            dropMeter (it->first);
            graph.removeNode (n->nodeID);
            it = info.erase (it);
        }
        unlink (t.in, t.out);
    }

    std::unique_ptr<XmlElement> trackXml (const Track& t)
    {
        auto e = std::make_unique<XmlElement> ("TRACK");
        auto& a = tin (t); auto& o = tout (t);
        e->setAttribute ("id", (int) t.id); e->setAttribute ("name", t.name); e->setAttribute ("type", t.type);
        e->setAttribute ("colour", t.colour); e->setAttribute ("input", t.input); e->setAttribute ("stereo", t.stereo);
        e->setAttribute ("inGain", a.gain.load()); e->setAttribute ("volume", o.volume.load()); e->setAttribute ("pan", o.pan.load());
        e->setAttribute ("mute", o.mute.load()); e->setAttribute ("solo", o.solo.load()); e->setAttribute ("arm", a.armed.load());
        e->setAttribute ("monitor", a.monitor.load()); e->setAttribute ("recordWet", a.recordWet.load());
        for (auto& [ret, g] : t.sends) { auto* s = e->createNewChildElement ("SEND"); s->setAttribute ("ret", (int) ret); s->setAttribute ("gain", g); }
        e->addChildElement (clipsXml (t).release());
        e->addChildElement (chainXml (t).release());
        e->addChildElement (autosXml (t).release());
        return e;
    }

    Track* trackFromXml (const XmlElement& e)
    {
        const auto id = (uint32) e.getIntAttribute ("id");
        if (id == 0 || trackById (id)) return nullptr;
        auto& t = makeTrack (id, e.getStringAttribute ("name", "Pista"), e.getStringAttribute ("type", "audio") == "return" ? "return" : "audio", false);
        auto& a = tin (t); auto& o = tout (t);
        t.colour = e.getStringAttribute ("colour", t.colour);
        t.input = e.getIntAttribute ("input", -1); t.stereo = e.getBoolAttribute ("stereo");
        a.gain = (float) e.getDoubleAttribute ("inGain", 1.0); o.volume = (float) e.getDoubleAttribute ("volume", 1.0);
        o.pan = (float) e.getDoubleAttribute ("pan"); o.mute = e.getBoolAttribute ("mute"); o.solo = e.getBoolAttribute ("solo");
        a.armed = e.getBoolAttribute ("arm"); a.monitor = e.getBoolAttribute ("monitor", t.input >= 0 || t.type == "return");
        a.recordWet = e.getBoolAttribute ("recordWet");
        for (auto* s : e.getChildWithTagNameIterator ("SEND")) t.sends[(uint32) s->getIntAttribute ("ret")] = (float) s->getDoubleAttribute ("gain", 0.25);
        if (auto* c = e.getChildByName ("CLIPS")) clipsFromXml (t, *c);
        std::map<int, NodePtr> remap;
        if (auto* ch = e.getChildByName ("CHAIN")) remap = loadChain (t, *ch, true);
        else link (t.in, t.out);
        auto* tp = trackById (id);
        if (auto* au = e.getChildByName ("AUTOS")) autosFromXml (*tp, *au, &remap);
        pushClips (*tp);
        updateSolo();
        return tp;
    }

    //==========================================================================
    // Chain presets: a whole patcher with every plugin's settings ("Voz en directo", "Rap con delay"...)
    void saveChainPreset (const Track& t, String name)
    {
        name = File::createLegalFileName (name.trim());
        if (name.isEmpty()) return;
        auto xml = chainXml (t);
        for (auto* ne : xml->getChildWithTagNameIterator ("NODE")) ne->removeAttribute ("scTrack");  // other projects have other tracks
        const bool ok = xml->writeTo (presetDir().getChildFile (name + ".xml"));
        if (emit) emit ("toast", ok ? "Cadena guardada: " + name : "No se pudo guardar la cadena: " + name);
    }

    void loadChainPreset (Track& t, const String& name)
    {
        auto xml = parseXML (presetDir().getChildFile (File::createLegalFileName (name) + ".xml"));
        if (! xml) { if (emit) emit ("toast", "No se encuentra la cadena " + name); return; }
        record (obj ({ { "op", "chain" }, { "track", (int) t.id }, { "xml", chainXml (t)->toString() } }));
        if (xml->hasTagName ("CHAIN") || xml->hasTagName ("PATCH")) loadChain (t, *xml, false);
        else  // v0.1 linear chain of SLOTs
        {
            clearChain (t);
            NodePtr prev = t.in;
            double x = 320;
            for (auto* e : xml->getChildWithTagNameIterator ("SLOT"))
            {
                PluginDescription d;
                if (auto* x2 = e->getChildByName ("PLUGIN"); x2 && d.loadFromXml (*x2))
                {
                    MemoryBlock m;
                    if (auto* st = e->getChildByName ("STATE")) m.fromBase64Encoding (st->getAllSubText());
                    if (auto n = restorePlugin (d, m, e->getBoolAttribute ("bypass"), x, 200, t.id)) { link (prev, n); prev = n; x += 240; }
                }
            }
            link (prev, t.out);
        }
        wireAll();
        if (emit) emit ("toast", "Cadena cargada: " + name);
    }

    //==========================================================================
    // Projects: Documents\VOCAL LIVE\Proyectos\<name>\project.vlive + Audio\. Everything saves itself.
    std::unique_ptr<XmlElement> projectXml()
    {
        auto e = std::make_unique<XmlElement> ("VOCALLIVE");
        e->setAttribute ("version", 1); e->setAttribute ("rate", projectRate); e->setAttribute ("bpm", transport.bpm.load());
        e->setAttribute ("looping", transport.looping.load()); e->setAttribute ("metronome", transport.metronome.load());
        e->setAttribute ("loopStart", String (transport.loopStart.load())); e->setAttribute ("loopEnd", String (transport.loopEnd.load()));
        e->setAttribute ("pos", String (transport.pos.load()));
        for (auto& t : tracks) e->addChildElement (trackXml (t).release());
        return e;
    }

    void clearProject()
    {
        stopTransport (false);
        for (auto& t : tracks) tin (t).setClips (nullptr);
        while (! tracks.empty()) destroyTrack (tracks.back().id);
        for (auto it = info.begin(); it != info.end();) { if (auto n = nodeById (it->first)) graph.removeNode (n->nodeID); it = info.erase (it); }
        for (auto& [u, m] : meters) graph.removeNode (m->nodeID);
        meters.clear();
        readers.clear(); peakCache.clear();
        undoStack.clear(); redoStack.clear(); moved.clear();
        nextTrackId = 1; nextClipId = 1;
        transport.seekTo = 0;
    }

    bool openProject (const File& dir)
    {
        auto xml = parseXML (dir.getChildFile ("project.vlive"));
        if (! xml || ! xml->hasTagName ("VOCALLIVE")) return false;
        if (projectDir.isDirectory()) saveAll();
        clearProject();
        projectDir = dir;
        projectRate = xml->getDoubleAttribute ("rate", transport.sampleRate);
        transport.bpm = xml->getDoubleAttribute ("bpm", 120); transport.looping = xml->getBoolAttribute ("looping");
        transport.metronome = xml->getBoolAttribute ("metronome");
        transport.loopStart = xml->getStringAttribute ("loopStart").getLargeIntValue();
        transport.loopEnd = xml->getStringAttribute ("loopEnd").getLargeIntValue();
        transport.seekTo = jmax ((int64) 0, xml->getStringAttribute ("pos").getLargeIntValue());
        for (auto* e : xml->getChildWithTagNameIterator ("TRACK")) trackFromXml (*e);
        if (tracks.empty()) addDefaultTracks();
        wireAll();
        pushAutos();
        props->setValue ("project", dir.getFullPathName());
        warnRate();
        return true;
    }

    void addDefaultTracks()
    {
        auto& voz = makeTrack (nextTrackId, "Voz", "audio");
        voz.input = 0; tin (voz).monitor = true;
        const auto vozId = voz.id;
        makeTrack (nextTrackId, "Instrumental", "audio").input = -1;
        tin (tracks.back()).monitor = false;
        const auto rev = makeTrack (nextTrackId, "Reverb", "return").id;
        const auto del = makeTrack (nextTrackId, "Delay", "return").id;
        if (auto* v = trackById (vozId)) { v->sends[rev] = 0.0f; v->sends[del] = 0.0f; }
    }

    void newProject (const String& name)
    {
        if (projectDir.isDirectory()) saveAll();
        clearProject();
        projectDir = projectsRoot().getNonexistentChildFile (File::createLegalFileName (name), "", false);
        projectDir.createDirectory();
        audioDir().createDirectory();
        projectRate = transport.sampleRate;
        transport.bpm = 120; transport.looping = false; transport.metronome = false; transport.loopStart = 0; transport.loopEnd = 0;
        addDefaultTracks();
        wireAll();
        props->setValue ("project", projectDir.getFullPathName());
        saveAll();
    }

    void createFirstProject()
    {
        newProject ("Mi primer proyecto");
        if (auto old = props->getXmlValue ("patch"); old && ! tracks.empty())  // bring the v0.3 patch into the voice track
        {
            loadChain (tracks.front(), *old, false);
            wireAll();
        }
        props->removeValue ("patch");
        saveAll();
    }

    void renameProject (const String& wanted)
    {
        const auto name = File::createLegalFileName (wanted.trim());
        if (name.isEmpty() || name == projectDir.getFileName()) return;
        const auto target = projectsRoot().getChildFile (name);
        if (target.exists()) { if (emit) emit ("toast", "Ya hay un proyecto con ese nombre"); return; }
        saveAll();
        // the clips are memory-mapped: let go of the files before moving the folder
        stopTransport (false);
        for (auto& t : tracks) tin (t).setClips (nullptr);
        refreshToucher();
        Thread::sleep (60);
        retired.clear(); readers.clear();
        const bool ok = projectDir.moveFileTo (target);
        if (ok) { projectDir = target; props->setValue ("project", target.getFullPathName()); }
        else if (emit) emit ("toast", "No se pudo renombrar el proyecto");
        for (auto& t : tracks) pushClips (t);
    }

    //==========================================================================
    // Undo / redo. Every user edit records its inverse ops; replaying a step records the inverse again,
    // so the same machinery gives redo. Re-created nodes get new uids, tracked in `moved`; tracks keep their ids.
    using Step = std::vector<var>;
    std::vector<Step> undoStack, redoStack;
    Step* rec = nullptr;
    std::map<uint32, uint32> moved;

    void record (const var& op) { if (rec) rec->push_back (op); }
    uint32 resolve (uint32 u) const { for (int guard = 0; moved.count (u) && guard < 1000; ++guard) u = moved.at (u); return u; }
    NodePtr nodeAt (const var& v) { return nodeById (resolve ((uint32) (int) v)); }

    template <typename Fn> void userStep (Fn&& fn)
    {
        if (rec) { fn(); return; }  // nested: part of the step already being recorded
        Step st;
        rec = &st; fn(); rec = nullptr;
        if (st.empty()) return;
        undoStack.push_back (std::move (st));
        if (undoStack.size() > 100) undoStack.erase (undoStack.begin());
        redoStack.clear();
    }

    void replay (std::vector<Step>& from, std::vector<Step>& to)
    {
        if (from.empty()) { if (emit) emit ("toast", &from == &undoStack ? "Nada que deshacer" : "Nada que rehacer"); return; }
        Step st = std::move (from.back()); from.pop_back();
        Step inv;
        rec = &inv;
        for (auto it = st.rbegin(); it != st.rend(); ++it) apply (*it);
        rec = nullptr;
        wireAll();
        pushAutos();
        if (! inv.empty()) to.push_back (std::move (inv));
    }

    void apply (const var& op)
    {
        const String t = op["op"];
        auto track = [&] { return trackById ((uint32) (int) op["track"]); };
        if      (t == "link")    uLink (nodeAt (op["src"]), nodeAt (op["dst"]), (int) op["port"]);
        else if (t == "unlink")  uUnlink (nodeAt (op["src"]), nodeAt (op["dst"]), (int) op["port"]);
        else if (t == "remove")  uRemove (nodeAt (op["node"]), false);
        else if (t == "move")    uMove (nodeAt (op["node"]), op["x"], op["y"]);
        else if (t == "bypass")  uBypass (nodeAt (op["node"]), (bool) op["value"]);
        else if (t == "sc")      uSetSc (nodeAt (op["node"]), (uint32) (int) op["track"]);
        else if (t == "restore")
        {
            auto e = parseXML (op["xml"].toString());
            if (auto n = e ? nodeFromXml (*e) : nullptr)
            {
                moved[(uint32) e->getIntAttribute ("uid")] = n->nodeID.uid;
                record (obj ({ { "op", "remove" }, { "node", (int) n->nodeID.uid } }));
            }
        }
        else if (t == "clips")
        {
            auto* tr = track();
            auto e = parseXML (op["xml"].toString());
            if (! tr || ! e) return;
            recordClips (*tr);
            clipsFromXml (*tr, *e);
            pushClips (*tr);
        }
        else if (t == "chain")
        {
            auto* tr = track();
            auto e = parseXML (op["xml"].toString());
            if (! tr || ! e) return;
            record (obj ({ { "op", "chain" }, { "track", (int) tr->id }, { "xml", chainXml (*tr)->toString() } }));
            loadChain (*tr, *e, true);
        }
        else if (t == "track")   { if (auto* tr = track()) setTrackProp (*tr, op["key"], op["value"]); }
        else if (t == "send")    { if (auto* tr = track()) setSend (*tr, (uint32) (int) op["ret"], (float) (double) op["gain"]); }
        else if (t == "order")   { if (auto* tr = track()) moveTrack (tr->id, (int) op["index"]); }
        else if (t == "autos")
        {
            auto* tr = track();
            auto e = parseXML (op["xml"].toString());
            if (! tr || ! e) return;
            recordAutos (*tr);
            autosFromXml (*tr, *e, nullptr);
            pushAutos();
        }
        else if (t == "trackRemove") { if (auto* tr = track()) removeTrack (tr->id); }
        else if (t == "trackRestore")
        {
            auto e = parseXML (op["xml"].toString());
            if (! e) return;
            if (auto* tr = trackFromXml (*e))
            {
                const auto id = tr->id;
                moveTrack (id, e->getIntAttribute ("index", (int) tracks.size() - 1));
                if (rec && ! rec->empty() && (*rec).back()["op"] == "order") rec->pop_back();  // the restore itself undoes the order
                record (obj ({ { "op", "trackRemove" }, { "track", (int) id } }));
            }
        }
    }

    bool uLink (const NodePtr& a, const NodePtr& b, int port)
    {
        if (! a || ! b || ! info.count (a->nodeID.uid) || ! info.count (b->nodeID.uid)) return false;
        if (info[a->nodeID.uid].track != info[b->nodeID.uid].track) return false;  // cables stay inside a track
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
        if (! isUserNode (n)) return;
        const uint32 uid = n->nodeID.uid;
        std::vector<uint32> ins; std::vector<std::pair<uint32, int>> outs;
        for (auto& [s, d, p] : userLinks())
        {
            if (d == uid && p == 0) ins.push_back (s);
            if (s == uid) outs.push_back ({ d, p });
        }
        for (auto& [s, d, p] : userLinks())
            if (s == uid || d == uid) uUnlink (nodeById (s), nodeById (d), p);
        if (auto e = nodeXml (uid)) record (obj ({ { "op", "restore" }, { "xml", e->toString() } }));
        removeNode (n);
        if (bridge)
            for (auto s : ins)
                for (auto& [d, p] : outs)
                    uLink (nodeById (s), nodeById (d), p);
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
        if (! n || ! info.count (n->nodeID.uid) || info[n->nodeID.uid].kind != "plugin" || n->isBypassed() == v) return;
        record (obj ({ { "op", "bypass" }, { "node", (int) n->nodeID.uid }, { "value", n->isBypassed() } }));
        n->setBypassed (v);
    }

    // Sidechain from another track's output (e.g. the voice ducking the instrumental). 0 = none.
    void uSetSc (const NodePtr& n, uint32 srcTrack)
    {
        if (! hasSidechain (n)) return;
        auto& i = info[n->nodeID.uid];
        if (srcTrack == i.track) srcTrack = 0;
        if (i.scTrack == srcTrack) return;
        record (obj ({ { "op", "sc" }, { "node", (int) n->nodeID.uid }, { "track", (int) i.scTrack } }));
        if (auto* old = trackById (i.scTrack)) unlink (old->out, n, 1);
        i.scTrack = srcTrack;
        if (auto* src = trackById (srcTrack)) link (src->out, n, 1);
    }

    //==========================================================================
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
        props->setValue ("masterGain", (double) master().gain.load());
        props->setValue ("monitor", master().monitor.load());
        props->setValue ("project", projectDir.getFullPathName());
        saveAt = 0;
        bool ok = props->saveIfNeeded();
        if (projectDir.isDirectory()) ok = projectXml()->writeTo (projectDir.getChildFile ("project.vlive")) && ok;
        if (! ok && ! saveFailed && emit) emit ("toast", "No se pudo guardar el proyecto");
        saveFailed = ! ok;
    }

    //==========================================================================
    void timerCallback() override
    {
        if (emit)
        {
            auto* per = new DynamicObject();
            auto* music = new DynamicObject();
            auto* ducks = new DynamicObject();
            auto* trk = new DynamicObject();
            for (auto& [uid, m] : meters) per->setProperty (String (uid), static_cast<MeterSink*> (m->getProcessor())->meter.take());
            for (auto& [uid, i] : info)
            {
                auto n = nodeById (uid);
                if (auto* mu = musicOf (n)) music->setProperty (String (uid), Array<var> { mu->position(), mu->length(), mu->playing() });
                if (auto* d = duckOf (n)) ducks->setProperty (String (uid), d->reductionDb.exchange (0));
            }
            for (auto& t : tracks) trk->setProperty (String ((int) t.id), obj ({ { "in", tin (t).meter.take() }, { "out", tout (t).meter.take() } }));
            emit ("meters", obj ({ { "out", master().meter.take() }, { "cpu", devices.getCpuUsage() }, { "ram", vlProcessMemoryMB() },
                                   { "discordFill", discord.fill.load() }, { "discordOn", discord.running.load() },
                                   { "nodes", var (per) }, { "music", var (music) }, { "ducks", var (ducks) }, { "tracks", var (trk) },
                                   { "pos", (double) transport.pos.load() }, { "playing", transport.playing.load() },
                                   { "recording", transport.recording.load() },
                                   { "rec", master().rec.active() ? (Time::getCurrentTime() - mixRecStart).inSeconds() : -1.0 } }));
        }
        if (emit && analyzerTap.enabled) emit ("analysis", analysis.process (analyzerTap));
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
