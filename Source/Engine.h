#pragma once
#include <JuceHeader.h>

//==============================================================================
// Boilerplate shared by our internal graph nodes.
struct NodeBase : juce::AudioProcessor
{
    explicit NodeBase (const BusesProperties& b) : AudioProcessor (b) {}
    void prepareToPlay (double, int) override {}
    void releaseResources() override {}
    double getTailLengthSeconds() const override { return 0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
};

static inline juce::AudioChannelSet stereoSet() { return juce::AudioChannelSet::stereo(); }

// Stereo in -> stereo out.
struct SimpleNode : NodeBase
{
    SimpleNode() : NodeBase (BusesProperties().withInput ("in", stereoSet()).withOutput ("out", stereoSet())) {}
};

// A missing effect passes its main input through and keeps the sidechain cable available.
struct MissingPluginNode final : NodeBase
{
    explicit MissingPluginNode (bool instrument)
        : NodeBase (BusesProperties().withInput ("in", stereoSet()).withInput ("sc", stereoSet()).withOutput ("out", stereoSet())),
          silent (instrument) {}
    const juce::String getName() const override { return "Missing VST3"; }
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (silent)
            for (int c = 0; c < 2; ++c) buffer.clear (c, 0, buffer.getNumSamples());
    }
    void processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override { processBlock (buffer, midi); }
    bool silent;
};

// Peak meter shared between audio thread (writer) and UI timer (reader, resets on read).
struct Meter
{
    std::atomic<float> l { 0 }, r { 0 };
    void push (const juce::AudioBuffer<float>& b, int n)
    {
        auto pk = [&] (int ch) { return ch < b.getNumChannels() ? b.getMagnitude (ch, 0, n) : 0.0f; };
        l = juce::jmax (l.load(), pk (0));
        r = juce::jmax (r.load(), pk (b.getNumChannels() > 1 ? 1 : 0));
    }
    juce::var take() { juce::Array<juce::var> a { l.exchange (0), r.exchange (0) }; return a; }
};

//==============================================================================
// Mic: picks one hardware input channel, applies gain, duplicates it to stereo.
struct MicNode final : SimpleNode
{
    const juce::String getName() const override { return "Mic"; }
    std::atomic<int> channel { 0 };
    std::atomic<float> gain { 1.0f };
    Meter meter;
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const int n = b.getNumSamples(), ch = juce::jlimit (0, b.getNumChannels() - 1, channel.load());
        if (ch != 0) b.copyFrom (0, 0, b, ch, 0, n);
        b.applyGain (0, 0, n, gain);
        meter.push (b, n);  // pre-chain level, mono
        if (b.getNumChannels() > 1) b.copyFrom (1, 0, b, 0, 0, n);
    }
};

//==============================================================================
// Second output (Voicemeeter / VB-Cable) runs on its own clock. A FIFO plus a tiny,
// fill-level-driven resampling ratio keeps it from drifting into clicks.
struct DiscordOut final : juce::AudioIODeviceCallback
{
    static constexpr int cap = 1 << 15;
    juce::AbstractFifo fifo { cap };
    juce::AudioBuffer<float> ring { 2, cap }, tmp { 2, 4096 };
    juce::LagrangeInterpolator interp[2];
    std::atomic<double> srcRate { 48000 }, dstRate { 48000 };
    std::atomic<bool> running { false };
    std::atomic<int> underruns { 0 }, fill { 0 };
    int target = 1024;

    void push (const juce::AudioBuffer<float>& b, int n)  // audio thread of the main device
    {
        if (! running || fifo.getFreeSpace() < n) return;
        int s1, n1, s2, n2;
        fifo.prepareToWrite (n, s1, n1, s2, n2);
        for (int c = 0; c < 2; ++c)
        {
            const int src = juce::jmin (c, b.getNumChannels() - 1);
            if (n1 > 0) ring.copyFrom (c, s1, b, src, 0, n1);
            if (n2 > 0) ring.copyFrom (c, s2, b, src, n1, n2);
        }
        fifo.finishedWrite (n1 + n2);
    }

    void audioDeviceAboutToStart (juce::AudioIODevice* d) override
    {
        dstRate = d->getCurrentSampleRate();
        target = juce::jmax (512, d->getCurrentBufferSizeSamples() * 3);
        fifo.reset(); for (auto& i : interp) i.reset();
        running = true;
    }
    void audioDeviceStopped() override { running = false; }

    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* out, int numOut, int n,
                                           const juce::AudioIODeviceCallbackContext&) override
    {
        for (int c = 0; c < numOut; ++c) juce::FloatVectorOperations::clear (out[c], n);
        const int avail = fifo.getNumReady();
        fill = avail;
        if (avail < target / 2) { if (avail == 0) ++underruns; return; }  // let it refill
        // shortcut: proportional controller only; upgrade to PI if long sessions still drift audibly
        const double drift = juce::jlimit (-0.005, 0.005, 0.00002 * (avail - target));
        const double ratio = srcRate / dstRate * (1.0 + drift);
        const int need = juce::jmin (avail, juce::jmin (tmp.getNumSamples(), (int) std::ceil (n * ratio) + 8));
        int s1, n1, s2, n2;
        fifo.prepareToRead (need, s1, n1, s2, n2);
        for (int c = 0; c < 2; ++c)
        {
            if (n1 > 0) tmp.copyFrom (c, 0, ring, c, s1, n1);
            if (n2 > 0) tmp.copyFrom (c, n1, ring, c, s2, n2);
        }
        int used = 0;
        for (int c = 0; c < juce::jmin (2, numOut); ++c)
            used = interp[c].process (ratio, tmp.getReadPointer (c), out[c], n);
        if (numOut > 2) for (int c = 2; c < numOut; ++c) juce::FloatVectorOperations::copy (out[c], out[c % 2], n);
        fifo.finishedRead (juce::jmin (used, need));
    }
};

//==============================================================================
// Utility node for the patcher: plain stereo gain (wet/dry blends, parallel levels).
struct HasGain { std::atomic<float> gain { 1.0f }; virtual ~HasGain() = default; };

struct GainNode final : SimpleNode, HasGain
{
    const juce::String getName() const override { return "Gain"; }
    juce::LinearSmoothedValue<float> smooth { 1.0f };
    void prepareToPlay (double sr, int) override { smooth.reset (sr, 0.03); smooth.setCurrentAndTargetValue (gain); }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        smooth.setTargetValue (gain);
        if (smooth.isSmoothing()) smooth.applyGain (b, b.getNumSamples());  // no zipper noise while dragging
        else b.applyGain (smooth.getTargetValue());
    }
};

//==============================================================================
// Final node: output gain, meters, feeds Discord, optionally mutes local monitoring.
struct TapNode final : SimpleNode
{
    const juce::String getName() const override { return "Out"; }
    std::atomic<float> gain { 1.0f };
    std::atomic<bool> monitor { true };
    Meter meter;
    DiscordOut* discord = nullptr;
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const int n = b.getNumSamples();
        b.applyGain (gain);
        meter.push (b, n);
        if (discord) discord->push (b, n);
        {
            const juce::SpinLock::ScopedTryLockType lock (writerLock);
            if (lock.isLocked() && writer) writer->write (b.getArrayOfReadPointers(), n);
        }
        if (! monitor) b.clear();
    }

    // Session recording (what Discord hears) to a WAV on a background thread.
    bool startRecording (const juce::File& f, double sr)
    {
        stopRecording();
        f.getParentDirectory().createDirectory();
        auto stream = f.createOutputStream();
        if (! stream) return false;
        juce::WavAudioFormat wav;
        auto* w = wav.createWriterFor (stream.get(), sr, 2, 24, {}, 0);
        if (! w) return false;
        stream.release();  // the writer owns it now
        recThread.startThread();
        auto tw = std::make_unique<juce::AudioFormatWriter::ThreadedWriter> (w, recThread, 32768);
        const juce::SpinLock::ScopedLockType lock (writerLock);
        writer = std::move (tw);
        return true;
    }
    void stopRecording()
    {
        std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> old;
        { const juce::SpinLock::ScopedLockType lock (writerLock); old = std::move (writer); }
        old.reset();  // flushes and closes the file
    }
    bool isRecording() { const juce::SpinLock::ScopedLockType lock (writerLock); return writer != nullptr; }
    ~TapNode() override { stopRecording(); }

private:
    juce::SpinLock writerLock;
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> writer;
    juce::TimeSliceThread recThread { "rec" };
};

//==============================================================================
// Invisible sink hung off every user node so the UI can show a level per node.
struct MeterSink final : SimpleNode
{
    const juce::String getName() const override { return "Meter"; }
    Meter meter;
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override { meter.push (b, b.getNumSamples()); b.clear(); }
};

//==============================================================================
// Background music: a looping audio file, streamed from disk (no big RAM use), source-only node.
struct MusicNode final : NodeBase, HasGain
{
    MusicNode() : NodeBase (BusesProperties().withOutput ("out", stereoSet())) { fmts.registerBasicFormats(); disk.startThread(); }
    ~MusicNode() override { transport.setSource (nullptr); }
    const juce::String getName() const override { return "Music"; }

    juce::File file;
    std::atomic<bool> loop { true };

    bool load (const juce::File& f)
    {
        auto* r = fmts.createReaderFor (f);
        if (! r) return false;
        auto src = std::make_unique<juce::AudioFormatReaderSource> (r, true);
        src->setLooping (loop);
        const double rate = r->sampleRate;
        transport.setSource (src.get(), 1 << 15, &disk, rate, 2);
        reader = std::move (src);
        file = f;
        return true;
    }
    void play (bool on) { if (on) { if (transport.hasStreamFinished()) transport.setPosition (0); transport.start(); } else transport.stop(); }
    void setLoop (bool on) { loop = on; if (reader) reader->setLooping (on); }
    bool playing() const { return transport.isPlaying(); }
    double position() const { return transport.getCurrentPosition(); }
    double length() const { return transport.getLengthInSeconds(); }
    void seek (double s) { transport.setPosition (s); }

    void prepareToPlay (double sr, int bs) override { transport.prepareToPlay (bs, sr); smooth.reset (sr, 0.05); smooth.setCurrentAndTargetValue (gain); }
    void releaseResources() override { transport.releaseResources(); }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        b.clear();
        transport.getNextAudioBlock (juce::AudioSourceChannelInfo (b));
        smooth.setTargetValue (gain);
        smooth.applyGain (b, b.getNumSamples());
    }

private:
    juce::AudioFormatManager fmts;
    juce::TimeSliceThread disk { "music" };
    std::unique_ptr<juce::AudioFormatReaderSource> reader;
    juce::AudioTransportSource transport;
    juce::LinearSmoothedValue<float> smooth { 1.0f };
};

//==============================================================================
// Built-in ducker: input 0-1 is the signal to duck, 2-3 is the sidechain (e.g. the voice).
struct DuckNode final : NodeBase
{
    DuckNode() : NodeBase (BusesProperties().withInput ("in", stereoSet()).withInput ("sc", stereoSet()).withOutput ("out", stereoSet())) {}
    const juce::String getName() const override { return "Ducker"; }
    std::atomic<float> amountDb { 12 }, thresholdDb { -35 }, releaseMs { 300 };
    std::atomic<float> reductionDb { 0 };  // deepest reduction since the UI last read it

    void prepareToPlay (double rate, int) override { sr = rate; env = 0; gr = 1; }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const int n = b.getNumSamples(), chans = b.getNumChannels();
        const float att = std::exp (-1.0f / (0.005f * (float) sr)), rel = std::exp (-1.0f / (releaseMs * 0.001f * (float) sr));
        const float glide = std::exp (-1.0f / (0.003f * (float) sr));
        const float thr = thresholdDb, amt = amountDb;
        float deepest = 1.0f;
        for (int i = 0; i < n; ++i)
        {
            float x = 0;
            for (int c = 2; c < juce::jmin (4, chans); ++c) x = juce::jmax (x, std::abs (b.getSample (c, i)));
            env = x > env ? att * env + (1 - att) * x : rel * env + (1 - rel) * x;
            const float depth = juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (env, -100.0f) - thr) / 6.0f);  // 6 dB soft knee
            const float target = juce::Decibels::decibelsToGain (-amt * depth);
            gr = glide * gr + (1 - glide) * target;
            deepest = juce::jmin (deepest, gr);
            for (int c = 0; c < juce::jmin (2, chans); ++c) b.setSample (c, i, b.getSample (c, i) * gr);
        }
        reductionDb = juce::jmin (reductionDb.load(), juce::Decibels::gainToDecibels (deepest, -60.0f));
    }

private:
    double sr = 48000;
    float env = 0, gr = 1;
};
