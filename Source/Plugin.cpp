#include <juce_audio_utils/juce_audio_utils.h>

using APVTS = juce::AudioProcessorValueTreeState;
enum Mode { piano, toy, glock, xylo };

struct AnyNote : juce::SynthesiserSound {
    bool appliesToNote (int) override { return true; }
    bool appliesToChannel (int) override { return true; }
};

// One note: a set of decaying sine waves plus a short hammer/mallet noise
struct KeyVoice : juce::SynthesiserVoice {
    struct Partial { double phase = 0, step = 0; float amp = 0, decay = 1; };
    APVTS& p;
    std::array<Partial, 16> parts;
    int count = 0, mode = 0, age = 0;
    float click = 0, clickDecay = 0, lp = 0, release = 1, releaseStep = 1;
    juce::Random rng;

    KeyVoice (APVTS& s) : p (s) {}
    float get (const char* id) const { return p.getRawParameterValue (id)->load(); }
    bool canPlaySound (juce::SynthesiserSound*) override { return true; }
    float decayFor (double seconds) const { return (float) std::pow (0.001, 1.0 / (getSampleRate() * seconds)); }

    void add (double hz, float amp, double seconds)
    {
        if (hz > getSampleRate() * 0.45 || count >= (int) parts.size()) return;
        parts[(size_t) count++] = { 0.0, juce::MathConstants<double>::twoPi * hz / getSampleRate(), amp, decayFor (seconds) };
    }

    void startNote (int note, float velocity, juce::SynthesiserSound*, int) override
    {
        mode = (int) get ("mode");
        const double f = juce::MidiMessage::getMidiNoteInHertz (note);
        const double len = get ("decay");
        const float bright = get ("bright") * (0.5f + velocity);
        const float v = velocity * 0.25f;
        count = 0; age = 0; release = releaseStep = 1; lp = 0;

        if (mode == piano) {
            const double t = len * juce::jlimit (1.0, 12.0, 6.0 * std::sqrt (220.0 / f));
            for (int n = 1; n <= 12; ++n) {
                const double hz = f * n * std::sqrt (1.0 + 0.0004 * n * n); // stiff strings
                const float a = v * std::pow ((float) n, -2.2f + 1.4f * bright);
                add (hz, a, t / (1.0 + 0.35 * (n - 1)));
                if (n <= 4) add (hz * 1.0015, a * 0.5f, t / (1.0 + 0.35 * (n - 1))); // second string
            }
        } else {
            static const double ratios[3][4] = { { 1, 6.27, 17.55, 2.0 }, { 1, 2.76, 5.40, 8.93 }, { 1, 3.0, 6.0, 10.0 } };
            static const float amps[3][4]    = { { 1, 0.6f, 0.25f, 0.2f }, { 1, 0.5f, 0.3f, 0.15f }, { 1, 0.45f, 0.2f, 0.08f } };
            static const double times[3][4]  = { { 1.5, 0.35, 0.1, 0.5 }, { 4.0, 1.2, 0.5, 0.2 }, { 0.6, 0.15, 0.07, 0.04 } };
            for (int n = 0; n < 4; ++n)
                add (f * ratios[mode - 1][n], v * amps[mode - 1][n] * (n == 0 ? 1.5f : 2 * bright), len * times[mode - 1][n]);
        }
        click = v * get ("hard") * (mode == piano ? 0.6f : 1.2f);
        clickDecay = decayFor (mode == xylo ? 0.03 : 0.015);
    }

    void stopNote (float, bool tail) override
    {
        if (! tail) clearCurrentNote();
        else if (mode == piano) releaseStep = decayFor (0.25); // mallet instruments ring on
    }
    void pitchWheelMoved (int) override {}
    void controllerMoved (int, int) override {}

    void renderNextBlock (juce::AudioBuffer<float>& out, int start, int num) override
    {
        if (! isVoiceActive()) return;
        auto* d = out.getWritePointer (0);
        const float attack = (float) (getSampleRate() * 0.002);

        for (int i = start; i < start + num; ++i) {
            float x = 0, level = 0;
            for (int n = 0; n < count; ++n) {
                auto& q = parts[(size_t) n];
                x += q.amp * (float) std::sin (q.phase);
                q.phase += q.step;
                q.amp *= q.decay;
                level += q.amp;
            }
            lp += 0.4f * (rng.nextFloat() * 2 - 1 - lp);
            x += lp * click;
            click *= clickDecay;
            release *= releaseStep;
            d[i] += x * release * juce::jmin (1.0f, (float) age++ / attack);
            if ((level + click) * release < 0.0001f) { clearCurrentNote(); break; }
        }
    }
};

struct KeyBox : juce::AudioProcessor {
    APVTS params { *this, nullptr, "state", layout() };
    juce::Synthesiser synth;
    std::atomic<int> hits { 0 };

    KeyBox() : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true))
    {
        synth.addSound (new AnyNote());
        for (int i = 0; i < 24; ++i) synth.addVoice (new KeyVoice (params));
    }

    static APVTS::ParameterLayout layout()
    {
        APVTS::ParameterLayout l;
        l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "mode", 1 }, "Instrument",
               juce::StringArray { "Piano", "Toy Piano", "Glockenspiel", "Xylophone" }, 0));
        auto knob = [&l] (const char* id, const char* name, float lo, float hi, float def) {
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name, lo, hi, def));
        };
        knob ("bright", "Brightness", 0, 1, 0.5f);
        knob ("decay", "Decay length", 0.25f, 2, 1);
        knob ("hard", "Hammer / mallet noise", 0, 1, 0.4f);
        knob ("volume", "Volume", 0, 1, 0.7f);
        return l;
    }

    void prepareToPlay (double sr, int) override { synth.setCurrentPlaybackSampleRate (sr); }

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        audio.clear();
        for (const auto m : midi) if (m.getMessage().isNoteOn()) ++hits;
        synth.renderNextBlock (audio, midi, 0, audio.getNumSamples());

        const float volume = params.getRawParameterValue ("volume")->load();
        auto* d = audio.getWritePointer (0);
        for (int i = 0; i < audio.getNumSamples(); ++i) d[i] = std::tanh (d[i] * volume);
        for (int c = 1; c < audio.getNumChannels(); ++c) audio.copyFrom (c, 0, audio, 0, 0, audio.getNumSamples());
    }

    void releaseResources() override {}
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "KeyBox"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 2; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        if (auto xml = params.copyState().createXml()) copyXmlToBinary (*xml, data);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size)) params.replaceState (juce::ValueTree::fromXml (*xml));
    }
};

struct KeyEditor : juce::AudioProcessorEditor, private juce::Timer {
    KeyBox& box;
    juce::TextButton buttons[4];
    juce::Slider knobs[4];
    juce::Label labels[4];
    std::unique_ptr<APVTS::SliderAttachment> links[4];
    int mode = 0, seen = 0;
    float bounce = 0;
    juce::ParameterAttachment choice;

    KeyEditor (KeyBox& b) : AudioProcessorEditor (b), box (b),
        choice (*b.params.getParameter ("mode"), [this] (float v) {
            mode = (int) v;
            for (int i = 0; i < 4; ++i) buttons[i].setToggleState (i == mode, juce::dontSendNotification);
            repaint(); })
    {
        const char* names[] = { "Piano", "Toy Piano", "Glockenspiel", "Xylophone" };
        const char* ids[]   = { "bright", "decay", "hard", "volume" };
        const char* fun[]   = { "Sparkle", "Ring-a-ling", "Bonk!", "LOUDNESS" };

        for (int i = 0; i < 4; ++i) {
            buttons[i].setButtonText (names[i]);
            buttons[i].setColour (juce::TextButton::buttonColourId, juce::Colour (0xff5b4a8a));
            buttons[i].setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffff5c8a));
            buttons[i].onClick = [this, i] { choice.setValueAsCompleteGesture ((float) i); };
            addAndMakeVisible (buttons[i]);

            knobs[i].setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            knobs[i].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            knobs[i].setColour (juce::Slider::rotarySliderFillColourId, juce::Colour (0xffffd23f));
            knobs[i].setColour (juce::Slider::thumbColourId, juce::Colour (0xffff5c8a));
            addAndMakeVisible (knobs[i]);
            links[i] = std::make_unique<APVTS::SliderAttachment> (b.params, ids[i], knobs[i]);

            labels[i].setText (fun[i], juce::dontSendNotification);
            labels[i].setJustificationType (juce::Justification::centred);
            addAndMakeVisible (labels[i]);
        }
        choice.sendInitialUpdate();
        seen = b.hits.load();
        setSize (640, 460);
        startTimerHz (30);
    }

    void timerCallback() override
    {
        const int now = box.hits.load();
        if (now != seen) { seen = now; bounce = 1; }
        else if (bounce < 0.01f) return;
        repaint();
        bounce *= 0.8f;
    }

    void resized() override
    {
        for (int i = 0; i < 4; ++i) {
            buttons[i].setBounds (16 + i * 154, 56, 146, 34);
            knobs[i].setBounds (30 + i * 154, 340, 118, 84);
            labels[i].setBounds (30 + i * 154, 424, 118, 24);
        }
    }

    void paint (juce::Graphics& g) override
    {
        using C = juce::Colour;
        g.fillAll (C (0xff2b2150));
        g.setColour (juce::Colours::white);
        g.setFont (juce::FontOptions (30.0f, juce::Font::bold));
        g.drawText ("KeyBox", 0, 10, getWidth(), 36, juce::Justification::centred);

        auto box_ = [&g] (float x, float y, float w, float h, C c, float round) {
            g.setColour (c); g.fillRoundedRectangle (x, y, w, h, round);
        };
        auto dot = [&g] (float x, float y, float r, C c) { g.setColour (c); g.fillEllipse (x - r, y - r, 2 * r, 2 * r); };

        g.saveState();
        g.addTransform (juce::AffineTransform::translation (0, -14 * bounce));

        if (mode < 2) { // pianos
            const bool toyPiano = mode == 1;
            const C body (toyPiano ? 0xffe8433f : 0xff15151c);
            const float x = toyPiano ? 190.0f : 130.0f, w = 640 - 2 * x, top = toyPiano ? 140.0f : 112.0f;
            box_ (x + 20, 280, 20, 45, body, 4);
            box_ (x + w - 40, 280, 20, 45, body, 4);
            box_ (x, top, w, 290 - top, body, toyPiano ? 30.0f : 14.0f);
            const float key = (w - 30) / 10;
            for (int i = 0; i < 10; ++i) box_ (x + 15 + i * key, 230, key - 2, 52, juce::Colours::white, 3);
            for (int i : { 0, 1, 3, 4, 5, 7, 8 }) box_ (x + 15 + i * key + key * 0.65f, 230, key * 0.65f, 30, C (0xff222222), 2);
        } else { // bars
            const C rainbow[] = { C (0xffff595e), C (0xffff924c), C (0xffffca3a), C (0xff8ac926),
                                  C (0xff36c5b0), C (0xff1982c4), C (0xff6a4c93), C (0xffd65db1) };
            const C rail (mode == 2 ? 0xff555566 : 0xff8b5a2b);
            box_ (110, 165, 420, 14, rail, 6);
            box_ (110, 260, 420, 14, rail, 6);
            for (int i = 0; i < 8; ++i) {
                const float x = 122 + i * 50.0f, h = 190 - i * 13.0f, y = 220 - h / 2;
                box_ (x, y, 40, h, mode == 2 ? C (i % 2 ? 0xffc9d6e8 : 0xffe8f1ff) : rainbow[i], 9);
                dot (x + 20, y + 12, 4, C (0xff444444));
                dot (x + 20, y + h - 12, 4, C (0xff444444));
            }
            g.setColour (C (0xffd9a86c));
            g.drawLine (60, 320, 125, 225, 7);
            g.drawLine (580, 320, 515, 225, 7);
            dot (125, 225, 17, C (0xffff5c8a));
            dot (515, 225, 17, C (0xffffd23f));
        }

        // a happy face on every instrument
        const float fy = mode == 1 ? 180.0f : mode == 0 ? 160.0f : 200.0f;
        for (float ex : { 292.0f, 348.0f }) {
            dot (ex, fy, 15, juce::Colours::white);
            dot (ex, fy + 3, 7, juce::Colours::black);
        }
        juce::Path smile;
        smile.startNewSubPath (298, fy + 24);
        smile.quadraticTo (320, fy + 44 + 16 * bounce, 342, fy + 24);
        g.setColour (C (0xffff5c8a));
        g.strokePath (smile, juce::PathStrokeType (6));
        g.restoreState();
    }
};

juce::AudioProcessorEditor* KeyBox::createEditor() { return new KeyEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new KeyBox(); }
