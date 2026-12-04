/*  OscilloscopeTests: feeds the processor signals with a known answer and checks what it captures.
    Exits 1 on a failure. */

#include "../PluginProcessor.h"
#include <iostream>

namespace
{
    int failures = 0, checks = 0;

    void check (bool ok, const juce::String& what)
    {
        ++checks;
        if (! ok)
        {
            ++failures;
            std::cout << "FAIL: " << what << std::endl;
        }
    }

    constexpr double testRate = 48000.0;
    constexpr int blockSize = 512;

    using Processor = OscilloscopeAudioProcessor;

    struct TestPlayHead : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> getPosition() const override
        {
            PositionInfo p;
            p.setBpm (120.0);
            p.setTimeSignature (TimeSignature { 7, 8 });
            p.setIsPlaying (true);
            return p;
        }
    };

    /** Runs `seconds` of a signal through the processor, block by block. Returns false if the audio was changed. */
    template <typename Signal>
    bool feed (Processor& p, double seconds, Signal&& signal)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        bool untouched = true;
        const auto total = (int) (seconds * testRate);

        for (int n = 0; n < total; n += blockSize)
        {
            const auto length = juce::jmin (blockSize, total - n);
            buffer.setSize (2, length, false, false, true);

            for (int i = 0; i < length; ++i)
                for (int c = 0; c < 2; ++c)
                    buffer.setSample (c, i, (float) signal (n + i));

            p.processBlock (buffer, midi);

            for (int i = 0; i < length; ++i)
                untouched = untouched && buffer.getSample (0, i) == (float) signal (n + i)
                                      && buffer.getSample (1, i) == (float) signal (n + i);
        }

        return untouched;
    }

    auto silence = [] (int) { return 0.0f; };
    auto square (float level)    { return [level] (int n) { return (n / 24) % 2 == 0 ? level : -level; }; }

    void prepare (Processor& p)
    {
        p.setPlayConfigDetails (2, 2, testRate, blockSize);
        p.prepareToPlay (testRate, blockSize);
    }

    void testSyncCaptureLength()
    {
        Processor p;
        prepare (p);
        p.setCaptureMode (Processor::CaptureMode::sync);
        p.setSyncUnit (Processor::SyncUnit::hertz);
        p.setSyncHz (100.0f);

        check (feed (p, 0.1, square (0.5f)), "the audio passes through unchanged");

        std::vector<float> capture;
        check (p.copyLatestCapture (capture) == 480, "100 Hz is a 480-sample window at 48 kHz");
        check (p.getCaptureGeneration() == 10, "free-running windows follow back to back");
    }

    void testBarsWindow()
    {
        Processor p;
        prepare (p);
        p.setSyncBars (1.0f);
        feed (p, 0.02, silence);
        check (p.getConfiguredWindowSamples() == 96000, "one 4/4 bar at the default 120 BPM is 2 s");
        check (p.getHostPlaying() == -1, "without a host the transport is unknown");

        TestPlayHead head;
        p.setPlayHead (&head);
        feed (p, 0.02, silence);
        check (p.getConfiguredWindowSamples() == 84000, "one 7/8 bar at 120 BPM is 1.75 s");
        check (p.getHostPlaying() == 1, "the host's transport is picked up");

        p.setSyncBars (32.0f);
        feed (p, 0.02, silence);
        check (p.getConfiguredWindowSamples() == 480000, "long windows stop at 10 s");
        p.setPlayHead (nullptr);
    }

    void testTriggeredCapture()
    {
        Processor p;
        prepare (p);
        p.setSyncBars (1.0f);
        std::vector<float> capture;

        feed (p, 1.0, square (0.01f));   // -40 dB, under the -36 dB start level
        check (p.getCaptureGeneration() == 0 && p.copyLatestCapture (capture) == 0, "quiet sound does not trigger");

        feed (p, 0.1, square (0.5f));
        check (p.copyInProgressCapture (capture) > 0, "a hit starts a capture that can be drawn while it grows");

        feed (p, 1.8, silence);
        const auto length = p.copyLatestCapture (capture);
        check (p.getCaptureGeneration() == 1, "one hit gives one capture");
        check (length > 4800 && length < 96000, "the capture ends once the sound has gone quiet");
        check (length > 0 && std::abs (capture.front()) > 0.4f, "the capture starts at the hit");
    }

    void testSustainedSoundRearmsOnlyAfterSilence()
    {
        Processor p;
        prepare (p);
        p.setSyncBars (0.25f);   // 0.5 s
        std::vector<float> capture;

        feed (p, 2.0, square (0.5f));
        check (p.getCaptureGeneration() == 1, "a held sound is captured once, not over and over");
        check (p.copyLatestCapture (capture) == 24000, "a held sound is cut off at the window");

        feed (p, 1.5, silence);
        feed (p, 0.6, square (0.5f));
        check (p.getCaptureGeneration() == 2, "the next hit after silence is captured");
    }

    void testResetAndState()
    {
        Processor p;
        prepare (p);
        std::vector<float> capture;

        feed (p, 0.1, square (0.5f));
        p.requestCaptureReset();
        check (p.isCaptureResetPending(), "a reset waits for the audio thread");
        feed (p, 0.02, silence);
        check (! p.isCaptureResetPending() && p.copyInProgressCapture (capture) == 0, "Reset drops the capture under way");

        p.editorWidth = 1234;
        p.editorHeight = 777;
        juce::MemoryBlock state;
        p.getStateInformation (state);
        Processor other;
        other.setStateInformation (state.getData(), (int) state.getSize());
        check (other.editorWidth == 1234 && other.editorHeight == 777, "the window size is saved with the session");
    }
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;

    testSyncCaptureLength();
    testBarsWindow();
    testTriggeredCapture();
    testSustainedSoundRearmsOnlyAfterSilence();
    testResetAndState();

    std::cout << checks << " checks, " << failures << " failures" << std::endl;
    return failures == 0 ? 0 : 1;
}
