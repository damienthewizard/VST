#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using APVTS = juce::AudioProcessorValueTreeState;
using S = juce::String;

static const char* knobIds[]   = { "len", "lvl", "tone", "dec", "penv", "extra", "pan" };
static const char* trackName[] = { "Ruido", "Seno 1", "Seno 2", "Seno 3" };

static APVTS::ParameterLayout createLayout()
{
    APVTS::ParameterLayout l;
    auto f = [&] (S id, float lo, float hi, float def, float skew = 1.0f)
    {
        l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, id,
               juce::NormalisableRange<float> (lo, hi, 0.001f, skew), def));
    };
    auto c = [&] (S id, juce::StringArray items, int def)
    {
        l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { id, 1 }, id, items, def));
    };
    const float tones[] = { 6000.0f, 55.0f, 180.0f, 620.0f };

    for (int t = 0; t < 4; ++t)
    {
        const S n (t);
        for (int i = 0; i < 16; ++i)
            f ("s" + n + "_" + S (i), 0.0f, 1.0f, (t == 1 && i % 4 == 0) || (t == 0 && i % 4 == 2) ? 0.8f : 0.0f);
        l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "len" + n, 1 }, "len" + n, 1, 16, 16));
        f ("lvl" + n, 0.0f, 1.0f, 0.7f);
        f ("tone" + n, 30.0f, 12000.0f, tones[t], 0.3f);
        f ("dec" + n, 0.01f, 2.0f, t == 0 ? 0.08f : 0.3f, 0.4f);
        f ("penv" + n, 0.0f, 5.0f, t == 1 ? 2.0f : 0.0f);
        f ("extra" + n, 0.005f, 1.0f, t == 0 ? 0.3f : 0.05f);
        f ("pan" + n, -1.0f, 1.0f, 0.0f);
        l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "mute" + n, 1 }, "mute" + n, false));
        c ("div" + n, { "1/32", "1/16", "1/8", "1/4" }, 1);
        c ("dir" + n, { "Adelante", "Atras", "Ida y vuelta" }, 0);
    }
    c ("ntype", { "Pasa bajos", "Pasa banda", "Pasa altos" }, 2);
    c ("dtime", { "1/16", "1/8", "1/8 punt.", "1/4" }, 2);
    f ("swing", 0.0f, 0.6f, 0.0f);
    f ("drive", 0.0f, 1.0f, 0.0f);
    f ("dfb", 0.0f, 0.9f, 0.35f);
    f ("dmix", 0.0f, 1.0f, 0.15f);
    f ("main", 0.0f, 1.0f, 0.7f);
    return l;
}

struct Proc : juce::AudioProcessor
{
    struct Voice { double phase = 0; float env = 0, penv = 0, amp = 0; juce::int64 last = -1; };

    Proc() : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true)),
             state (*this, nullptr, "params", createLayout()) {}

    float get (const S& id) const { return state.getRawParameterValue (id)->load(); }

    void prepareToPlay (double rate, int block) override
    {
        sr = rate;
        juce::dsp::ProcessSpec spec { rate, (juce::uint32) block, 1 };
        juce::dsp::ProcessSpec stereo { rate, (juce::uint32) block, 2 };
        filter.prepare (spec);
        delay.setMaximumDelayInSamples ((int) (rate * 4));
        delay.prepare (stereo);
        for (auto& v : voices) v = {};
    }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        buf.clear();
        bool playing = false;
        double bpm = 120, ppq = 0;
        if (auto* head = getPlayHead())
            if (auto pos = head->getPosition())
            {
                playing = pos->getIsPlaying();
                bpm = pos->getBpm().orFallback (120.0);
                ppq = pos->getPpqPosition().orFallback (0.0);
            }

        struct Track { float steps[16], lvl, tone, dec, penv, extra, pan; int len, div, dir; bool mute; } tr[4];
        for (int t = 0; t < 4; ++t)
        {
            const S n (t);
            auto& k = tr[t];
            for (int i = 0; i < 16; ++i) k.steps[i] = get ("s" + n + "_" + S (i));
            k.len = (int) get ("len" + n);   k.lvl = get ("lvl" + n);   k.tone = get ("tone" + n);
            k.dec = get ("dec" + n);         k.penv = get ("penv" + n); k.extra = get ("extra" + n);
            k.pan = get ("pan" + n);     k.mute = get ("mute" + n) > 0.5f;
            k.div = (int) get ("div" + n);   k.dir = (int) get ("dir" + n);
        }

        using Type = juce::dsp::StateVariableTPTFilterType;
        const Type types[] = { Type::lowpass, Type::bandpass, Type::highpass };
        filter.setType (types[(int) get ("ntype")]);
        filter.setResonance (0.5f + tr[0].extra * 8.0f);

        const double delayBeats[] = { 0.25, 0.5, 0.75, 1.0 };
        delay.setDelay ((float) juce::jmin (sr * 3.9, delayBeats[(int) get ("dtime")] * 60.0 / bpm * sr));
        const float drive = 1.0f + get ("drive") * 9.0f, fb = get ("dfb"), mix = get ("dmix"), main = get ("main");
        const float smooth = 1.0f - std::exp (-1.0f / (float) (0.001 * sr));

        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            float sum[2] = {};
            const float swing = get ("swing") * 0.5f;
            for (int t = 0; t < 4; ++t)
            {
                auto& v = voices[t];
                auto& k = tr[t];
                const double beat = ppq + i * bpm / 60.0 / sr;

                if (playing && beat >= 0)
                {
                    const double size = 0.125 * (1 << k.div);
                    const double where = beat / size + 1.0e-6;
                    auto n = (juce::int64) std::floor (where);
                    if (n % 2 == 1 && where - n < swing) --n;   // swing: retrasa los pasos pares
                    if (n != v.last)
                    {
                        v.last = n;
                        const int period = k.dir == 2 ? juce::jmax (1, 2 * k.len - 2) : k.len;
                        int step = (int) (n % period);
                        if (k.dir == 1) step = k.len - 1 - step;
                        if (step >= k.len) step = period - step;
                        current[t] = step;
                        if (! k.mute && k.steps[step] > 0.01f) { v.env = k.steps[step]; v.penv = 1; v.phase = 0; }
                    }
                }
                else { v.last = -1; current[t] = -1; }

                v.env *= std::exp (-6.9f / (float) (k.dec * sr));
                v.amp += (v.env - v.amp) * smooth;
                const float sweep = std::pow (2.0f, k.penv * v.penv);
                float s;

                if (t == 0)
                {
                    v.penv *= std::exp (-6.9f / (float) (k.dec * sr));
                    if (i % 16 == 0)
                        filter.setCutoffFrequency (juce::jmin ((float) (sr * 0.45), k.tone * sweep));
                    s = filter.processSample (0, random.nextFloat() * 2.0f - 1.0f);
                }
                else
                {
                    v.penv *= std::exp (-6.9f / (float) (k.extra * sr));
                    s = (float) std::sin (v.phase * juce::MathConstants<double>::twoPi);
                    v.phase += juce::jmin (0.45, k.tone * sweep / sr);
                    v.phase -= std::floor (v.phase);
                }
                const float x = s * v.amp * k.lvl * 0.5f;
                sum[0] += x * juce::jmin (1.0f, 1.0f - k.pan);
                sum[1] += x * juce::jmin (1.0f, 1.0f + k.pan);
            }

            for (int ch = 0; ch < juce::jmin (2, buf.getNumChannels()); ++ch)
            {
                const float dry = std::tanh (sum[ch] * drive) / std::tanh (drive);
                const float wet = delay.popSample (ch);
                delay.pushSample (ch, dry + wet * fb);
                buf.setSample (ch, i, juce::jlimit (-1.0f, 1.0f, (dry + wet * mix) * main));
            }
        }
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const S getName() const override { return "Cuatro Pulsos"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const S getProgramName (int) override { return {}; }
    void changeProgramName (int, const S&) override {}
    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, data);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size)) state.replaceState (juce::ValueTree::fromXml (*xml));
    }

    APVTS state;
    Voice voices[4];
    juce::dsp::StateVariableTPTFilter<float> filter;
    juce::dsp::DelayLine<float> delay;
    juce::Random random;
    double sr = 44100;
    std::atomic<int> current[4] { -1, -1, -1, -1 };
};

static const juce::Colour tint[] = { juce::Colour (0xffff6b9d), juce::Colour (0xffffc857),
                                     juce::Colour (0xff4ee6c1), juce::Colour (0xff8f9bff) };

struct Look : juce::LookAndFeel_V4
{
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float from, float to, juce::Slider& s) override
    {
        const auto c = juce::Rectangle<int> (x, y, w, h).toFloat().getCentre();
        const float r = juce::jmin (w, h) * 0.5f - 4.0f, angle = from + pos * (to - from);
        auto arc = [&] (float end, juce::Colour col)
        {
            juce::Path p;
            p.addCentredArc (c.x, c.y, r, r, 0, from, end, true);
            g.setColour (col);
            g.strokePath (p, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        };
        arc (to, juce::Colour (0xff343a5e));
        arc (angle, s.findColour (juce::Slider::trackColourId));
        g.setColour (juce::Colours::white);
        g.fillEllipse (juce::Rectangle<float> (7, 7).withCentre (c.getPointOnCircumference (r - 8.0f, angle)));
    }
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                           juce::Slider::SliderStyle, juce::Slider& s) override
    {
        const auto box = juce::Rectangle<int> (x, y, w, h).toFloat();
        const auto col = s.findColour (juce::Slider::trackColourId);
        g.setColour (juce::Colour (0xff111322));
        g.fillRoundedRectangle (box, 5.0f);
        g.setColour (col);
        if (s.getValue() > 0.01) g.fillRoundedRectangle (box.withTop (juce::jmin (pos, box.getBottom() - 4.0f)), 5.0f);
        g.setColour (col.withAlpha (0.35f));
        g.drawRoundedRectangle (box, 5.0f, 1.0f);
    }
};

struct Editor : juce::AudioProcessorEditor, juce::Timer
{
    Editor (Proc& p) : AudioProcessorEditor (p), proc (p)
    {
        look.setColour (juce::Slider::trackColourId, juce::Colours::white);
        setLookAndFeel (&look);
        const char* titles[] = { "Pasos", "Nivel", "Tono Hz", "Caida s", "Barrido", "", "Paneo" };

        for (int t = 0; t < 4; ++t)
        {
            const S n (t);
            const int y = 40 + t * 125;
            label (trackName[t], 10, y + 20, 80);
            auto* b = buttons.add (new juce::TextButton ("Azar"));
            b->setBounds (15, y + 50, 70, 24);
            b->onClick = [this, n]
            {
                for (int i = 0; i < 16; ++i)
                {
                    auto* param = proc.state.getParameter ("s" + n + "_" + S (i));
                    param->beginChangeGesture();
                    param->setValueNotifyingHost (random.nextFloat() < 0.35f ? 0.3f + 0.7f * random.nextFloat() : 0.0f);
                    param->endChangeGesture();
                }
            };
            addAndMakeVisible (b);

            auto* m = mutes.add (new juce::ToggleButton ("Silencio"));
            m->setBounds (12, y + 82, 85, 24);
            addAndMakeVisible (m);
            ma.add (new APVTS::ButtonAttachment (proc.state, "mute" + n, *m));

            const int first = sliders.size();
            for (int i = 0; i < 16; ++i)
                slider ("s" + n + "_" + S (i), juce::Slider::LinearBarVertical, 100 + i * 26 + (i / 4) * 6, y + 5, 22, 100);

            combo ("div" + n, 540, y + 10);
            combo ("dir" + n, 540, y + 45);
            if (t == 0) combo ("ntype", 540, y + 80);

            for (int k = 0; k < 7; ++k)
            {
                label (k != 5 ? titles[k] : (t == 0 ? "Reson." : "T. barrido"), 650 + k * 68, y, 66);
                slider (knobIds[k] + n, juce::Slider::RotaryVerticalDrag, 650 + k * 68, y + 20, 66, 85);
            }
            for (int i = first; i < sliders.size(); ++i)
                sliders[i]->setColour (juce::Slider::trackColourId, tint[t]);
        }

        const char* ids[] = { "drive", "dfb", "dmix", "main", "swing" };
        const char* names[] = { "Distorsion", "Eco: repet.", "Eco: mezcla", "Volumen", "Swing" };
        for (int k = 0; k < 5; ++k)
        {
            label (names[k], 20 + k * 180, 565, 90);
            slider (ids[k], juce::Slider::RotaryVerticalDrag, 110 + k * 180, 545, 66, 70);
        }
        label ("Eco: tiempo", 940, 545, 110);
        combo ("dtime", 945, 575);
        setSize (1140, 625);
        startTimerHz (30);
    }
    ~Editor() override { setLookAndFeel (nullptr); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff171a2b));
        g.setColour (juce::Colour (0xff232842));
        for (int t = 0; t < 4; ++t) g.fillRoundedRectangle (5.0f, 40.0f + t * 125, 1130.0f, 118.0f, 8.0f);
        g.setColour (juce::Colours::white);
        g.setFont (22.0f);
        g.drawText ("CUATRO PULSOS", 15, 5, 300, 30, juce::Justification::centredLeft);
        for (int t = 0; t < 4; ++t)
        {
            g.setColour (tint[t]);
            g.fillRoundedRectangle (5.0f, 40.0f + t * 125, 6.0f, 118.0f, 3.0f);
            const int i = proc.current[t].load();
            if (i >= 0) g.fillRoundedRectangle (100.0f + i * 26 + (i / 4) * 6, 150.0f + t * 125, 22.0f, 5.0f, 2.0f);
        }
    }

    void timerCallback() override { repaint (0, 40, 540, 500); }

    void label (const S& text, int x, int y, int w)
    {
        auto* l = labels.add (new juce::Label ({}, text));
        l->setJustificationType (juce::Justification::centred);
        l->setBounds (x, y, w, 20);
        addAndMakeVisible (l);
    }
    void slider (const S& id, juce::Slider::SliderStyle style, int x, int y, int w, int h)
    {
        auto* s = sliders.add (new juce::Slider (style, juce::Slider::TextBoxBelow));
        if (style == juce::Slider::LinearBarVertical) s->setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        else s->setTextBoxStyle (juce::Slider::TextBoxBelow, false, 60, 16);
        s->setBounds (x, y, w, h);
        addAndMakeVisible (s);
        sa.add (new APVTS::SliderAttachment (proc.state, id, *s));
    }
    void combo (const S& id, int x, int y)
    {
        auto* c = combos.add (new juce::ComboBox());
        c->addItemList (proc.state.getParameter (id)->getAllValueStrings(), 1);
        c->setBounds (x, y, 100, 26);
        addAndMakeVisible (c);
        ca.add (new APVTS::ComboBoxAttachment (proc.state, id, *c));
    }

    Proc& proc;
    juce::Random random;
    Look look;
    juce::OwnedArray<juce::ToggleButton> mutes;
    juce::OwnedArray<APVTS::ButtonAttachment> ma;
    juce::OwnedArray<juce::Label> labels;
    juce::OwnedArray<juce::TextButton> buttons;
    juce::OwnedArray<juce::Slider> sliders;
    juce::OwnedArray<juce::ComboBox> combos;
    juce::OwnedArray<APVTS::SliderAttachment> sa;
    juce::OwnedArray<APVTS::ComboBoxAttachment> ca;
};

juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
