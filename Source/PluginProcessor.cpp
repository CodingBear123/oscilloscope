#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>

//==============================================================================
OscilloscopeAudioProcessor::OscilloscopeAudioProcessor()
#ifndef JucePlugin_PreferredChannelConfigurations
     : AudioProcessor (BusesProperties()
                     #if ! JucePlugin_IsMidiEffect
                      #if ! JucePlugin_IsSynth
                       .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                      #endif
                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                     #endif
                       )
#endif
{
}

OscilloscopeAudioProcessor::~OscilloscopeAudioProcessor()
{
}

//==============================================================================
const juce::String OscilloscopeAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool OscilloscopeAudioProcessor::acceptsMidi() const
{
   #if JucePlugin_WantsMidiInput
    return true;
   #else
    return false;
   #endif
}

bool OscilloscopeAudioProcessor::producesMidi() const
{
   #if JucePlugin_ProducesMidiOutput
    return true;
   #else
    return false;
   #endif
}

bool OscilloscopeAudioProcessor::isMidiEffect() const
{
   #if JucePlugin_IsMidiEffect
    return true;
   #else
    return false;
   #endif
}

double OscilloscopeAudioProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

int OscilloscopeAudioProcessor::getNumPrograms()
{
    return 1;   // NB: some hosts don't cope very well if you tell them there are 0 programs,
                // so this should be at least 1, even if you're not really implementing programs.
}

int OscilloscopeAudioProcessor::getCurrentProgram()
{
    return 0;
}

void OscilloscopeAudioProcessor::setCurrentProgram (int)
{
}

const juce::String OscilloscopeAudioProcessor::getProgramName (int)
{
    return {};
}

void OscilloscopeAudioProcessor::changeProgramName (int, const juce::String&)
{
}

//==============================================================================
void OscilloscopeAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    juce::ignoreUnused (samplesPerBlock);

    // Buffer sizing and filter coefficients depend on sample rate, so they're
    // (re)computed here rather than in the constructor. This isn't the audio
    // thread, so allocating is fine.
    const auto maxCaptureSamples = (int) std::ceil (maxCaptureSecs * sampleRate);
    {
        const juce::SpinLock::ScopedLockType lock (bufferResizeLock);
        captureBuffers[0].assign ((size_t) maxCaptureSamples, 0.0f);
        captureBuffers[1].assign ((size_t) maxCaptureSamples, 0.0f);
        readyBufferIndex.store (-1);
        activeCaptureRunning.store (false);
    }

    startThresholdLinear  = juce::Decibels::decibelsToGain (startThresholdDb);
    stopThresholdLinear   = juce::Decibels::decibelsToGain (stopThresholdDb);
    envelopeAttackCoeff   = (float) std::exp (-1.0 / (envelopeAttackSecs      * sampleRate));
    envelopeReleaseCoeff  = (float) std::exp (-1.0 / (envelopeReleaseSecs     * sampleRate));
    envelopeSlowAttackCoeff = (float) std::exp (-1.0 / (envelopeSlowAttackSecs * sampleRate));
    silenceHoldSamples    = (int) std::round (silenceHoldSecs * sampleRate);

    envelopeLevel      = 0.0f;
    envelopeSlow       = 0.0f;
    isCapturing         = false;
    captureWriteIndex   = 0;
    silenceCounter      = 0;
    writeBufferIndex    = 0;
    currentCaptureLengthCap = 0;
    awaitingRelease     = false;
    currentSampleRate   = sampleRate;

    readyLength.store (0);
    captureGeneration.store (0);
}

void OscilloscopeAudioProcessor::releaseResources()
{
}

#ifndef JucePlugin_PreferredChannelConfigurations
bool OscilloscopeAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
  #if JucePlugin_IsMidiEffect
    juce::ignoreUnused (layouts);
    return true;
  #else
    // Mono or stereo, the same in and out (some hosts only load plugins that accept stereo).
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()
     && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    // This checks if the input layout matches the output layout
   #if ! JucePlugin_IsSynth
    if (layouts.getMainOutputChannelSet() != layouts.getMainInputChannelSet())
        return false;
   #endif

    return true;
  #endif
}
#endif

void OscilloscopeAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ignoreUnused (midiMessages);
    juce::ScopedNoDenormals noDenormals;
    auto totalNumInputChannels  = getTotalNumInputChannels();
    auto totalNumOutputChannels = getTotalNumOutputChannels();

    // Outputs without a matching input may hold garbage: silence them.
    for (auto i = totalNumInputChannels; i < totalNumOutputChannels; ++i)
        buffer.clear (i, 0, buffer.getNumSamples());

    // Pull tempo from the host so "bars" sync mode can convert to samples.
    // Standalone (no host) has no playhead, so this just keeps whatever
    // currentBpm/time signature already held (defaults: 120 BPM, 4/4).
    if (auto* playHead = getPlayHead())
    {
        if (const auto position = playHead->getPosition())
        {
            hostPlaying.store (position->getIsPlaying() ? 1 : 0, std::memory_order_relaxed);

            if (const auto bpm = position->getBpm())
                currentBpm.store (*bpm);

            if (const auto timeSig = position->getTimeSignature())
            {
                timeSigNumerator.store (timeSig->numerator);
                timeSigDenominator.store (timeSig->denominator);
            }
        }
    }

    // Recomputed every block so the GUI always has a fresh bars/Hz-derived
    // window length available, independent of whether a capture is running.
    configuredWindowSamples.store (computeConfiguredWindowSamples());

    // Feed the capture engine for the scope display. This never blocks or
    // allocates, and doesn't touch the audio itself — the plugin passes
    // audio through unmodified.
    if (totalNumInputChannels > 0)
    {
        const auto* channelData = buffer.getReadPointer (0);
        const auto numSamples = buffer.getNumSamples();

        for (int i = 0; i < numSamples; ++i)
            processCaptureSample (channelData[i]);

        // Publish the in-progress state once per block so the GUI can draw
        // the trace growing in real time instead of only seeing it once the
        // capture finishes.
        activeBufferIndex.store (writeBufferIndex);
        activeWriteProgress.store (captureWriteIndex);
        activeTargetSamples.store (currentCaptureLengthCap);
        activeCaptureRunning.store (isCapturing);
    }
}

//==============================================================================
void OscilloscopeAudioProcessor::processCaptureSample (float sample) noexcept
{
    // A mode/unit switch from the GUI lands here as a request rather than an
    // immediate mutation, so it can never tear a capture mid-write.
    if (captureResetRequested.exchange (false))
    {
        isCapturing = false;
        captureWriteIndex = 0;
        silenceCounter = 0;
        envelopeLevel = 0.0f;
        envelopeSlow = 0.0f;
        awaitingRelease = false;
    }

    const auto mode = (CaptureMode) captureModeAtomic.load (std::memory_order_relaxed);

    if (mode == CaptureMode::sync)
        processSyncSample (sample);
    else
        processAudioTriggeredSample (sample);
}

void OscilloscopeAudioProcessor::processAudioTriggeredSample (float sample) noexcept
{
    // One-pole envelope follower, rectified, with separate attack/release
    // speeds so it rises fast on a transient but doesn't chase every ripple
    // on the way back down.
    const auto rectified = std::abs (sample);
    const auto coeff = rectified > envelopeLevel ? envelopeAttackCoeff : envelopeReleaseCoeff;
    envelopeLevel = coeff * envelopeLevel + (1.0f - coeff) * rectified;

    // Slower-attack companion envelope, purely for onset detection below --
    // it can't keep up with a sudden new hit the way envelopeLevel does, but
    // tracks a decaying/sustained tail just as closely (same release rate).
    const auto slowCoeff = rectified > envelopeSlow ? envelopeSlowAttackCoeff : envelopeReleaseCoeff;
    envelopeSlow = slowCoeff * envelopeSlow + (1.0f - slowCoeff) * rectified;

    if (! isCapturing)
    {
        if (awaitingRelease)
        {
            // Cut off mid-sound by the length cap. Re-arm as soon as either
            // a genuinely new hit lands (fast envelope suddenly well above
            // the slow one -- true even if the old sound hasn't gone fully
            // quiet yet) or the sound actually decays to silence.
            const auto isNewOnset = envelopeLevel > envelopeSlow * onsetRatio;
            const auto hasReleased = envelopeLevel <= stopThresholdLinear;

            if (isNewOnset || hasReleased)
                awaitingRelease = false;
            else
                return;
        }

        if (envelopeLevel < startThresholdLinear)
            return;

        isCapturing = true;
        captureWriteIndex = 0;
        silenceCounter = 0;
        currentCaptureLengthCap = computeConfiguredWindowSamples();
    }

    recordSampleAndCheckSilence (sample);
}

void OscilloscopeAudioProcessor::recordSampleAndCheckSilence (float sample) noexcept
{
    auto& captureBuffer = captureBuffers[(size_t) writeBufferIndex];

    if (captureWriteIndex < (int) captureBuffer.size())
        captureBuffer[(size_t) captureWriteIndex++] = sample;

    if (envelopeLevel <= stopThresholdLinear)
        ++silenceCounter;
    else
        silenceCounter = 0;

    const auto bufferFull = captureWriteIndex >= (int) captureBuffer.size();

    // A sustained/looping sound that never dips below the silence threshold
    // would otherwise keep recording until the 10-second hard cap, blocking
    // the next hit from re-arming until it finally decays quiet. Cutting it
    // off at the configured window instead means it finishes right there,
    // freeing the very next hit to wipe it and start a fresh one immediately.
    const auto reachedLengthCap = currentCaptureLengthCap > 0 && captureWriteIndex >= currentCaptureLengthCap;

    if (bufferFull || reachedLengthCap || silenceCounter >= silenceHoldSamples)
    {
        // Still loud when we cut it off (as opposed to finishing because it
        // actually went quiet) -- see awaitingRelease in processAudioTriggeredSample.
        if ((bufferFull || reachedLengthCap) && envelopeLevel > stopThresholdLinear)
            awaitingRelease = true;

        finishCapture();
    }
}

void OscilloscopeAudioProcessor::processSyncSample (float sample) noexcept
{
    // Free-running: as soon as one cycle finishes, finishCapture() clears
    // isCapturing, and the very next sample immediately arms the next cycle
    // -- there's no waiting for a transient or for silence.
    if (! isCapturing)
    {
        isCapturing = true;
        captureWriteIndex = 0;
        currentCaptureLengthCap = computeConfiguredWindowSamples();
    }

    auto& captureBuffer = captureBuffers[(size_t) writeBufferIndex];

    if (captureWriteIndex < (int) captureBuffer.size())
        captureBuffer[(size_t) captureWriteIndex++] = sample;

    const auto reachedTarget = captureWriteIndex >= currentCaptureLengthCap;
    const auto bufferFull = captureWriteIndex >= (int) captureBuffer.size();

    if (reachedTarget || bufferFull)
        finishCapture();
}

int OscilloscopeAudioProcessor::computeConfiguredWindowSamples() const noexcept
{
    double windowSeconds;

    if ((SyncUnit) syncUnitAtomic.load (std::memory_order_relaxed) == SyncUnit::bars)
    {
        const auto bars = (double) syncBarsAtomic.load (std::memory_order_relaxed);
        const auto beatsPerBar = (double) timeSigNumerator.load() * 4.0 / (double) timeSigDenominator.load();
        const auto secondsPerBeat = 60.0 / juce::jmax (1.0, currentBpm.load());
        windowSeconds = bars * beatsPerBar * secondsPerBeat;
    }
    else
    {
        const auto hz = (double) juce::jmax (0.001f, syncHzAtomic.load (std::memory_order_relaxed));
        windowSeconds = 1.0 / hz;
    }

    const auto samples = (int) std::round (windowSeconds * currentSampleRate);
    return juce::jlimit (1, (int) captureBuffers[0].size(), samples);
}

void OscilloscopeAudioProcessor::finishCapture() noexcept
{
    // Publish this capture for the GUI thread. Order doesn't matter for
    // correctness here (all three are seq-cst), only that all three are
    // visible together by the time the GUI checks captureGeneration.
    readyLength.store (captureWriteIndex);
    readyBufferIndex.store (writeBufferIndex);
    captureGeneration.fetch_add (1);

    // Switch to the other buffer for the next capture -- the one we just
    // published is now "owned" by the GUI thread for reading.
    writeBufferIndex = 1 - writeBufferIndex;
    isCapturing = false;
    captureWriteIndex = 0;
    silenceCounter = 0;
}

//==============================================================================
bool OscilloscopeAudioProcessor::hasEditor() const
{
    return true;
}

juce::AudioProcessorEditor* OscilloscopeAudioProcessor::createEditor()
{
    return new OscilloscopeAudioProcessorEditor (*this);
}

//==============================================================================
void OscilloscopeAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::XmlElement xml ("OscilloscopeState");
    xml.setAttribute ("editorWidth", editorWidth);
    xml.setAttribute ("editorHeight", editorHeight);
    copyXmlToBinary (xml, destData);
}

void OscilloscopeAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (const auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        editorWidth = xml->getIntAttribute ("editorWidth", editorWidth);
        editorHeight = xml->getIntAttribute ("editorHeight", editorHeight);
    }
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new OscilloscopeAudioProcessor();
}
