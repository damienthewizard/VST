#include <juce_audio_utils/juce_audio_utils.h>

struct Slice { float start = 0, end = 1, pitch = 0, vol = 0.8f, pan = 0; int rev = 0; };
struct Step  { int on = 0, slice = 0, reps = 1; };
struct Track { juce::AudioBuffer<float> buf; double rate = 44100; juce::String path;
               int n = 8, sel = 0; Slice slices[16]; Step steps[16]; };
struct Voice { int track = 0, left = 0, total = 0; double pos = 0, inc = 1; float gl = 0, gr = 0; };

class Proc : public juce::AudioProcessor
{
public:
    Track tracks[6];
    Voice voices[32];
    juce::CriticalSection lock;
    std::atomic<int> audition { -1 }, current { 0 }, playStep { -1 };
    juce::int64 last[6] { -1, -1, -1, -1, -1, -1 };
    double sr = 44100;
    int nextVoice = 0;

    Proc() : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true)) {}

    void load (int t, const juce::File& f)
    {
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
        if (r == nullptr || r->lengthInSamples < 2) return;
        const int len = (int) juce::jmin (r->lengthInSamples, (juce::int64) (r->sampleRate * 60));
        juce::AudioBuffer<float> b (2, len);
        r->read (&b, 0, len, 0, true, true);
        const juce::ScopedLock l (lock);
        for (auto& v : voices) v.left = 0;
        tracks[t].buf = std::move (b);
        tracks[t].rate = r->sampleRate;
        tracks[t].path = f.getFullPathName();
    }

    void hit (int t, int s, double maxLen)
    {
        auto& tr = tracks[t];
        if (tr.buf.getNumSamples() < 2) return;
        const auto& p = tr.slices[s % tr.n];
        const double size = tr.buf.getNumSamples() / (double) tr.n;
        const double lo = (s % tr.n + p.start) * size;
        const double hi = (s % tr.n + juce::jmax (p.end, p.start + 0.02f)) * size;
        const double speed = std::pow (2.0, p.pitch / 12.0) * tr.rate / sr;
        double len = (hi - lo) / speed;
        if (maxLen > 0) len = juce::jmin (len, maxLen);
        auto& v = voices[nextVoice++ % 32];
        v.track = t;
        v.left = v.total = (int) len;
        v.pos = p.rev ? hi - 1 : lo;
        v.inc = p.rev ? -speed : speed;
        v.gl = p.vol * juce::jmin (1.0f, 1.0f - p.pan);
        v.gr = p.vol * juce::jmin (1.0f, 1.0f + p.pan);
    }

    void processBlock (juce::AudioBuffer<float>& out, juce::MidiBuffer& midi) override
    {
        out.clear();
        const juce::ScopedTryLock l (lock);
        if (! l.isLocked()) return;

        const int a = audition.exchange (-1);
        if (a >= 0) hit (a / 16, a % 16, 0);
        for (const auto m : midi)
        {
            const auto msg = m.getMessage();
            const int note = msg.getNoteNumber() - 36;
            if (msg.isNoteOn() && note >= 0 && note < 16) hit (current, note, 0);
        }

        bool playing = false;
        double ppq = 0, bpm = 120;
        if (auto* head = getPlayHead())
            if (auto pos = head->getPosition())
            {
                playing = pos->getIsPlaying();
                ppq = pos->getPpqPosition().orFallback (0.0);
                bpm = pos->getBpm().orFallback (120.0);
            }
        if (! playing) { playStep = -1; for (auto& k : last) k = -1; }

        auto* left = out.getWritePointer (0);
        auto* right = out.getWritePointer (1);
        for (int i = 0; i < out.getNumSamples(); ++i)
        {
            const double six = (ppq + i * bpm / (60.0 * sr)) * 4.0;
            if (playing && six >= 0)
            {
                const auto whole = (juce::int64) six;
                const int s = (int) (whole % 16);
                playStep = s;
                for (int t = 0; t < 6; ++t)
                {
                    const auto& st = tracks[t].steps[s];
                    const int reps = juce::jmax (1, st.reps);
                    const auto key = whole * 16 + (int) ((six - (double) whole) * reps);
                    if (key == last[t]) continue;
                    last[t] = key;
                    if (st.on) hit (t, st.slice, reps > 1 ? sr * 15.0 / bpm / reps : 0);
                }
            }
            for (auto& v : voices)
            {
                if (v.left <= 0) continue;
                const auto& b = tracks[v.track].buf;
                const int x = (int) v.pos;
                if (x < 0 || x >= b.getNumSamples() - 1) { v.left = 0; continue; }
                const float frac = (float) (v.pos - x);
                const float env = juce::jmin (1.0f, juce::jmin (v.total - v.left, v.left) / 64.0f);
                const float* c0 = b.getReadPointer (0);
                const float* c1 = b.getReadPointer (1);
                left[i]  += (c0[x] + frac * (c0[x + 1] - c0[x])) * v.gl * env;
                right[i] += (c1[x] + frac * (c1[x + 1] - c1[x])) * v.gr * env;
                v.pos += v.inc;
                --v.left;
            }
        }
    }

    void getStateInformation (juce::MemoryBlock& data) override
    {
        juce::MemoryOutputStream o (data, false);
        const juce::ScopedLock l (lock);
        for (auto& t : tracks)
        {
            o.writeString (t.path);
            o.writeInt (t.n);
            o.write (t.slices, sizeof (t.slices));
            o.write (t.steps, sizeof (t.steps));
        }
    }

    void setStateInformation (const void* data, int size) override
    {
        juce::MemoryInputStream in (data, (size_t) size, false);
        for (int i = 0; i < 6 && ! in.isExhausted(); ++i)
        {
            const juce::File f (in.readString());
            if (f.existsAsFile()) load (i, f);
            const juce::ScopedLock l (lock);
            auto& t = tracks[i];
            t.n = juce::jlimit (1, 16, in.readInt());
            in.read (t.slices, sizeof (t.slices));
            in.read (t.steps, sizeof (t.steps));
        }
    }

    void prepareToPlay (double rate, int) override { sr = rate; }
    void releaseResources() override {}
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Troceador"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
};

class Editor : public juce::AudioProcessorEditor, public juce::FileDragAndDropTarget, private juce::Timer
{
    Proc& p;
    juce::TextButton loadB { "Cargar sample" }, randomB { "Beat aleatorio" }, clearB { "Vaciar pista" };
    juce::ToggleButton rev { "Invertir" };
    juce::ComboBox cuts;
    juce::Slider sl[5];
    juce::Label names[5];
    std::unique_ptr<juce::FileChooser> chooser;
    const juce::Rectangle<int> wave { 10, 48, 740, 130 };

    Track& tr() { return p.tracks[p.current.load()]; }
    Slice& sc() { return tr().slices[tr().sel % tr().n]; }

    void refresh()
    {
        const auto& s = sc();
        const float v[5] { s.start, s.end, s.pitch, s.vol, s.pan };
        for (int i = 0; i < 5; ++i) sl[i].setValue (v[i], juce::dontSendNotification);
        rev.setToggleState (s.rev != 0, juce::dontSendNotification);
        cuts.setSelectedId (tr().n, juce::dontSendNotification);
        repaint();
    }

public:
    explicit Editor (Proc& owner) : AudioProcessorEditor (owner), p (owner)
    {
        for (auto* c : std::initializer_list<juce::Component*> { &loadB, &cuts, &rev, &randomB, &clearB })
            addAndMakeVisible (c);
        loadB.setBounds (10, 10, 140, 28);
        cuts.setBounds (160, 10, 110, 28);
        rev.setBounds (285, 10, 100, 28);
        randomB.setBounds (500, 10, 120, 28);
        clearB.setBounds (630, 10, 120, 28);
        for (int n : { 1, 4, 8, 16 }) cuts.addItem (juce::String (n) + " cortes", n);

        const char* text[5] { "Inicio", "Final", "Tono", "Volumen", "Paneo" };
        const double lo[5] { 0, 0, -24, 0, -1 }, hi[5] { 0.98, 1, 24, 1, 1 }, stepSize[5] { 0.01, 0.01, 1, 0.01, 0.01 };
        for (int i = 0; i < 5; ++i)
        {
            addAndMakeVisible (sl[i]);
            addAndMakeVisible (names[i]);
            names[i].setText (text[i], juce::dontSendNotification);
            names[i].setBounds (10, 188 + i * 25, 90, 24);
            sl[i].setBounds (100, 188 + i * 25, 650, 24);
            sl[i].setRange (lo[i], hi[i], stepSize[i]);
            sl[i].onValueChange = [this, i]
            {
                const juce::ScopedLock l (p.lock);
                auto& s = sc();
                float* f[5] { &s.start, &s.end, &s.pitch, &s.vol, &s.pan };
                *f[i] = (float) sl[i].getValue();
                repaint();
            };
        }
        rev.onClick = [this] { const juce::ScopedLock l (p.lock); sc().rev = rev.getToggleState(); };
        cuts.onChange = [this] { { const juce::ScopedLock l (p.lock); tr().n = juce::jmax (1, cuts.getSelectedId()); tr().sel = 0; } refresh(); };
        loadB.onClick = [this]
        {
            chooser = std::make_unique<juce::FileChooser> ("Elegir sample", juce::File(), "*.wav;*.aif;*.aiff;*.mp3;*.flac");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this] (const juce::FileChooser& fc) { p.load (p.current, fc.getResult()); repaint(); });
        };
        randomB.onClick = [this]
        {
            auto& r = juce::Random::getSystemRandom();
            const juce::ScopedLock l (p.lock);
            for (auto& s : tr().steps)
                s = { r.nextFloat() < 0.4f ? 1 : 0, r.nextInt (tr().n), r.nextFloat() < 0.15f ? 3 : 1 };
            repaint();
        };
        clearB.onClick = [this] { const juce::ScopedLock l (p.lock); for (auto& s : tr().steps) s = {}; repaint(); };
        setSize (760, 510);
        refresh();
        startTimerHz (20);
    }

    void timerCallback() override { repaint(); }
    bool isInterestedInFileDrag (const juce::StringArray&) override { return true; }
    void filesDropped (const juce::StringArray& f, int, int) override { p.load (p.current, juce::File (f[0])); repaint(); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff1a1230));
        g.setColour (juce::Colour (0xff261b45));
        g.fillRect (wave);
        const auto& t = tr();
        const auto& s = sc();
        const float w = wave.getWidth() / (float) t.n;
        g.setColour (juce::Colour (0xff54437f));
        g.fillRect (wave.getX() + w * (t.sel + s.start), (float) wave.getY(), w * juce::jmax (0.02f, s.end - s.start), (float) wave.getHeight());
        g.setColour (juce::Colours::white);
        const int len = t.buf.getNumSamples();
        if (len == 0)
            g.drawText ("Arrastra un audio aqui o pulsa Cargar sample", wave, juce::Justification::centred);
        else
            for (int x = 0; x < wave.getWidth(); ++x)
            {
                const int a = (int) ((juce::int64) x * len / wave.getWidth());
                const float m = t.buf.getMagnitude (0, a, juce::jmax (1, juce::jmin (len / wave.getWidth(), len - a))) * 62;
                g.drawVerticalLine (wave.getX() + x, wave.getCentreY() - m, wave.getCentreY() + m + 1);
            }
        g.setColour (juce::Colour (0xffff5fa8));
        for (int i = 0; i < t.n; ++i) g.drawVerticalLine ((int) (wave.getX() + i * w), (float) wave.getY(), (float) wave.getBottom());

        for (int r = 0; r < 6; ++r)
        {
            g.setColour (r == p.current ? juce::Colour (0xffff5fa8) : juce::Colours::white);
            g.drawText ("Pista " + juce::String (r + 1), 10, 320 + r * 30, 95, 28, juce::Justification::centredLeft);
            for (int c = 0; c < 16; ++c)
            {
                const auto& st = p.tracks[r].steps[c];
                juce::Rectangle<int> cell (110 + c * 40, 320 + r * 30, 37, 28);
                g.setColour (juce::Colour (st.on ? 0xff8f75ff : (c / 4 % 2 ? 0xff342659 : 0xff261b45)));
                if (c == p.playStep) g.setColour (juce::Colour (0xffff5fa8));
                g.fillRect (cell);
                g.setColour (juce::Colours::white);
                if (st.on) g.drawText (juce::String (st.slice + 1) + (st.reps > 1 ? "x" + juce::String (st.reps) : juce::String()), cell, juce::Justification::centred);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (wave.contains (e.getPosition()))
        {
            tr().sel = juce::jlimit (0, tr().n - 1, (e.x - wave.getX()) * tr().n / wave.getWidth());
            p.audition = p.current * 16 + tr().sel;
        }
        else if (e.y >= 320 && e.y < 500)
        {
            p.current = (e.y - 320) / 30;
            const int c = (e.x - 110) / 40;
            if (e.x >= 110 && c < 16)
            {
                const juce::ScopedLock l (p.lock);
                auto& st = tr().steps[c];
                if (e.mods.isPopupMenu()) st = {};
                else if (! st.on) st = { 1, tr().sel, 1 };
                else st.reps = st.reps >= 4 ? (st.reps == 4 ? 6 : (st.reps == 6 ? 8 : 1)) : st.reps + 1;
            }
        }
        refresh();
    }
};

juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
