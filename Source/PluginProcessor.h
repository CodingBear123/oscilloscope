/*  Oscilloscope processor: passes audio through untouched and captures the left channel for the scope.
    The audio thread never blocks or allocates; captures reach the editor through a lock-free double buffer. */

#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <vector>

class OscilloscopeAudioProcessor  : public juce::AudioProcessor
{
public:
    // Sync = free-running: continuously capture back-to-back windows of a
    // fixed length (bars or Hz) and hand each one to the GUI as it finishes.
    // AudioTriggered = wait for a transient, then record until the signal
    // actually goes quiet.
    enum class CaptureMode { audioTriggered, sync };
    enum class SyncUnit { bars, hertz };

    //==============================================================================
    OscilloscopeAudioProcessor();
    ~OscilloscopeAudioProcessor() override;

    //==============================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

   #ifndef JucePlugin_PreferredChannelConfigurations
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
   #endif

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    //==============================================================================
    // GUI-thread API for the capture display. captureGeneration increments each
    // time a new capture finishes, so the editor's timer can cheaply tell
    // "is there a new picture to show" without polling audio-thread state.
    int getCaptureGeneration() const noexcept
    {
        return captureGeneration.load();
    }

    // Copies the most recently finished capture into dest and returns its
    // length. Returns 0 if no capture has finished yet. Safe to call from the
    // GUI thread at any time -- the audio thread never writes to a buffer
    // that's currently published as "ready".
    int copyLatestCapture (std::vector<float>& dest) const
    {
        const juce::SpinLock::ScopedLockType lock (bufferResizeLock);
        const auto idx = readyBufferIndex.load();

        if (idx < 0)
            return 0;

        const auto len = juce::jmin (readyLength.load(), (int) captureBuffers[(size_t) idx].size());
        dest.assign (captureBuffers[(size_t) idx].begin(), captureBuffers[(size_t) idx].begin() + len);
        return len;
    }

    // Copies whatever has been captured *so far* this cycle, so the GUI can
    // draw the trace growing in as sound comes in rather than only revealing
    // it once the capture finishes. Returns 0 if nothing is in progress.
    int copyInProgressCapture (std::vector<float>& dest) const
    {
        const juce::SpinLock::ScopedLockType lock (bufferResizeLock);
        if (! activeCaptureRunning.load())
            return 0;

        const auto idx = activeBufferIndex.load();
        const auto len = juce::jmin (activeWriteProgress.load(), (int) captureBuffers[(size_t) idx].size());
        dest.assign (captureBuffers[(size_t) idx].begin(), captureBuffers[(size_t) idx].begin() + len);
        return len;
    }

    // Sync mode's cycle length in samples, for mapping the in-progress trace
    // to a stable x-axis while it's still growing.
    int getActiveSyncTargetSamples() const noexcept { return activeTargetSamples.load(); }

    // The bars/Hz-configured window length in samples, recomputed fresh every
    // block. Sync mode uses getActiveSyncTargetSamples() instead (locked in
    // at the start of each cycle so a mid-cycle settings change doesn't jump
    // the x-axis); AudioTriggered mode uses this directly, since it has no
    // "cycle start" moment to lock a value at.
    int getConfiguredWindowSamples() const noexcept { return configuredWindowSamples.load(); }

    int getTimeSignatureNumerator() const noexcept   { return timeSigNumerator.load(); }
    int getTimeSignatureDenominator() const noexcept { return timeSigDenominator.load(); }

    //==============================================================================
    // Settings pushed in from the editor's controls. All are read on the audio
    // thread via relaxed atomics; captureResetRequested makes a mode/unit
    // switch mid-capture clean rather than leaving stale state behind.
    void setCaptureMode (CaptureMode newMode) noexcept
    {
        captureModeAtomic.store ((int) newMode);
        captureResetRequested.store (true);
    }

    CaptureMode getCaptureMode() const noexcept
    {
        return (CaptureMode) captureModeAtomic.load();
    }

    void setSyncUnit (SyncUnit newUnit) noexcept
    {
        syncUnitAtomic.store ((int) newUnit);
        captureResetRequested.store (true);
    }

    /** Throws away whatever's being captured, for the Reset button. */
    void requestCaptureReset() noexcept { captureResetRequested.store (true); }
    bool isCaptureResetPending() const noexcept { return captureResetRequested.load(); }

    /** 1 playing, 0 stopped, -1 not known (no host transport, as in the Standalone). */
    int getHostPlaying() const noexcept { return hostPlaying.load (std::memory_order_relaxed); }

    // The window's size, kept here so it survives closing the editor and is saved with the session.
    int editorWidth = 0, editorHeight = 0;

    SyncUnit getSyncUnit() const noexcept
    {
        return (SyncUnit) syncUnitAtomic.load();
    }

    // Length of one sync cycle in bars, e.g. 0.0078125 for 1/128, 32.0 for 32 bars.
    void setSyncBars (float bars) noexcept        { syncBarsAtomic.store (bars); }
    float getSyncBars() const noexcept            { return syncBarsAtomic.load(); }

    void setSyncHz (float hz) noexcept            { syncHzAtomic.store (hz); }
    float getSyncHz() const noexcept              { return syncHzAtomic.load(); }

    double getCurrentBpm() const noexcept         { return currentBpm.load(); }

    //==============================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    //==============================================================================
    const juce::String getName() const override;

    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    //==============================================================================
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    //==============================================================================
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

private:
    //==============================================================================
    // Runs on the audio thread, once per sample. Dispatches to whichever
    // engine is active and applies a pending mode/unit switch cleanly.
    void processCaptureSample (float sample) noexcept;
    void processAudioTriggeredSample (float sample) noexcept;
    void processSyncSample (float sample) noexcept;
    void recordSampleAndCheckSilence (float sample) noexcept;
    void finishCapture() noexcept;
    int  computeConfiguredWindowSamples() const noexcept;

    // Envelope-follower tuning (audioTriggered mode). The start/stop
    // thresholds are deliberately different (hysteresis) so a decaying tail
    // sitting right at one level doesn't flicker the capture on and off.
    static constexpr float startThresholdDb   = -36.0f;
    static constexpr float stopThresholdDb    = -48.0f;
    static constexpr float envelopeAttackSecs = 0.002f;  // fast: catch the onset promptly
    static constexpr float envelopeReleaseSecs = 0.15f;  // slow: smooth over brief dips in a decaying hit
    static constexpr float silenceHoldSecs    = 0.3f;    // envelope must stay quiet this long before we call it "over"
    static constexpr float maxCaptureSecs     = 10.0f;   // hard cap so a sustained pad/sync cycle can't grow forever

    // A second, slower-attack envelope purely for telling "a fresh hit just
    // landed" apart from "still riding the tail of the same sound" -- see
    // awaitingRelease below. During pure decay the two track each other
    // closely (same release rate); a genuine new transient makes the fast
    // one jump well above the slow one, since the slow one can't keep up.
    static constexpr float envelopeSlowAttackSecs = 0.03f;
    static constexpr float onsetRatio = 1.6f;

    float startThresholdLinear   = 0.0f;
    float stopThresholdLinear    = 0.0f;
    float envelopeAttackCoeff    = 0.0f;
    float envelopeReleaseCoeff   = 0.0f;
    float envelopeSlowAttackCoeff = 0.0f;
    int   silenceHoldSamples     = 0;
    float envelopeLevel          = 0.0f;
    float envelopeSlow           = 0.0f;

    // Shared by all engines.
    bool  isCapturing        = false;
    int   captureWriteIndex  = 0;
    int   silenceCounter     = 0;

    // AudioTriggered only: when the length cap cuts a capture off while the
    // envelope is still loud, a plain level check would immediately re-arm
    // on the tail of that same sound. This gates re-arming until either a
    // genuinely new onset is detected (see envelopeSlow/onsetRatio above --
    // handles rhythmic hits closer together than the cap, which never fully
    // go silent between each other) or the envelope actually drops to
    // silence (handles one long sustained/looping sound).
    bool awaitingRelease = false;

    // Double-buffered so the audio thread can keep writing the next capture
    // while the GUI thread reads out the previous one, without a lock.
    int writeBufferIndex = 0;
    std::array<std::vector<float>, 2> captureBuffers;

    // Only prepareToPlay (which resizes the buffers) and the editor's copies take this; the audio thread never
    // does. Without it, a sample-rate change with the editor open could free a buffer the editor is reading.
    mutable juce::SpinLock bufferResizeLock;

    std::atomic<int> readyBufferIndex { -1 };
    std::atomic<int> readyLength { 0 };
    std::atomic<int> captureGeneration { 0 };

    // Mirrors the in-progress capture, published once per block (not per
    // sample -- block-rate resolution is far more than the GUI's 60Hz poll
    // needs) so the GUI can draw it live while the audio thread keeps writing.
    std::atomic<int> activeBufferIndex { 0 };
    std::atomic<int> activeWriteProgress { 0 };
    std::atomic<int> activeTargetSamples { 0 };
    std::atomic<bool> activeCaptureRunning { false };
    std::atomic<int> configuredWindowSamples { 0 };

    // Editor-facing settings (written from the GUI thread, read on the audio
    // thread) and the tempo info needed to turn "bars" into samples.
    std::atomic<int> captureModeAtomic { (int) CaptureMode::audioTriggered };
    std::atomic<int> syncUnitAtomic    { (int) SyncUnit::bars };
    std::atomic<float> syncBarsAtomic  { 1.0f };
    std::atomic<float> syncHzAtomic    { 10.0f };
    std::atomic<bool> captureResetRequested { false };

    double currentSampleRate = 44100.0;
    std::atomic<double> currentBpm { 120.0 };
    std::atomic<int> timeSigNumerator { 4 };
    std::atomic<int> timeSigDenominator { 4 };
    std::atomic<int> hostPlaying { -1 };

    // The current capture's length cap in samples, locked in when it's armed
    // (from computeConfiguredWindowSamples()) so a mid-capture settings
    // change doesn't move the goalposts. Sync uses it as the cycle length;
    // AudioTriggered uses it to stop a sustained/looping sound at the
    // configured window instead of only on silence, so the very next hit can
    // re-arm immediately rather than waiting for it to decay quiet.
    int currentCaptureLengthCap = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OscilloscopeAudioProcessor)
};
