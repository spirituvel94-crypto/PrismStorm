#include <juce_audio_utils/juce_audio_utils.h>

enum { CHOP, SMASH, FILTER, SWIRL, ECHO, SPACE, STUTTER, SPIN };
static const char* fxName[8] = {"Beat Chopper","Smasher","Filter","Flange / Phase","Echo","Space","Stutter","Spin"};
static const char* presetList[8] = {
 "Straight 8ths|Offbeat|Gallop|Triplet Feel|Rolling 16ths|Broken|32nd Burst|Sparse|Syncopated|Machine Gun",
 "Warm|Punch|Crunch|Pump Light|Pump Deep|Hot Pump|Fuzz Edge|Glue|Slam|Total Smash",
 "High Sweep Up|High Sweep Fast|Acid Peak|Vowel Low|Vowel High|Wobble Peak|Step Peaks|Rising Peak|Air Lift|Laser Peak",
 "Flange Slow|Flange Jet|Flange Fast|Flange Metal|Flange Deep|Phase Slow|Phase Swirl|Phase Fast|Phase Vocal|Phase Deep",
 "16th|8th|Dotted 8th|Quarter|Triplet|Ping 8th|Ping Dotted|Ping Triplet|Long Throw|Fast Zap",
 "Small Room|Booth|Plate|Hall|Big Hall|Dark Cave|Bright Sky|Festival|Cathedral|Infinite",
 "Half Beat|Quarter|8th Roll|16th Roll|32nd Zip|Triplet|Fast Triplet|Speed Up|Bar End|Glitch Mix",
 "Bar Pan|Half Pan|Beat Pan|8th Pan|16th Flutter|Triplet Pan|Wide Slow|Wide Beat|Hard Bounce|Orbit"};
static const juce::uint32 fxColour[8] = {0xffff3b7f,0xffff8a00,0xffffd60a,0xff3ddc57,0xff00d4ff,0xff4d7cff,0xffa855f7,0xffff4fd8};
static const float TWO_PI = 6.2831853f;

struct Ring
{
    std::vector<float> d[2]; int w = 0;
    void size (int n) { for (auto& c : d) c.assign ((size_t) n, 0.f); w = 0; }
    float read (int ch, float back) const
    {
        const int n = (int) d[0].size();
        float p = (float) w - back; while (p < 0) p += (float) n;
        const int i = (int) p; const float f = p - (float) i;
        return d[ch][(size_t) (i % n)] * (1 - f) + d[ch][(size_t) ((i + 1) % n)] * f;
    }
    void write (float l, float r) { d[0][(size_t) w] = l; d[1][(size_t) w] = r; w = (w + 1) % (int) d[0].size(); }
};

struct Storm : juce::AudioProcessor
{
    juce::AudioProcessorValueTreeState state;
    std::atomic<int> beat16 { 0 };
    std::atomic<bool> bursting { false };

    Storm() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo(), true)
                                               .withOutput ("Out", juce::AudioChannelSet::stereo(), true)),
              state (*this, nullptr, "STORM", layout()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        auto knob = [&l] (const juce::String& id, const juce::String& name, float def)
        { l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name, juce::NormalisableRange<float> (0, 1, .01f), def)); };
        for (int i = 0; i < 8; ++i)
        {
            knob ("k" + juce::String (i), fxName[i], 0);
            l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "p" + juce::String (i), 1 },
                   juce::String (fxName[i]) + " preset", juce::StringArray::fromTokens (presetList[i], "|", ""), 0));
        }
        knob ("depth", "Depth", .8f); knob ("intensity", "Intensity", .5f); knob ("level", "Level", 1);
        l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "surprise", 1 }, "Surprise", false));
        return l;
    }
    float get (const juce::String& id) const { return state.getRawParameterValue (id)->load(); }

    void prepareToPlay (double rate, int) override
    {
        sr = (float) rate;
        echo.size ((int) rate * 3); hist.size ((int) rate * 3); flange.size ((int) rate / 20);
        reverb.setSampleRate (rate); reverb.reset();
        low1[0] = low1[1] = low2[0] = low2[1] = ic1[0] = ic1[1] = ic2[0] = ic2[1] = 0;
        for (auto& a : ap) a[0] = a[1] = 0;
        for (auto& a : amt) a = 0;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        return b.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && b.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals nd;
        double bpm = 195;
        if (auto* head = getPlayHead())
            if (auto p = head->getPosition())
            {
                if (p->getBpm()) bpm = *p->getBpm();
                if (p->getIsPlaying() && p->getPpqPosition()) pos = juce::jmax (0.0, *p->getPpqPosition());
            }
        bpm = juce::jlimit (60.0, 300.0, bpm);
        const float spb = sr * 60 / (float) bpm;
        const float depth = get ("depth"), inten = get ("intensity"), level = get ("level");

        float target[8]; int pre[8];
        for (int i = 0; i < 8; ++i) { target[i] = get ("k" + juce::String (i)) * depth; pre[i] = (int) get ("p" + juce::String (i)); }

        // Surprise: two or three random effects for one bar, then your settings return.
        const bool pressed = get ("surprise") > .5f;
        if (pressed && ! wasPressed)
        {
            const int safe[6] = { CHOP, FILTER, SWIRL, ECHO, STUTTER, SPIN };
            for (auto& v : burstPre) v = -1;
            for (int n = 0; n < 3; ++n) burstPre[safe[rng.nextInt (6)]] = rng.nextInt (10);
            burstEnd = pos + 4; burstOn = true;
        }
        wasPressed = pressed;
        if (burstOn && (pos >= burstEnd || pos < burstEnd - 5)) burstOn = false;
        if (burstOn)
            for (int i = 0; i < 8; ++i)
                if (burstPre[i] >= 0) { pre[i] = burstPre[i]; target[i] = juce::jmax (target[i], .75f * depth); }
        bursting = burstOn;

        juce::Reverb::Parameters rp;
        rp.roomSize = .2f + pre[SPACE] * .087f; rp.damping = pre[SPACE] == 5 ? .9f : .3f;
        rp.wetLevel = .33f; rp.dryLevel = 0; rp.width = 1;
        reverb.setParameters (rp);

        const int chopPat[10] = {0x5555,0xAAAA,0xDDDD,0x9249,0xEEEF,0xB6D5,0xFF55,0x1111,0x94A5,0x5555};
        const float echoBeats[10] = {.25f,.5f,.75f,1,.3333f,.5f,.75f,.3333f,1.5f,.125f};
        const float swirlBeats[10] = {16,8,1,4,8,16,4,1,2,8};
        const float slices[10] = {.5f,.25f,.125f,.25f,.0625f,.3333f,.1667f,.25f,.125f,.25f};
        const float panBeats[10] = {4,2,1,.5f,.25f,.6667f,8,1,.5f,3};
        const float fade = 1 - std::exp (-1 / (.002f * sr)), slew = 1 - std::exp (-1 / (.01f * sr));
        const float split = 1 - std::exp (-TWO_PI * 160 / sr);
        float* out[2] = { buf.getWritePointer (0), buf.getWritePointer (1) };

        for (int s = 0; s < buf.getNumSamples(); ++s)
        {
            for (int i = 0; i < 8; ++i) amt[i] += (target[i] - amt[i]) * slew;
            const float beatPos = (float) std::fmod (pos, 1.0), bar = (float) std::fmod (pos, 4.0);
            float low[2], x[2];
            // Kick and bass stay out of the rhythm effects.
            for (int c = 0; c < 2; ++c)
            {
                const float in = out[c][s];
                low1[c] += split * (in - low1[c]); low2[c] += split * (low1[c] - low2[c]);
                low[c] = low2[c]; x[c] = in - low2[c];
            }

            // Stutter: repeat the first slice of each window.
            hist.write (x[0], x[1]);
            {
                const int p = pre[STUTTER];
                const float window = p == 8 ? 4.f : (p < 2 ? 2.f : 1.f);
                const float ph = (float) std::fmod (pos, (double) window);
                float len = slices[p];
                if (p == 7) len = ph < .5f ? .25f : .125f;
                if (p == 9) len = slices[(int) (pos * 2) % 7];
                const bool live = ph < len || (p == 8 && ph < 3);
                const float back = std::floor (ph / len) * len * spb;
                const float edge = std::fmod (ph, len) / len;
                const float soft = juce::jmin (1.f, juce::jmin (edge, 1 - edge) * len * spb / (.002f * sr));
                if (! live) for (int c = 0; c < 2; ++c) x[c] += amt[STUTTER] * (hist.read (c, back + 1) * soft - x[c]);
            }

            // Chopper
            {
                const int p = pre[CHOP];
                const int step = (int) (pos * (p == 6 || p == 9 ? 8 : 4)) % 16;
                const float open = (chopPat[p] >> step) & 1 ? 1.f : 0.f;
                chopGain += (open - chopGain) * fade;
                for (auto& v : x) v *= 1 - amt[CHOP] * (1 - chopGain);
            }

            // Flanger (presets 1-5) or phaser (6-10)
            {
                const int p = pre[SWIRL];
                const float lfo = .5f + .5f * std::sin (TWO_PI * (float) std::fmod (pos / swirlBeats[p], 1.0));
                const float fb = .25f + inten * .55f;
                float wet[2];
                for (int c = 0; c < 2; ++c)
                {
                    wet[c] = flange.read (c, sr * (.0004f + lfo * (p == 4 ? .007f : .003f)));
                    if (p >= 5)
                    {
                        const float f = 250 * std::pow (2.f, lfo * (p == 9 ? 5.f : 3.5f));
                        const float t = std::tan (3.14159f * f / sr), a = (t - 1) / (t + 1);
                        float v = x[c];
                        for (int n = 0; n < 4; ++n) { const float y = a * v + ap[n][c]; ap[n][c] = v - a * y; v = y; }
                        wet[c] = v;
                    }
                }
                flange.write (x[0] + wet[0] * (p < 5 ? fb : 0), x[1] + wet[1] * (p < 5 ? fb : 0));
                for (int c = 0; c < 2; ++c) x[c] += amt[SWIRL] * .7f * wet[c];
            }

            // Spin
            {
                const int p = pre[SPIN];
                const float m = std::sin (TWO_PI * (float) std::fmod (pos / panBeats[p], 1.0));
                x[0] *= 1 - amt[SPIN] * .9f * juce::jmax (0.f, m);
                x[1] *= 1 - amt[SPIN] * .9f * juce::jmax (0.f, -m);
            }

            // Echo and space are added on top, so the song stays clear.
            {
                const int p = pre[ECHO];
                const float t = juce::jmin (echoBeats[p] * spb, sr * 2.9f);
                const float a = echo.read (0, t), b = echo.read (1, t), fb = .2f + inten * .6f;
                const bool ping = p >= 5 && p <= 7;
                echo.write (x[0] * amt[ECHO] + (ping ? b : a) * fb, (ping ? 0 : x[1] * amt[ECHO]) + (ping ? a : b) * fb);
                float vl = x[0] * amt[SPACE], vr = x[1] * amt[SPACE];
                reverb.processStereo (&vl, &vr, 1);
                x[0] += a * .7f + vl * .8f; x[1] += b * .7f + vr * .8f;
            }

            // Filter: high-pass sweeps and resonant boosts only, never a muffling low-pass.
            {
                const int p = pre[FILTER];
                const float cyc = (float) std::fmod (pos / (p == 1 || p == 5 ? 1.0 : 8.0), 1.0);
                float m = .5f - .5f * std::cos (TWO_PI * cyc);
                if (p == 6) m = (float) ((int) (pos * 4) * 5 % 8) / 7;
                if (p == 7) m = bar / 4;
                float f = 200 * std::pow (2.f, m * 4 + (p == 4 || p == 9 ? 2 : 0));
                if (p == 8) f = 3000 + 5000 * m;
                const float g = std::tan (3.14159f * juce::jmin (f, sr * .45f) / sr), k = 1 / (1 + inten * 6);
                const float a1 = 1 / (1 + g * (g + k));
                for (int c = 0; c < 2; ++c)
                {
                    const float full = x[c] + low[c];
                    const float v3 = full - ic2[c], v1 = a1 * ic1[c] + g * a1 * v3, v2 = ic2[c] + g * v1;
                    ic1[c] = 2 * v1 - ic1[c]; ic2[c] = 2 * v2 - ic2[c];
                    const float high = full - k * v1 - v2;
                    x[c] = p < 2 ? full + amt[FILTER] * (high - full) : full + amt[FILTER] * v1 * k * 1.8f;
                }
            }

            // Smasher, level and a safety limiter
            {
                const int p = pre[SMASH];
                const bool pump = p >= 3 && p <= 5;
                const float drive = 1 + (1 + p) * (.3f + inten);
                const float duck = pump ? 1 - amt[SMASH] * (1 - std::sqrt (beatPos)) * .8f : 1.f;
                for (int c = 0; c < 2; ++c)
                {
                    float v = x[c];
                    v += amt[SMASH] * (std::tanh (v * drive) / std::tanh (drive) * .85f - v);
                    v *= duck * level;
                    const float mag = std::abs (v);
                    if (mag > .9f) v = std::copysign (.9f + .1f * std::tanh ((mag - .9f) * 10), v);
                    out[c][s] = v;
                }
            }
            pos += 1 / spb;
        }
        beat16 = (int) (pos * 4) % 16;
    }

    const juce::String getName() const override { return "Prism Storm"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& m) override { if (auto x = state.copyState().createXml()) copyXmlToBinary (*x, m); }
    void setStateInformation (const void* d, int n) override { if (auto x = getXmlFromBinary (d, n)) state.replaceState (juce::ValueTree::fromXml (*x)); }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;

    float sr = 44100, low1[2] {}, low2[2] {}, ic1[2] {}, ic2[2] {}, ap[4][2] {}, amt[8] {}, chopGain = 1;
    double pos = 0, burstEnd = 0;
    bool wasPressed = false, burstOn = false;
    int burstPre[8] {};
    juce::Random rng;
    Ring echo, hist, flange;
    juce::Reverb reverb;
};

struct Editor : juce::AudioProcessorEditor, private juce::Timer
{
    Storm& storm;
    juce::Slider knob[8], global[3];
    juce::ComboBox preset[8];
    juce::TextButton surprise { "SURPRISE" };
    std::unique_ptr<juce::SliderParameterAttachment> kl[8], gl[3];
    std::unique_ptr<juce::ComboBoxParameterAttachment> pl[8];

    explicit Editor (Storm& p) : AudioProcessorEditor (p), storm (p)
    {
        for (int i = 0; i < 8; ++i)
        {
            const int x = 10 + (i % 4) * 185, y = 70 + (i / 4) * 210;
            const juce::Colour col (fxColour[i]);
            knob[i].setSliderStyle (juce::Slider::RotaryVerticalDrag);
            knob[i].setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            knob[i].setColour (juce::Slider::rotarySliderFillColourId, col);
            knob[i].setColour (juce::Slider::thumbColourId, juce::Colours::white);
            knob[i].setBounds (x + 30, y + 28, 115, 115);
            preset[i].addItemList (juce::StringArray::fromTokens (presetList[i], "|", ""), 1);
            preset[i].setColour (juce::ComboBox::outlineColourId, col);
            preset[i].setBounds (x + 12, y + 156, 151, 28);
            addAndMakeVisible (knob[i]); addAndMakeVisible (preset[i]);
            kl[i] = std::make_unique<juce::SliderParameterAttachment> (*storm.state.getParameter ("k" + juce::String (i)), knob[i]);
            pl[i] = std::make_unique<juce::ComboBoxParameterAttachment> (*storm.state.getParameter ("p" + juce::String (i)), preset[i]);
        }
        const char* ids[3] = {"depth","intensity","level"};
        for (int i = 0; i < 3; ++i)
        {
            global[i].setSliderStyle (juce::Slider::LinearHorizontal);
            global[i].setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            global[i].setBounds (15 + i * 180, 515, 165, 28);
            addAndMakeVisible (global[i]);
            gl[i] = std::make_unique<juce::SliderParameterAttachment> (*storm.state.getParameter (ids[i]), global[i]);
        }
        surprise.setBounds (565, 495, 170, 55);
        surprise.setColour (juce::TextButton::buttonColourId, juce::Colour (0xffff3b7f));
        surprise.onStateChange = [this]
        {
            auto* q = storm.state.getParameter ("surprise");
            const float v = surprise.isDown() ? 1.f : 0.f;
            if (q->getValue() != v) q->setValueNotifyingHost (v);
        };
        addAndMakeVisible (surprise);
        setSize (750, 560);
        startTimerHz (30);
    }
    void timerCallback() override { repaint(); }
    void paint (juce::Graphics& g) override
    {
        g.setGradientFill ({ juce::Colour (0xff1b0b3a), 0, 0, juce::Colour (0xff03202e), 750, 560, false });
        g.fillAll();
        g.setFont (juce::Font (juce::FontOptions (28.f, juce::Font::bold)));
        g.setColour (juce::Colours::white);
        g.drawText ("PRISM STORM", 15, 12, 300, 36, juce::Justification::centredLeft);
        for (int i = 0; i < 16; ++i)
        {
            g.setColour (juce::Colour (fxColour[i / 2]).withAlpha (i == storm.beat16 ? 1.f : .25f));
            g.fillRoundedRectangle (370.f + i * 23, 20, 18, 18, 5);
        }
        g.setFont (juce::Font (juce::FontOptions (15.f, juce::Font::bold)));
        for (int i = 0; i < 8; ++i)
        {
            const juce::Rectangle<int> r (10 + (i % 4) * 185, 70 + (i / 4) * 210, 175, 200);
            const float v = (float) knob[i].getValue();
            const juce::Colour col (fxColour[i]);
            g.setColour (col.withAlpha (storm.bursting ? .35f : .08f + v * .25f));
            g.fillRoundedRectangle (r.toFloat(), 18);
            g.setColour (col);
            g.drawRoundedRectangle (r.toFloat(), 18, 2);
            g.drawText (fxName[i], r.withHeight (28), juce::Justification::centred);
        }
        g.setColour (juce::Colours::white);
        const char* t[3] = {"Depth","Intensity","Level"};
        for (int i = 0; i < 3; ++i) g.drawText (t[i], 15 + i * 180, 492, 165, 20, juce::Justification::centred);
    }
};

juce::AudioProcessorEditor* Storm::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Storm(); }
