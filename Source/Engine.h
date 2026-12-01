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
// Timeline transport. The message thread asks (seek/play), the audio thread owns the position.
struct Transport
{
    std::atomic<bool> playing { false }, recording { false }, looping { false }, metronome { false };
    std::atomic<juce::int64> pos { 0 }, seekTo { -1 }, loopStart { 0 }, loopEnd { 0 };
    std::atomic<double> bpm { 120 }, sampleRate { 48000 };
    // Snapshot taken by the audio thread at the start of each block; every node in that block sees the same values.
    juce::int64 blockPos = 0;
    bool blockPlaying = false, blockRecording = false;

    void beginBlock()
    {
        if (auto s = seekTo.exchange (-1); s >= 0) pos = s;
        blockPos = pos; blockPlaying = playing; blockRecording = recording && blockPlaying;
    }
    void endBlock (int n)
    {
        if (! blockPlaying) return;
        auto p = blockPos + n;
        // shortcut: loops wrap on block boundaries (<= 1 block late, ~3 ms at 128); upgrade to sample-exact if audible
        if (looping && ! blockRecording && loopEnd > loopStart && p >= loopEnd) p = loopStart + (p - loopEnd) % juce::jmax ((juce::int64) 1, loopEnd - loopStart);
        pos = p;
    }
};

// Automation: breakpoints (timeline sample, 0..1) driving a plugin parameter, a track fader or its pan.
struct AutoPoint { juce::int64 t; float v; };
struct AutoRT
{
    juce::AudioProcessorParameter* param = nullptr;  // plugin parameter, or
    std::atomic<float>* target = nullptr;            // track volume (kind 1) / pan (kind 2)
    int kind = 0;
    std::vector<AutoPoint> pts;
    static float valueAt (const std::vector<AutoPoint>& p, juce::int64 t)
    {
        if (p.empty()) return 0;
        if (t <= p.front().t) return p.front().v;
        if (t >= p.back().t) return p.back().v;
        auto it = std::upper_bound (p.begin(), p.end(), t, [] (juce::int64 x, const AutoPoint& q) { return x < q.t; });
        const auto& b = *it; const auto& a = *(it - 1);
        return a.v + (b.v - a.v) * (float) (t - a.t) / (float) juce::jmax ((juce::int64) 1, b.t - a.t);
    }
};
using AutoList = std::vector<AutoRT>;

// Wraps the graph player so the transport advances exactly once per audio block.
struct EngineCallback final : juce::AudioIODeviceCallback
{
    EngineCallback (juce::AudioProcessorPlayer& p, Transport& t) : player (p), transport (t) {}
    std::shared_ptr<const AutoList> autos;  // swapped atomically by the message thread
    void audioDeviceIOCallbackWithContext (const float* const* in, int nin, float* const* out, int nout, int n,
                                           const juce::AudioIODeviceCallbackContext& ctx) override
    {
        transport.beginBlock();
        if (transport.blockPlaying)
            if (auto list = std::atomic_load (&autos))
                for (auto& a : *list)
                {
                    const float v = AutoRT::valueAt (a.pts, transport.blockPos);
                    if (a.param) a.param->setValue (v);
                    else if (a.target) a.target->store (a.kind == 1 ? juce::Decibels::decibelsToGain (-60.0f + v * 66.0f, -60.0f) : v * 2.0f - 1.0f);
                }
        player.audioDeviceIOCallbackWithContext (in, nin, out, nout, n, ctx);
        transport.endBlock (n);
    }
    void audioDeviceAboutToStart (juce::AudioIODevice* d) override { transport.sampleRate = d->getCurrentSampleRate(); player.audioDeviceAboutToStart (d); }
    void audioDeviceStopped() override { player.audioDeviceStopped(); }
    void audioDeviceError (const juce::String& e) override { player.audioDeviceError (e); }
    juce::AudioProcessorPlayer& player;
    Transport& transport;
};

// WAV writer fed from the audio thread; the disk work happens on a shared background thread.
struct Recorder
{
    juce::TimeSliceThread* thread = nullptr;
    std::atomic<juce::int64> frames { 0 };

    bool start (const juce::File& f, double sr, int channels)
    {
        stop();
        if (! thread) return false;
        f.getParentDirectory().createDirectory();
        auto stream = f.createOutputStream();
        if (! stream) return false;
        juce::WavAudioFormat wav;
        auto* w = wav.createWriterFor (stream.get(), sr, (unsigned int) channels, 24, {}, 0);
        if (! w) return false;
        stream.release();  // the writer owns it now
        auto tw = std::make_unique<juce::AudioFormatWriter::ThreadedWriter> (w, *thread, 1 << 16);
        frames = 0;
        const juce::SpinLock::ScopedLockType lock (writerLock);
        writer = std::move (tw);
        return true;
    }
    juce::int64 stop()  // flushes and closes the file; returns the frames written
    {
        std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> old;
        { const juce::SpinLock::ScopedLockType lock (writerLock); old = std::move (writer); }
        old.reset();
        return frames;
    }
    bool active() { const juce::SpinLock::ScopedLockType lock (writerLock); return writer != nullptr; }
    void write (const float* const* data, int n)  // audio thread: never blocks
    {
        const juce::SpinLock::ScopedTryLockType lock (writerLock);
        if (lock.isLocked() && writer && writer->write (data, n)) frames += n;
    }
    ~Recorder() { stop(); }

private:
    juce::SpinLock writerLock;
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> writer;
};

// A clip on the timeline, read straight from a memory-mapped WAV (the OS pages it in; no private RAM).
struct ClipData
{
    juce::int64 start = 0, length = 0, offset = 0, fadeIn = 0, fadeOut = 0;
    float gain = 1;
    int curveIn = 1, curveOut = 1;  // 0 linear, 1 smooth (ease in-out), 2 exponential
    std::shared_ptr<juce::MemoryMappedAudioFormatReader> reader;

    static float shape (float x, int curve)
    {
        x = juce::jlimit (0.0f, 1.0f, x);
        return curve == 0 ? x : curve == 2 ? x * x : x * x * (3.0f - 2.0f * x);
    }
    float envelope (juce::int64 t) const  // t = sample position inside the clip
    {
        float g = gain;
        if (fadeIn > 0 && t < fadeIn) g *= shape ((float) t / (float) fadeIn, curveIn);
        if (fadeOut > 0 && t > length - fadeOut) g *= shape ((float) (length - t) / (float) fadeOut, curveOut);
        return g;
    }
};
using ClipList = std::vector<ClipData>;

//==============================================================================
// Head of a track: live input (one hardware channel, a stereo pair, or the sends feeding a return) plus its clips.
struct TrackInNode final : SimpleNode
{
    const juce::String getName() const override { return "TrackIn"; }
    Transport* transport = nullptr;
    std::atomic<int> inputMode { 1 };  // 0 none, 1 mono (channel 0 doubled), 2 stereo
    std::atomic<bool> monitor { true }, armed { false }, recordWet { false };
    std::atomic<float> gain { 1.0f };
    Meter meter;
    Recorder rec;  // dry take

    void setClips (std::shared_ptr<const ClipList> c) { std::atomic_store (&clips, std::move (c)); }
    std::shared_ptr<const ClipList> getClips() const { return std::atomic_load (&clips); }

    void prepareToPlay (double, int bs) override { tmp.setSize (2, juce::jmax (bs, 2048)); }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const int n = b.getNumSamples(), chans = b.getNumChannels(), mode = inputMode;
        if (mode == 0) b.clear();
        else
        {
            if (mode == 1 && chans > 1) b.copyFrom (1, 0, b, 0, 0, n);
            b.applyGain (gain);
        }
        meter.push (b, n);
        const bool rolling = transport && transport->blockPlaying;
        if (rolling && transport->blockRecording && armed && ! recordWet && mode != 0) rec.write (b.getArrayOfReadPointers(), n);
        if (! monitor) b.clear();
        if (! rolling) return;
        auto list = getClips();
        if (! list) return;
        const auto pos = transport->blockPos;
        for (auto& c : *list)
        {
            const auto s0 = juce::jmax (pos, c.start), s1 = juce::jmin (pos + n, c.start + c.length);
            if (s1 <= s0 || ! c.reader) continue;
            const int count = (int) juce::jmin ((juce::int64) tmp.getNumSamples(), s1 - s0);
            const auto t0 = s0 - c.start;
            c.reader->read (&tmp, 0, count, c.offset + t0, true, true);
            const bool fading = (c.fadeIn > 0 && t0 < c.fadeIn) || (c.fadeOut > 0 && t0 + count > c.length - c.fadeOut);
            for (int ch = 0; ch < juce::jmin (2, chans); ++ch)
            {
                if (! fading) { b.addFrom (ch, (int) (s0 - pos), tmp, ch, 0, count, c.gain); continue; }
                auto* dst = b.getWritePointer (ch, (int) (s0 - pos));
                auto* src = tmp.getReadPointer (ch);
                for (int i = 0; i < count; ++i) dst[i] += src[i] * c.envelope (t0 + i);
            }
        }
    }

private:
    std::shared_ptr<const ClipList> clips;
    juce::AudioBuffer<float> tmp { 2, 2048 };
};

// Tail of a track: fader, balance, mute/solo, meter, and the "with effects" take.
struct TrackOutNode final : SimpleNode
{
    const juce::String getName() const override { return "TrackOut"; }
    Transport* transport = nullptr;
    TrackInNode* head = nullptr;
    std::atomic<bool>* anySolo = nullptr;
    std::atomic<float> volume { 1.0f }, pan { 0.0f };
    std::atomic<bool> mute { false }, solo { false }, soloSafe { false };
    Meter meter;
    Recorder rec;  // wet take (post effects, pre fader)

    void prepareToPlay (double sr, int) override { for (auto* s : { &gl, &gr }) { s->reset (sr, 0.03); s->setCurrentAndTargetValue (1); } }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const int n = b.getNumSamples();
        if (transport && transport->blockRecording && head && head->armed && head->recordWet) rec.write (b.getArrayOfReadPointers(), n);
        const bool silent = mute || (anySolo && *anySolo && ! solo && ! soloSafe);
        const float v = silent ? 0.0f : volume.load(), p = pan;
        gl.setTargetValue (v * (p > 0 ? 1 - p : 1));
        gr.setTargetValue (v * (p < 0 ? 1 + p : 1));
        gl.applyGain (b.getWritePointer (0), n);
        if (b.getNumChannels() > 1) gr.applyGain (b.getWritePointer (1), n);
        meter.push (b, n);
    }

private:
    juce::LinearSmoothedValue<float> gl, gr;
};

//==============================================================================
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
// Lock-free copy of the master for the analyzer (spectrum, LUFS, phase). Only fills while the Análisis view is open.
struct AnalyzerTap
{
    static constexpr int cap = 1 << 16;
    juce::AbstractFifo fifo { cap };
    juce::AudioBuffer<float> ring { 2, cap };
    std::atomic<bool> enabled { false };
    void push (const juce::AudioBuffer<float>& b, int n)  // audio thread
    {
        if (! enabled || fifo.getFreeSpace() < n) return;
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
    int pull (juce::AudioBuffer<float>& dst)  // message thread
    {
        const int n = juce::jmin (fifo.getNumReady(), dst.getNumSamples());
        int s1, n1, s2, n2;
        fifo.prepareToRead (n, s1, n1, s2, n2);
        for (int c = 0; c < 2; ++c)
        {
            if (n1 > 0) dst.copyFrom (c, 0, ring, c, s1, n1);
            if (n2 > 0) dst.copyFrom (c, n1, ring, c, s2, n2);
        }
        fifo.finishedRead (n1 + n2);
        return n1 + n2;
    }
};

//==============================================================================
// Master: everything sums here. Feeds Discord and the mix recorder; the metronome is added after, so only you hear it.
struct MasterNode final : SimpleNode
{
    const juce::String getName() const override { return "Master"; }
    std::atomic<float> gain { 1.0f };
    std::atomic<bool> monitor { true };
    Meter meter;
    DiscordOut* discord = nullptr;
    Transport* transport = nullptr;
    Recorder rec;  // whole mix (what Discord hears)
    AnalyzerTap* analyzer = nullptr;

    void prepareToPlay (double rate, int) override { sr = rate; clickLeft = 0; }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const int n = b.getNumSamples();
        b.applyGain (gain);
        meter.push (b, n);
        if (discord) discord->push (b, n);
        rec.write (b.getArrayOfReadPointers(), n);
        if (analyzer) analyzer->push (b, n);
        if (! monitor) b.clear();
        if (transport && transport->blockPlaying && transport->metronome) addClick (b, n);
    }

private:
    double sr = 48000, phase = 0;
    int clickLeft = 0;
    float clickFreq = 1000;

    void addClick (juce::AudioBuffer<float>& b, int n)
    {
        const double spb = sr * 60.0 / juce::jmax (20.0, transport->bpm.load());
        const auto pos = transport->blockPos;
        for (int i = 0; i < n; ++i)
        {
            const double beat = (double) (pos + i) / spb;
            if (beat - std::floor (beat) < 1.0 / spb)  // first sample of a beat
            {
                clickLeft = (int) (sr * 0.03);
                clickFreq = ((juce::int64) std::floor (beat)) % 4 == 0 ? 1500.0f : 1000.0f;
                phase = 0;
            }
            if (clickLeft > 0)
            {
                const float env = (float) clickLeft / (float) (sr * 0.03);
                const float v = 0.35f * env * env * (float) std::sin (phase);
                phase += juce::MathConstants<double>::twoPi * clickFreq / sr;
                --clickLeft;
                for (int c = 0; c < b.getNumChannels(); ++c) b.addSample (c, i, v);
            }
        }
    }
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
