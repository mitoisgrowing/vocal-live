#include <JuceHeader.h>
#include "Engine.h"

using namespace juce;

// Minimal Win32 prototypes (windows.h clashes with juce names like Rectangle).
extern "C" __declspec (dllimport) long __stdcall DwmSetWindowAttribute (void*, unsigned long, const void*, unsigned long);

static File appDir()   { return File::getSpecialLocation (File::userApplicationDataDirectory).getChildFile ("VocalLive"); }
static File uiDir()    { return File::getSpecialLocation (File::currentExecutableFile).getSiblingFile ("ui"); }
bool vlCaptureWindow (void* hwnd, int x, int y, int w, int h, std::vector<uint32_t>& out);  // WinCapture.cpp
int vlProcessMemoryMB();                                                         // WinCapture.cpp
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

#include "Host.h"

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
    // The plugin lives inside its own native child window sized to the canvas: Windows clips it there,
    // so a plugin bigger than the visible canvas can still be shown without covering the page around it.
    // Paints the plugin's last picture behind it, so while the real UI starts drawing you see the picture, never white.
    struct Holder final : Component
    {
        Image picture;
        Rectangle<int> area;  // where the whole editor sits inside the holder
        void paint (Graphics& g) override { g.fillAll (Colour (0xff1c1c20)); }
        // Over the editor's own black fill, but still under the plugin's native window once that paints.
        void paintOverChildren (Graphics& g) override
        {
            if (picture.isValid()) g.drawImage (picture, area.toFloat(), RectanglePlacement::stretchToFit);
        }
    };
    Holder holder;

    void ensureHolder()
    {
        if (holder.isOnDesktop() || getPeer() == nullptr) return;
        holder.setOpaque (true);  // a per-pixel-transparent child window gets offset by the parent's screen position in JUCE
        holder.addToDesktop (0, getPeer()->getNativeHandle());
        holder.setVisible (false);
    }

    void openEditor (uint32 uid, AudioProcessor* p)
    {
        if (editor && editorUid == uid) { announceEditor(); return; }
        closeEditor (true);
        auto* ed = p->createEditorIfNeeded();
        if (! ed) return;
        editor.reset (ed);
        editorUid = uid;
        ensureHolder();
        holder.picture = ImageFileFormat::loadFrom (host.snapFile (uid));
        holder.addAndMakeVisible (*editor);
        holder.setVisible (false);  // hidden until the page tells us where the slot is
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
        holder.setVisible (false);
        holder.removeChildComponent (editor.get());
        editor.reset();
        editorUid = 0;
        announceEditor();
        if (snapshot) host.saveEditorState();
    }

    void componentMovedOrResized (Component&, bool, bool wasResized) override { if (wasResized) announceEditor(); }

    // Grab the plugin's area from the screen (only when nothing covers it) and keep it as the node's picture.
    void capture()
    {
        auto* peer = getPeer();
        if (! editor || ! holder.isVisible() || peer == nullptr) return;
        if (! holder.getScreenBounds().contains (editor->getScreenBounds())) return;  // partly clipped: keep the last full picture
        auto file = host.snapFile (editorUid);
        if (file == File()) return;
        const auto r = Desktop::getInstance().getDisplays().logicalToPhysical (editor->getScreenBounds());
        std::vector<uint32_t> px;
        if (! vlCaptureWindow (peer->getNativeHandle(), r.getX(), r.getY(), r.getWidth(), r.getHeight(), px)) return;
        {   // a plugin still loading (or not painting) shows one flat colour: keep the previous picture instead
            size_t same = 0;
            const size_t step = jmax ((size_t) 1, px.size() / 4000);
            for (size_t i = 0; i < px.size(); i += step) same += (px[i] & 0xffffffu) == (px[0] & 0xffffffu);
            if (same * step > px.size() * 97 / 100) return;
        }
        Image img (Image::ARGB, r.getWidth(), r.getHeight(), false);
        {
            Image::BitmapData bd (img, Image::BitmapData::writeOnly);
            for (int y = 0; y < r.getHeight(); ++y)
            {
                auto* row = reinterpret_cast<uint32_t*> (bd.getLinePointer (y));
                for (int x = 0; x < r.getWidth(); ++x) row[x] = px[(size_t) y * (size_t) r.getWidth() + (size_t) x] | 0xff000000u;  // DIB BGRA = JUCE ARGB
            }
        }
        const int longest = jmax (img.getWidth(), img.getHeight()), cap = 1400;  // big editors stay cheap to save and to show
        if (longest > cap)
            img = img.rescaled (img.getWidth() * cap / longest, img.getHeight() * cap / longest, Graphics::mediumResamplingQuality);
        file.getParentDirectory().createDirectory();
        file.deleteFile();
        FileOutputStream out (file);
        JPEGImageFormat jpg; jpg.setQuality (0.88f);
        if (out.openedOk() && jpg.writeImageToStream (img, out)) { out.flush(); holder.picture = img; host.snapTaken(); }
    }

    void editorCommand (const var& c)
    {
        const String t = c["type"];
        if (t == "close") closeEditor (true);
        else if (t == "rect" && editor && (int) c["node"] == (int) editorUid)
        {
            const bool show = (bool) c["visible"];
            if (! show && holder.isVisible()) { capture(); holder.setVisible (false); }  // picture first, while it is still where it was
            if (! show) return;
            // clip rect arrives in page (= this component's) coordinates; a child window is placed in its parent's client coordinates
            const Rectangle<int> clip ((int) c["cx"], (int) c["cy"], jmax (1, (int) c["cw"]), jmax (1, (int) c["ch"]));
            const Rectangle<int> ed ((int) c["x"], (int) c["y"], editor->getWidth(), editor->getHeight());
            const auto shown = clip.getIntersection (ed);  // only the visible part: the rest of the canvas keeps its clicks
            if (shown.isEmpty()) { holder.setVisible (false); return; }
            holder.setBounds (getTopLevelComponent()->getLocalArea (this, shown));
            editor->setTopLeftPosition (ed.getX() - shown.getX(), ed.getY() - shown.getY());
            holder.area = editor->getBounds();
            if (! holder.isVisible()) { holder.setVisible (true); holder.toFront (false); }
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
        if (editor && holder.isVisible() && ++captureTick % 360 == 0) capture();  // every ~6 s keep the picture fresh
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
    const String getApplicationVersion() override { return "1.2.1"; }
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
