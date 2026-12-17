/*  Oscilloscope editor: draws the latest capture at 60 Hz, with the time grid, header controls and freeze. */

#pragma once

#include <JuceHeader.h>
#include "../../Design/Code/MangrooveStyle.h"   // the look every Mangroove plugin shares
#include "PluginProcessor.h"
#include <vector>

//==============================================================================
/** The waveform view itself: a left-hand dB ruler, a time grid (bars/beats or
    milliseconds, depending on the chosen unit), and the trace.

    The x-axis maps sample index to pixel using a fixed samples-per-screen
    reference (see updateLiveWaveform): the whole width is always exactly one
    resolution window. That's what lets the trace grow left-to-right as a
    capture fills in, instead of the whole thing only appearing once it's
    complete: the already-drawn portion doesn't shift as more samples arrive.
*/
class ScopeDisplayComponent : public juce::Component
{
public:
    ScopeDisplayComponent()     { setOpaque (true); }

    // Called from the editor's polling timer, every tick, with whatever data
    // is currently the best picture to show (in-progress or finished).
    // referenceSamples is how many samples span the full width.
    void updateLiveWaveform (const std::vector<float>& newWaveform, int referenceSamples);

    // Tempo/unit info for the time grid, pushed every tick -- cheap, and
    // keeps the grid live even before any sound has been captured.
    void setTimeGrid (bool isBarsUnit, double bpm, int timeSigNumerator, int timeSigDenominator, double sampleRate);

    void paint (juce::Graphics&) override;

private:
    // Where this component's coordinates land on the screen's real pixels. The
    // whole UI sits under a scale transform and the display may be Retina, so a
    // local unit can be any number of pixels and rarely starts on a whole one.
    struct PixelGrid
    {
        float pixelsPerUnit = 1.0f;
        juce::Point<float> origin;   // this component's top-left, in pixels

        float snapX (float x) const noexcept;
        float snapY (float y) const noexcept;
        void fillHorizontalLine (juce::Graphics&, float y, float left, float right) const;
        void fillVerticalLine (juce::Graphics&, float x, float top, float bottom) const;
    };

    PixelGrid getPixelGrid (const juce::Graphics&) const;
    juce::Rectangle<float> getPlotArea() const;
    juce::Path buildWaveformPath (juce::Rectangle<float> plotArea) const;
    juce::Path buildWaveformEnvelope (juce::Rectangle<float> plotArea, const PixelGrid&, float traceWidth) const;
    void drawDbRuler (juce::Graphics& g, juce::Rectangle<float> plotArea) const;
    void drawBarBeatGrid (juce::Graphics& g, juce::Rectangle<float> plotArea) const;
    void drawMillisecondGrid (juce::Graphics& g, juce::Rectangle<float> plotArea) const;
    float pixelsPerSample (juce::Rectangle<float> plotArea) const;

    std::vector<float> waveform;
    int referenceSamples = 1;        // samples spanning the full width

    bool gridIsBarsUnit = true;
    double gridBpm = 120.0;
    int gridTimeSigNumerator = 4;
    int gridTimeSigDenominator = 4;
    double gridSampleRate = 44100.0;

    static constexpr float leftMarginPx = 46.0f;
    static constexpr float topBottomMarginPx = 14.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ScopeDisplayComponent)
};

//==============================================================================
/** The look shared with Mangroove MR-10: dark keys whose state shows as an LED
    strip along the top edge (lit = toggle state on), uppercase printed
    legends, and rounded graphite menus with a soft shadow. Buttons with the
    "chevron" property (-1 / +1) draw a left / right chevron instead of text.
*/
class ScopeLookAndFeel : public juce::LookAndFeel_V4
{
public:
    ScopeLookAndFeel();

    void drawButtonBackground (juce::Graphics& g, juce::Button& button, const juce::Colour& backgroundColour,
                                bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
    void drawCornerResizer (juce::Graphics&, int w, int h, bool mouseOver, bool dragging) override;
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;

    juce::Font getPopupMenuFont() override;
    void drawPopupMenuBackground (juce::Graphics&, int width, int height) override;
    void drawPopupMenuItem (juce::Graphics&, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                            bool isHighlighted, bool isTicked, bool hasSubMenu, const juce::String& text,
                            const juce::String& shortcutKeyText, const juce::Drawable* icon, const juce::Colour* textColour) override;
    void getIdealPopupMenuItemSize (const juce::String& text, bool isSeparator, int standardMenuItemHeight,
                                    int& idealWidth, int& idealHeight) override;
    int getPopupMenuBorderSize() override;
    void preparePopupMenuWindow (juce::Component&) override;
};

//==============================================================================
/** The resolution value readout ("1/8", "10.0 Hz", ...), on a small black
    screen. In Bars mode a chevron hints that it opens a menu.
    - A plain click (Bars mode) fires onClick, which the editor uses to pop
      up a menu of every preset so you can jump straight to one.
    - A drag (Hz mode) fires onDragStart/onDrag to adjust the value
      continuously and finely -- up increases, down decreases, scaled per
      pixel so slow movements give fine control.
*/
class ResolutionValueDisplay : public juce::Component
{
public:
    void setText (const juce::String& newText);
    void setShowsMenu (bool);

    void paint (juce::Graphics& g) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

    std::function<void()> onClick;
    std::function<void()> onDragStart;
    std::function<void (float cumulativeDeltaY)> onDrag;

private:
    juce::String text;
    bool showsMenu = true;
};

//==============================================================================
/** Holds the entire UI; the editor scales it as a whole (via a transform) so
    that the controls keep their proportions whatever shape the window is. See
    OscilloscopeAudioProcessorEditor::resized().
*/
class EditorContentComponent : public juce::Component
{
public:
    std::function<void (juce::Graphics&)> onPaint;
    void paint (juce::Graphics& g) override { if (onPaint) onPaint (g); }
};

//==============================================================================
/**
*/
class OscilloscopeAudioProcessorEditor  : public juce::AudioProcessorEditor,
                                         private juce::Timer
{
public:
    OscilloscopeAudioProcessorEditor (OscilloscopeAudioProcessor&);
    ~OscilloscopeAudioProcessorEditor() override;

    //==============================================================================
    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    //==============================================================================
    /** A strip along the window's right or bottom edge that drags that edge. */
    struct EdgeHandle : juce::ResizableEdgeComponent
    {
        using juce::ResizableEdgeComponent::ResizableEdgeComponent;
        void paint (juce::Graphics&) override;
    };

    void timerCallback() override;
    void followTransport();
    void setFrozen (bool);
    void resetDisplay();
    double getUiScale() const;
    void updateModeButtonStates();
    void updateSyncUnitControls();
    void updateFreezeButtonState();
    void refreshResolutionLabel();
    void nudgeHz (float multiplier);
    void showBarsMenu();
    void showZoomMenu();
    void updateZoomButtonText();
    int computeDisplayReferenceSamples() const;
    void styleButton (juce::TextButton& button, bool active);
    void paintContent (juce::Graphics& g);

    // This reference is provided as a quick way for your editor to
    // access the processor object that created it.
    OscilloscopeAudioProcessor& audioProcessor;

    // The UI is designed at this size, which is also the smallest room it gets
    // after scaling: any extra width or height goes to the waveform.
    static constexpr int nativeWidth = 960;
    static constexpr int nativeHeight = 620;
    int contentWidth = nativeWidth;   // the room the UI is laid out in, before the scale
    EditorContentComponent contentComponent;

    ScopeDisplayComponent scopeDisplay;

    // The most recently finished capture, and a scratch buffer for whatever
    // is currently being recorded (drawn live while it fills in).
    std::vector<float> capturedWaveform;
    std::vector<float> inProgressWaveform;
    int lastSeenCaptureGeneration = -1;

    ScopeLookAndFeel lookAndFeel;

    // Panel layout (header bar, scope card, controls card), computed in
    // resized() and used again in paintContent() to draw the static parts,
    // so layout and drawing stay in sync.
    static constexpr int headerHeight = 56;
    static constexpr float brandScale = 0.8f;   // the family mark, a little smaller in this slim header
    mangroove::style::StaticLayer staticLayer;
    static constexpr int controlsHeight = 74;
    static constexpr int cardMargin = 12;
    juce::Rectangle<int> scopeCardBounds, controlsCardBounds, statusBounds;

    // Printed legends above each control group, placed in resized().
    struct GroupLegend { juce::String text; juce::Rectangle<int> area; };
    std::vector<GroupLegend> groupLegends;
    std::vector<int> groupDividers;   // x positions of the hairlines between groups

    // Host tempo / metre / rate, shown on the header's status screen.
    juce::String statusText;
    void updateStatusText();

    // Resolution group: value readout + stepper.
    ResolutionValueDisplay resolutionValueDisplay;
    juce::TextButton prevResolutionButton { "<" };
    juce::TextButton nextResolutionButton { ">" };
    int barsStepIndex = 7;   // index into barsValues/barsLabels -- starts at "1" bar
    float dragStartHz = 10.0f;

    juce::TextButton barsUnitButton { "Bars" };
    juce::TextButton hzUnitButton   { "Hz" };

    // Timing-source group.
    juce::TextButton syncModeButton  { "Sync" };
    juce::TextButton audioModeButton { "Audio" };

    // Far right.
    juce::TextButton freezeButton { "Freeze" };
    juce::TextButton resetButton { "Reset" };
    bool isFrozen = false;
    bool frozenByTransport = false;
    bool heldAfterReset = false;
    int lastHostPlaying = -1;

    EdgeHandle rightEdge { this, getConstrainer(), juce::ResizableEdgeComponent::rightEdge },
               bottomEdge { this, getConstrainer(), juce::ResizableEdgeComponent::bottomEdge };

    // Zoom: the header's right-hand end, like the SIZE key on Mangroove.
    juce::TextButton zoomButton;
    static constexpr int zoomButtonWidth = 72;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OscilloscopeAudioProcessorEditor)
};
