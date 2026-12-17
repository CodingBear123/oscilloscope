
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <cmath>

namespace
{
    bool isInHost (const juce::AudioProcessor& p)
    {
        return p.wrapperType != juce::AudioProcessor::wrapperType_Standalone
            && p.wrapperType != juce::AudioProcessor::wrapperType_Undefined;
    }
}

//==============================================================================
// The look every Mangroove plugin shares (../../Design/Code/MangrooveStyle.h, ../../Design/Design System.md):
// a clay body and panels, a dark screen for the trace, stone keys that show their state with an LED strip,
// printed legends, mono values and leaf green for the trace and lit states.
namespace Palette
{
    using mangroove::style::colours::bg;             // window background
    using mangroove::style::colours::surface;        // panels
    using mangroove::style::colours::surfaceRaised;  // keys, menus
    using mangroove::style::colours::surfaceInset;   // screens, unlit LEDs
    using mangroove::style::colours::stroke;         // hairlines, panel edges, major grid
    using mangroove::style::colours::strokeStrong;   // key edges, dividers, centre line
    using mangroove::style::colours::text;
    using mangroove::style::colours::textDim;
    using mangroove::style::colours::textFaint;
    using mangroove::style::colours::accent;         // the one state colour: the trace, lit LEDs
}

namespace
{
    using mangroove::style::drawGlow;
    using mangroove::style::fonts::drawLegend;

    juce::Font legendFont (float height)    { return mangroove::style::fonts::legend (height); }
    juce::Font monoFont (float height)      { return mangroove::style::fonts::mono (height); }

    // A panel's printed title. The clay slab itself is part of the static layer.
    void drawCardTitle (juce::Graphics& g, juce::Rectangle<float> area, const juce::String& title)
    {
        drawLegend (g, title, { area.getX() + 14.0f, area.getY() + 9.0f, 260.0f, 17.0f },
                    juce::Justification::centredLeft, 10.5f, Palette::textDim);
    }

    // Screen: dark, flat, hairline edge.
    void drawWell (juce::Graphics& g, juce::Rectangle<float> area)    { mangroove::style::drawWell (g, area); }

    void drawChevron (juce::Graphics& g, juce::Point<float> c, float direction, juce::Colour colour)
    {
        juce::Path p;
        p.startNewSubPath (c.x - 2.0f * direction, c.y - 4.0f);
        p.lineTo (c.x + 2.0f * direction, c.y);
        p.lineTo (c.x - 2.0f * direction, c.y + 4.0f);
        g.setColour (colour);
        g.strokePath (p, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    constexpr float menuShadow = 7.0f, menuCorner = 8.0f;
}

//==============================================================================
void ScopeDisplayComponent::updateLiveWaveform (const std::vector<float>& newWaveform, int newReferenceSamples)
{
    waveform = newWaveform;
    referenceSamples = juce::jmax (1, newReferenceSamples);
    repaint();
}

void ScopeDisplayComponent::setTimeGrid (bool isBarsUnit, double bpm, int timeSigNumerator, int timeSigDenominator, double sampleRate)
{
    gridIsBarsUnit = isBarsUnit;
    gridBpm = bpm;
    gridTimeSigNumerator = timeSigNumerator;
    gridTimeSigDenominator = timeSigDenominator;
    gridSampleRate = sampleRate;
    repaint();
}

ScopeDisplayComponent::PixelGrid ScopeDisplayComponent::getPixelGrid (const juce::Graphics& g) const
{
    PixelGrid grid;
    grid.pixelsPerUnit = juce::jmax (0.01f, g.getInternalContext().getPhysicalPixelScaleFactor());

    // The window itself sits on whole points, so going through the top-level
    // component tells us how far off the pixel grid the UI's transform puts us.
    auto* top = getTopLevelComponent();
    const auto origin = top->getLocalPoint (this, juce::Point<float>());
    const auto unitsToPoints = top->getLocalPoint (this, juce::Point<float> (1.0f, 0.0f)).x - origin.x;
    grid.origin = origin * (grid.pixelsPerUnit / juce::jmax (0.01f, unitsToPoints));
    return grid;
}

float ScopeDisplayComponent::PixelGrid::snapX (float x) const noexcept
{
    return (std::round (origin.x + x * pixelsPerUnit) - origin.x) / pixelsPerUnit;
}

float ScopeDisplayComponent::PixelGrid::snapY (float y) const noexcept
{
    return (std::round (origin.y + y * pixelsPerUnit) - origin.y) / pixelsPerUnit;
}

// Grid lines cover whole pixels, so they never smear across two rows at half
// strength. One point wide, near enough, on any screen.
void ScopeDisplayComponent::PixelGrid::fillHorizontalLine (juce::Graphics& g, float y, float left, float right) const
{
    const auto thickness = juce::jmax (1.0f, std::round (pixelsPerUnit * 0.5f)) / pixelsPerUnit;
    g.fillRect (juce::Rectangle<float>::leftTopRightBottom (snapX (left), snapY (y), snapX (right), snapY (y) + thickness));
}

void ScopeDisplayComponent::PixelGrid::fillVerticalLine (juce::Graphics& g, float x, float top, float bottom) const
{
    const auto thickness = juce::jmax (1.0f, std::round (pixelsPerUnit * 0.5f)) / pixelsPerUnit;
    g.fillRect (juce::Rectangle<float>::leftTopRightBottom (snapX (x), snapY (top), snapX (x) + thickness, snapY (bottom)));
}

juce::Rectangle<float> ScopeDisplayComponent::getPlotArea() const
{
    // Equal margin left/right, so the rightmost grid tick/label has room to
    // be visible rather than running off the edge; a small top/bottom margin
    // too, so the 0dB gridlines and full-scale peaks aren't flush against
    // the component edge.
    return getLocalBounds().toFloat().withTrimmedLeft (leftMarginPx).withTrimmedRight (leftMarginPx)
                                      .withTrimmedTop (topBottomMarginPx).withTrimmedBottom (topBottomMarginPx);
}

float ScopeDisplayComponent::pixelsPerSample (juce::Rectangle<float> plotArea) const
{
    if (referenceSamples <= 0)
        return 0.0f;

    return plotArea.getWidth() / (float) referenceSamples;
}

juce::Path ScopeDisplayComponent::buildWaveformPath (juce::Rectangle<float> plotArea) const
{
    juce::Path path;
    const auto n = (int) waveform.size();

    if (n < 1 || plotArea.getWidth() <= 0.0f)
        return path;

    const auto midY = plotArea.getY() + plotArea.getHeight() * 0.5f;
    const auto halfHeight = plotArea.getHeight() * 0.5f;
    const auto ppSample = pixelsPerSample (plotArea);

    if (ppSample <= 0.0f)
        return path;

    const auto xForIndex = [&] (int index) { return plotArea.getX() + (float) index * ppSample; };

    // The window is fixed (0 .. referenceSamples), so we only ever need to
    // walk as far as the shorter of "what's been captured" and "what's
    // visible" -- no panning/zooming to account for.
    const auto lastIdx = juce::jlimit (0, n - 1, juce::jmin (n - 1, referenceSamples - 1));

    if (lastIdx <= 0)
    {
        if (n > 0)
            path.startNewSubPath (xForIndex (0), midY - waveform[0] * halfHeight);

        return path;
    }

    // Every sample, joined up. paint() only comes here at a few samples per
    // pixel at most, so this can't get long.
    path.preallocateSpace ((lastIdx + 1) * 3);
    path.startNewSubPath (xForIndex (0), midY - waveform[0] * halfHeight);

    for (int i = 1; i <= lastIdx; ++i)
        path.lineTo (xForIndex (i), midY - waveform[(size_t) i] * halfHeight);

    return path;
}

juce::Path ScopeDisplayComponent::buildWaveformEnvelope (juce::Rectangle<float> plotArea, const PixelGrid& grid, float traceWidth) const
{
    // Used once there's more than ~1 sample per pixel column. Picking a
    // single sample per column (fixed stride) aliases: which sample lands on
    // the stride boundary is arbitrary, so fast content between columns gets
    // silently dropped and reappears as thin, flickering spikes. Instead we
    // take the true min/max of every sample in each column -- nothing is
    // skipped -- and fill the region between them as a closed envelope path,
    // which is what every audio editor does for a zoomed-out waveform.
    // A column is one real screen pixel: anything coarser loses detail.
    juce::Path path;
    const auto n = (int) waveform.size();

    if (n < 1 || plotArea.getWidth() <= 0.0f)
        return path;

    const auto midY = plotArea.getY() + plotArea.getHeight() * 0.5f;
    const auto halfHeight = plotArea.getHeight() * 0.5f;
    const auto ppSample = pixelsPerSample (plotArea);

    if (ppSample <= 0.0f)
        return path;

    const auto lastIdx = juce::jlimit (0, n - 1, juce::jmin (n - 1, referenceSamples - 1));

    if (lastIdx < 0)
        return path;

    // Fixed for the whole window -- must NOT depend on how much has been
    // captured so far (n), or every column's sample range recomputes every
    // frame as the capture fills in: early on, a handful of samples get
    // stretched across the full width (looks "zoomed in"), then the effective
    // zoom keeps changing every frame as more arrives (looks like it's
    // zooming out), and columns that already have final data still shift
    // because their neighbours' boundaries moved -- that's the jitter.
    const auto numColumns = (int) std::ceil (plotArea.getWidth() * grid.pixelsPerUnit);
    const auto samplesPerPixel = (double) referenceSamples / (double) juce::jmax (1, numColumns);

    if (samplesPerPixel <= 0.0)
        return path;

    // Only draw as many columns as have real data so far -- the rest of the
    // window stays empty until the capture actually reaches it.
    const auto lastPixel = juce::jlimit (0, numColumns, (int) std::ceil ((double) (lastIdx + 1) / samplesPerPixel));

    std::vector<float> maxYs, minYs;
    maxYs.reserve ((size_t) lastPixel);
    minYs.reserve ((size_t) lastPixel);

    for (int px = 0; px < juce::jmax (1, lastPixel); ++px)
    {
        const auto colStart = juce::jlimit (0, lastIdx, (int) ((double) px * samplesPerPixel));
        const auto colEnd   = juce::jlimit (colStart, lastIdx, (int) ((double) (px + 1) * samplesPerPixel) - 1);

        // Starting from the last sample of the column before joins the columns
        // up: a steep edge would otherwise break into separate dashes.
        auto minV = waveform[(size_t) juce::jmax (0, colStart - 1)];
        auto maxV = minV;

        for (int i = colStart; i <= colEnd; ++i)
        {
            const auto v = waveform[(size_t) i];
            minV = juce::jmin (minV, v);
            maxV = juce::jmax (maxV, v);
        }

        // As thick as the line trace, so quiet stretches stay visible and
        // nothing changes weight where paint() switches between the two.
        maxYs.push_back (midY - maxV * halfHeight - traceWidth * 0.5f);
        minYs.push_back (midY - minV * halfHeight + traceWidth * 0.5f);
    }

    // Sloped edges through the middle of each column, not square steps: the
    // renderer can only anti-alias an edge that actually runs at an angle, and
    // a step's upright sides stay as hard as stairs.
    const auto columnWidth = 1.0f / grid.pixelsPerUnit;
    const auto x0 = grid.snapX (plotArea.getX());
    const auto xAt = [&] (size_t column) { return x0 + ((float) column + 0.5f) * columnWidth; };

    path.preallocateSpace ((int) maxYs.size() * 6 + 15);
    const auto xEnd = x0 + (float) maxYs.size() * columnWidth;

    path.startNewSubPath (x0, maxYs[0]);

    for (size_t px = 0; px < maxYs.size(); ++px)
        path.lineTo (xAt (px), maxYs[px]);

    path.lineTo (xEnd, maxYs.back());
    path.lineTo (xEnd, minYs.back());

    for (size_t i = minYs.size(); i-- > 0; )
        path.lineTo (xAt (i), minYs[i]);

    path.lineTo (x0, minYs[0]);
    path.closeSubPath();
    return path;
}

void ScopeDisplayComponent::drawDbRuler (juce::Graphics& g, juce::Rectangle<float> plotArea) const
{
    const auto midY = plotArea.getY() + plotArea.getHeight() * 0.5f;
    const auto halfHeight = plotArea.getHeight() * 0.5f;

    const auto grid = getPixelGrid (g);

    // Centre = -inf (silence); -24/-18/-12/-6 mirrored above and below it,
    // with the scale continuing on toward 0dB past the last labelled mark.
    static constexpr float dbMarks[] = { -24.0f, -18.0f, -12.0f, -6.0f };

    g.setFont (monoFont (10.0f));
    g.setColour (Palette::textFaint);
    g.drawText ("-inf", juce::Rectangle<float> (0.0f, midY - 6.0f, leftMarginPx - 4.0f, 12.0f), juce::Justification::centredRight);

    for (auto db : dbMarks)
    {
        const auto linear = juce::Decibels::decibelsToGain (db);
        const auto yOffset = linear * halfHeight;

        if (yOffset < 8.0f)
            continue;

        for (auto sign : { -1.0f, 1.0f })
        {
            const auto y = midY - sign * yOffset;

            if (y < plotArea.getY() - 4.0f || y > plotArea.getBottom() + 4.0f)
                continue;

            g.setColour (Palette::stroke);
            grid.fillHorizontalLine (g, y, plotArea.getX(), plotArea.getRight());

            g.setColour (Palette::textFaint);
            g.drawText (juce::String (db, 0), juce::Rectangle<float> (0.0f, y - 6.0f, leftMarginPx - 4.0f, 12.0f),
                         juce::Justification::centredRight);
        }
    }

    // Small "dB" unit label, just under the top 0dB edge.
    g.setColour (Palette::textDim);
    g.setFont (legendFont (8.5f));
    g.drawText ("dB", juce::Rectangle<float> (0.0f, plotArea.getY() + 8.0f, leftMarginPx - 4.0f, 12.0f), juce::Justification::centredRight);
    g.setFont (monoFont (10.0f));

    // Top and bottom edges of the display range -- full scale, 0dB.
    g.setColour (Palette::stroke);
    grid.fillHorizontalLine (g, plotArea.getY(), plotArea.getX(), plotArea.getRight());
    grid.fillHorizontalLine (g, plotArea.getBottom(), plotArea.getX(), plotArea.getRight());

    g.setColour (Palette::textFaint);
    g.drawText ("0", juce::Rectangle<float> (0.0f, plotArea.getY() - 6.0f, leftMarginPx - 4.0f, 12.0f), juce::Justification::centredRight);
    g.drawText ("0", juce::Rectangle<float> (0.0f, plotArea.getBottom() - 6.0f, leftMarginPx - 4.0f, 12.0f), juce::Justification::centredRight);

    // Centre baseline (-inf), spanning only the actual plot area (not the
    // dB-label margin, so it doesn't run through "-inf"). It's what shows past
    // the end of the capture, so it stays clearly visible.
    g.setColour (Palette::strokeStrong);
    grid.fillHorizontalLine (g, midY, plotArea.getX(), plotArea.getRight());
}

namespace
{
    // Formats a length in bars as "1/32", "1/4", "1", "2" etc. All our bar
    // values are powers of two (see barsValues in the editor), so 1/x always
    // lands on a clean integer.
    juce::String formatBarFraction (double bars)
    {
        if (bars <= 0.0001)
            return "0";

        if (bars >= 0.999)
            return std::abs (bars - std::round (bars)) < 0.01 ? juce::String ((int) std::round (bars))
                                                                : juce::String (bars, 2);

        return "1/" + juce::String ((int) std::round (1.0 / bars));
    }
}

void ScopeDisplayComponent::drawBarBeatGrid (juce::Graphics& g, juce::Rectangle<float> plotArea) const
{
    // The whole plot width is exactly one resolution window (see
    // referenceSamples). Divide that window into 4 major divisions, each
    // labelled with its bar fraction, with minor subdivisions between.
    const auto ppSample = pixelsPerSample (plotArea);

    if (ppSample <= 0.0f || gridSampleRate <= 0.0 || gridBpm <= 0.0)
        return;

    const auto secondsPerBeat = 60.0 / juce::jmax (1.0, gridBpm);
    const auto beatsPerBar = (double) juce::jmax (1, gridTimeSigNumerator) * 4.0 / (double) juce::jmax (1, gridTimeSigDenominator);
    const auto samplesPerBar = beatsPerBar * secondsPerBeat * gridSampleRate;

    if (samplesPerBar <= 0.0)
        return;

    const auto resolutionBars = (double) referenceSamples / samplesPerBar;
    const auto majorStepBars = resolutionBars / 4.0;
    const auto majorStepSamples = majorStepBars * samplesPerBar;

    if (majorStepSamples <= 0.0)
        return;

    constexpr int minorSubdivisions = 4;
    const auto minorStepSamples = majorStepSamples / (double) minorSubdivisions;

    g.setFont (monoFont (10.0f));
    const auto grid = getPixelGrid (g);

    for (int major = 0; major <= 4; ++major)
    {
        const auto majorSampleX = (double) major * majorStepSamples;

        if (major > 0)
        {
            for (int minor = 1; minor < minorSubdivisions; ++minor)
            {
                const auto minorSampleX = (double) (major - 1) * majorStepSamples + (double) minor * minorStepSamples;
                const auto minorX = plotArea.getX() + (float) (minorSampleX * (double) ppSample);

                if (minorX >= plotArea.getX() - 1.0f && minorX <= plotArea.getRight() + 1.0f)
                {
                    g.setColour (Palette::stroke.withAlpha (0.45f));
                    grid.fillVerticalLine (g, minorX, plotArea.getY(), plotArea.getBottom());
                }
            }
        }

        const auto majorX = plotArea.getX() + (float) (majorSampleX * (double) ppSample);

        if (majorX < plotArea.getX() - 1.0f || majorX > plotArea.getRight() + 1.0f)
            continue;

        g.setColour (Palette::stroke);
        grid.fillVerticalLine (g, majorX, plotArea.getY(), plotArea.getBottom());

        // Ticks 1-3 count up in the *unsimplified* subdivision unit (e.g.
        // 1/8, 2/8, 3/8 for a 1/2-bar window), matching how you'd read a
        // ruler; only "0" and the final tick (the resolution itself) show
        // their simplified/natural form (e.g. "1/2", not "4/8").
        juce::String label;

        if (major == 0)
            label = "0";
        else if (major == 4 || majorStepBars >= 1.0)
            label = formatBarFraction (major * majorStepBars);
        else
            label = juce::String (major) + "/" + juce::String ((int) std::round (1.0 / majorStepBars));

        g.setColour (Palette::textFaint);

        const auto isLastTick = major == 4;
        const auto labelBounds = isLastTick ? juce::Rectangle<int> ((int) majorX - 53, (int) plotArea.getY() + 2, 50, 12)
                                             : juce::Rectangle<int> ((int) majorX + 3, (int) plotArea.getY() + 2, 50, 12);

        g.drawText (label, labelBounds, isLastTick ? juce::Justification::centredRight : juce::Justification::left);
    }
}

void ScopeDisplayComponent::drawMillisecondGrid (juce::Graphics& g, juce::Rectangle<float> plotArea) const
{
    // Same "4 major divisions of the resolution window" layout as the bar
    // grid, just labelled in milliseconds instead of bar fractions.
    const auto ppSample = pixelsPerSample (plotArea);

    if (ppSample <= 0.0f || gridSampleRate <= 0.0 || referenceSamples <= 0)
        return;

    const auto samplesPerMs = gridSampleRate / 1000.0;

    if (samplesPerMs <= 0.0)
        return;

    const auto majorStepSamples = (double) referenceSamples / 4.0;

    if (majorStepSamples <= 0.0)
        return;

    constexpr int minorSubdivisions = 4;
    const auto minorStepSamples = majorStepSamples / (double) minorSubdivisions;

    g.setFont (monoFont (10.0f));
    const auto grid = getPixelGrid (g);

    for (int major = 0; major <= 4; ++major)
    {
        const auto majorSampleX = (double) major * majorStepSamples;

        if (major > 0)
        {
            for (int minor = 1; minor < minorSubdivisions; ++minor)
            {
                const auto minorSampleX = (double) (major - 1) * majorStepSamples + (double) minor * minorStepSamples;
                const auto minorX = plotArea.getX() + (float) (minorSampleX * (double) ppSample);

                if (minorX >= plotArea.getX() - 1.0f && minorX <= plotArea.getRight() + 1.0f)
                {
                    g.setColour (Palette::stroke.withAlpha (0.45f));
                    grid.fillVerticalLine (g, minorX, plotArea.getY(), plotArea.getBottom());
                }
            }
        }

        const auto majorX = plotArea.getX() + (float) (majorSampleX * (double) ppSample);

        if (majorX < plotArea.getX() - 1.0f || majorX > plotArea.getRight() + 1.0f)
            continue;

        g.setColour (Palette::stroke);
        grid.fillVerticalLine (g, majorX, plotArea.getY(), plotArea.getBottom());

        const auto ms = majorSampleX / samplesPerMs;
        const auto label = juce::String (ms, ms < 10.0 ? 1 : 0) + "ms";

        g.setColour (Palette::textFaint);

        const auto isLastTick = major == 4;
        const auto labelBounds = isLastTick ? juce::Rectangle<int> ((int) majorX - 63, (int) plotArea.getY() + 2, 60, 12)
                                             : juce::Rectangle<int> ((int) majorX + 3, (int) plotArea.getY() + 2, 60, 12);

        g.drawText (label, labelBounds, isLastTick ? juce::Justification::centredRight : juce::Justification::left);
    }
}

void ScopeDisplayComponent::paint (juce::Graphics& g)
{
    // The scope is a dark screen, like the displays on the Mangroove panel. It is opaque (the corners are
    // filled with the panel's colour), so redrawing the trace never repaints the clay behind it.
    const auto screen = getLocalBounds().toFloat();
    g.fillAll (Palette::surface);
    drawWell (g, screen);

    const auto plotArea = getPlotArea();

    if (gridIsBarsUnit)
        drawBarBeatGrid (g, plotArea);
    else
        drawMillisecondGrid (g, plotArea);

    // drawDbRuler also draws the centre baseline, which is all that shows
    // past the end of whatever's been captured -- that's the intended "no
    // signal here" state, so there's no separate placeholder text.
    drawDbRuler (g, plotArea);

    if (waveform.empty())
        return;

    juce::Graphics::ScopedSaveState clipState (g);
    g.reduceClipRegion (plotArea.getSmallestIntegerContainer());

    const auto pixels = getPixelGrid (g);

    // Fixed for the whole window (not "how much has been captured so far" --
    // see buildWaveformEnvelope), so the line/envelope choice doesn't flip
    // mid-capture and the effective zoom never rescales frame to frame.
    const auto plotPixels = plotArea.getWidth() * pixels.pixelsPerUnit;
    const auto samplesPerPixel = plotPixels > 0.0f ? (double) referenceSamples / (double) plotPixels : 0.0;

    // Set in real pixels, not in the UI's scaled units: a bigger window gets
    // more detail, not a fatter line. No glow under the trace, since anything
    // translucent around it reads as blur.
    const auto traceWidth = juce::jlimit (1.25f, 3.0f, pixels.pixelsPerUnit) / pixels.pixelsPerUnit;

    g.setColour (Palette::accent);

    if (samplesPerPixel <= 3.0)
    {
        // A few samples per pixel at most -- draw the true per-sample line.
        // Nothing is hidden at this zoom, and a stroke keeps an even weight on
        // steep edges, which matters most on a 1x screen.
        g.strokePath (buildWaveformPath (plotArea),
                      juce::PathStrokeType (traceWidth, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    else
    {
        // More samples than pixels -- fill the true min/max envelope per
        // column instead of picking one sample per column, which is what
        // was causing the aliasing "spike" artifacts when zoomed out.
        g.fillPath (buildWaveformEnvelope (plotArea, pixels, traceWidth));
    }
}

//==============================================================================
ScopeLookAndFeel::ScopeLookAndFeel()
{
    setColour (juce::ResizableWindow::backgroundColourId, Palette::bg);
    setColour (juce::PopupMenu::backgroundColourId, Palette::surface.withAlpha (0.995f));   // not opaque: rounded, shadowed menus
    setColour (juce::PopupMenu::textColourId, Palette::text);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, Palette::accent.withAlpha (0.16f));
    setColour (juce::PopupMenu::highlightedTextColourId, Palette::accent);
    setColour (juce::PopupMenu::headerTextColourId, Palette::textDim);
    setColour (juce::TextButton::textColourOffId, Palette::text);
}

/*  Key: a flat dark key with an LED strip along its top edge; the face stays
    dark, the LED (toggle state) carries the state. */
void ScopeLookAndFeel::drawCornerResizer (juce::Graphics& g, int w, int h, bool mouseOver, bool dragging)
{
    g.setColour (mouseOver || dragging ? Palette::accent : Palette::textDim);
    for (auto reach : { 5.0f, 9.0f, 13.0f })
        g.drawLine ((float) w - 2.0f, (float) h - reach, (float) w - reach, (float) h - 2.0f, 1.2f);
}

void ScopeLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& button, const juce::Colour&,
                                             bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown)
{
    // The steppers are momentary keys: no LED.
    mangroove::style::drawKeyFace (g, button.getLocalBounds().toFloat().reduced (1.5f), button.getToggleState() ? 1.0f : 0.0f,
                                   Palette::accent, shouldDrawButtonAsDown, shouldDrawButtonAsHighlighted, button.isEnabled(),
                                   ! button.getProperties().contains ("chevron"));
}

void ScopeLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& button, bool, bool)
{
    const auto b = button.getLocalBounds().toFloat().reduced (1.5f);
    const auto colour = button.getToggleState() ? Palette::text : Palette::text.withAlpha (0.8f);

    if (button.getProperties().contains ("chevron"))
    {
        drawChevron (g, b.getCentre(), (float) (int) button.getProperties()["chevron"], colour);
        return;
    }

    drawLegend (g, button.getButtonText(), b.withTrimmedTop (5.0f), juce::Justification::centred, 10.0f, colour);
}

juce::Font ScopeLookAndFeel::getTextButtonFont (juce::TextButton&, int)
{
    return legendFont (10.0f);
}

// Menus: a plain, roomy list on a rounded graphite panel with a soft shadow,
// a tick on the right for the current choice.
juce::Font ScopeLookAndFeel::getPopupMenuFont()
{
    return legendFont (14.0f).withExtraKerningFactor (0.0f);
}

void ScopeLookAndFeel::drawPopupMenuBackground (juce::Graphics& g, int width, int height)
{
    g.fillAll (juce::Colours::transparentBlack);
    const auto panel = juce::Rectangle<float> ((float) width, (float) height).reduced (menuShadow);

    // shadow: a few widening translucent rings (no blur at paint time)
    for (int i = 1; i <= 6; ++i)
    {
        const auto grow = (float) i;
        g.setColour (juce::Colours::black.withAlpha (0.10f - 0.014f * (float) i));
        g.fillRoundedRectangle (panel.expanded (grow).translated (0.0f, 2.0f), menuCorner + grow);
    }

    g.setColour (Palette::surfaceRaised);
    g.fillRoundedRectangle (panel, menuCorner);
    g.setColour (Palette::strokeStrong);
    g.drawRoundedRectangle (panel.reduced (0.5f), menuCorner, 1.0f);
}

int ScopeLookAndFeel::getPopupMenuBorderSize()   { return (int) menuShadow + 6; }

void ScopeLookAndFeel::preparePopupMenuWindow (juce::Component& window)
{
    window.setOpaque (false);   // the rounded corners and the shadow need a see-through window
}

void ScopeLookAndFeel::getIdealPopupMenuItemSize (const juce::String& text, bool isSeparator, int,
                                                  int& idealWidth, int& idealHeight)
{
    if (isSeparator)
    {
        idealWidth = 40;
        idealHeight = 9;
        return;
    }

    idealHeight = 28;
    idealWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (getPopupMenuFont(), text)) + (int) menuShadow + 22 + 40;
}

void ScopeLookAndFeel::drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area, bool isSeparator, bool isActive,
                                          bool isHighlighted, bool isTicked, bool, const juce::String& text,
                                          const juce::String&, const juce::Drawable*, const juce::Colour*)
{
    // items span the whole menu window, shadow margin included: keep inside the panel
    auto r = area.toFloat().withTrimmedLeft (menuShadow + 3.0f).withTrimmedRight (menuShadow + 3.0f);

    if (isSeparator)
    {
        g.setColour (Palette::stroke);
        g.fillRect (juce::Rectangle<float> (r.getX() + 8.0f, r.getCentreY() - 0.5f, r.getWidth() - 16.0f, 1.0f));
        return;
    }

    if (isHighlighted && isActive)
    {
        g.setColour (Palette::text.withAlpha (0.08f));
        g.fillRoundedRectangle (r.reduced (0.0f, 1.0f), 5.0f);
    }

    if (isTicked)
    {
        const auto m = juce::Point<float> (r.getRight() - 15.0f, r.getCentreY());
        juce::Path tick;
        tick.startNewSubPath (m.x - 4.5f, m.y);
        tick.lineTo (m.x - 1.5f, m.y + 3.0f);
        tick.lineTo (m.x + 4.5f, m.y - 3.5f);
        g.setColour (Palette::accent);
        g.strokePath (tick, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    auto colour = Palette::text.withAlpha (0.9f);
    if (! isActive)      colour = Palette::textFaint;
    else if (isTicked)   colour = Palette::accent;
    else if (isHighlighted) colour = Palette::text;

    g.setColour (colour);
    g.setFont (getPopupMenuFont());
    g.drawFittedText (text, r.withTrimmedLeft (14.0f).withTrimmedRight (28.0f).toNearestInt(), juce::Justification::centredLeft, 1);
}

//==============================================================================
void ResolutionValueDisplay::setText (const juce::String& newText)
{
    if (text == newText)
        return;

    text = newText;
    repaint();
}

void ResolutionValueDisplay::setShowsMenu (bool shouldShowMenu)
{
    setMouseCursor (shouldShowMenu ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::UpDownResizeCursor);

    if (showsMenu != shouldShowMenu)
    {
        showsMenu = shouldShowMenu;
        repaint();
    }
}

void ResolutionValueDisplay::paint (juce::Graphics& g)
{
    auto b = getLocalBounds().toFloat().reduced (0.0f, 1.5f);
    drawWell (g, b);

    if (showsMenu)
    {
        // a small down chevron at the right: click for the list of values
        const auto c = juce::Point<float> (b.getRight() - 11.0f, b.getCentreY());
        juce::Path p;
        p.startNewSubPath (c.x - 3.5f, c.y - 1.5f);
        p.lineTo (c.x, c.y + 2.0f);
        p.lineTo (c.x + 3.5f, c.y - 1.5f);
        g.setColour (Palette::textDim);
        g.strokePath (p, juce::PathStrokeType (1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        b.removeFromRight (16.0f);
    }

    g.setColour (Palette::accent);
    g.setFont (monoFont (14.0f));
    g.drawText (text, b.withTrimmedLeft (6.0f), juce::Justification::centred);
}

void ResolutionValueDisplay::mouseDown (const juce::MouseEvent&)
{
    if (onDragStart)
        onDragStart();
}

void ResolutionValueDisplay::mouseDrag (const juce::MouseEvent& event)
{
    if (onDrag)
        onDrag ((float) event.getDistanceFromDragStartY());
}

void ResolutionValueDisplay::mouseUp (const juce::MouseEvent& event)
{
    if (! event.mouseWasDraggedSinceMouseDown() && onClick)
        onClick();
}

//==============================================================================
namespace
{
    // 1/128 bar up to 32 bars -- the standard set of musical-time steps.
    constexpr float barsValues[] = { 1.0f / 128.0f, 1.0f / 64.0f, 1.0f / 32.0f, 1.0f / 16.0f,
                                      1.0f / 8.0f,   1.0f / 4.0f,  1.0f / 2.0f,  1.0f,
                                      2.0f, 4.0f, 8.0f, 16.0f, 32.0f };
    const char* const barsLabels[] = { "1/128", "1/64", "1/32", "1/16",
                                        "1/8", "1/4", "1/2", "1",
                                        "2", "4", "8", "16", "32" };
    constexpr int numBarsSteps = (int) (sizeof (barsValues) / sizeof (barsValues[0]));

    constexpr float minHz = 0.05f;
    constexpr float maxHz = 200.0f;
}

OscilloscopeAudioProcessorEditor::OscilloscopeAudioProcessorEditor (OscilloscopeAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p)
{
    setLookAndFeel (&lookAndFeel);

    addAndMakeVisible (contentComponent);
    contentComponent.onPaint = [this] (juce::Graphics& g) { paintContent (g); };

    contentComponent.addAndMakeVisible (scopeDisplay);

    freezeButton.onClick = [this]
    {
        frozenByTransport = false;
        setFrozen (! isFrozen);
    };
    contentComponent.addAndMakeVisible (freezeButton);

    resetButton.onClick = [this] { resetDisplay(); };
    contentComponent.addAndMakeVisible (resetButton);
    styleButton (resetButton, false);

    zoomButton.onClick = [this] { showZoomMenu(); };
    contentComponent.addAndMakeVisible (zoomButton);
    styleButton (zoomButton, false);

    barsUnitButton.onClick = [this]
    {
        audioProcessor.setSyncUnit (OscilloscopeAudioProcessor::SyncUnit::bars);
        updateSyncUnitControls();
    };

    hzUnitButton.onClick = [this]
    {
        audioProcessor.setSyncUnit (OscilloscopeAudioProcessor::SyncUnit::hertz);
        updateSyncUnitControls();
    };

    contentComponent.addAndMakeVisible (barsUnitButton);
    contentComponent.addAndMakeVisible (hzUnitButton);

    audioModeButton.onClick = [this]
    {
        audioProcessor.setCaptureMode (OscilloscopeAudioProcessor::CaptureMode::audioTriggered);
        updateModeButtonStates();
    };

    syncModeButton.onClick = [this]
    {
        audioProcessor.setCaptureMode (OscilloscopeAudioProcessor::CaptureMode::sync);
        updateModeButtonStates();
    };

    contentComponent.addAndMakeVisible (syncModeButton);
    contentComponent.addAndMakeVisible (audioModeButton);

    contentComponent.addAndMakeVisible (resolutionValueDisplay);
    resolutionValueDisplay.onDragStart = [this]
    {
        dragStartHz = audioProcessor.getSyncHz();
    };
    resolutionValueDisplay.onDrag = [this] (float cumulativeDeltaY)
    {
        if (audioProcessor.getSyncUnit() != OscilloscopeAudioProcessor::SyncUnit::hertz)
            return;

        // Dragging up (negative deltaY) raises the value; per-pixel scaling
        // keeps slow, small movements fine and precise.
        const auto newHz = juce::jlimit (minHz, maxHz, dragStartHz * std::exp (-cumulativeDeltaY * 0.006f));
        audioProcessor.setSyncHz (newHz);
        refreshResolutionLabel();
    };
    resolutionValueDisplay.onClick = [this]
    {
        if (audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars)
            showBarsMenu();
    };

    prevResolutionButton.onClick = [this]
    {
        if (audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars)
        {
            barsStepIndex = juce::jmax (0, barsStepIndex - 1);
            audioProcessor.setSyncBars (barsValues[(size_t) barsStepIndex]);
        }
        else
        {
            nudgeHz (1.0f / 1.25f);
        }

        refreshResolutionLabel();
    };

    nextResolutionButton.onClick = [this]
    {
        if (audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars)
        {
            barsStepIndex = juce::jmin (numBarsSteps - 1, barsStepIndex + 1);
            audioProcessor.setSyncBars (barsValues[(size_t) barsStepIndex]);
        }
        else
        {
            nudgeHz (1.25f);
        }

        refreshResolutionLabel();
    };

    prevResolutionButton.getProperties().set ("chevron", -1);
    nextResolutionButton.getProperties().set ("chevron", 1);
    contentComponent.addAndMakeVisible (prevResolutionButton);
    contentComponent.addAndMakeVisible (nextResolutionButton);
    styleButton (prevResolutionButton, false);
    styleButton (nextResolutionButton, false);

    updateModeButtonStates();
    updateFreezeButtonState();
    updateSyncUnitControls(); // also refreshes the resolution label and Bars/Hz text colour

    // A focused button would take Space for itself.
    for (auto* child : contentComponent.getChildren())
        child->setWantsKeyboardFocus (false);

    // In a host Space belongs to the host, so the editor stays out of the way
    // and follows the transport instead.
    setWantsKeyboardFocus (! isInHost (p));

    // Read first: setting the limits resizes the editor, and resized() stores the size.
    const auto savedWidth = p.editorWidth > 0 ? p.editorWidth : nativeWidth;
    const auto savedHeight = p.editorHeight > 0 ? p.editorHeight : nativeHeight;

    // Drag the corner or the right or bottom edge to any shape, or use the
    // Size key for preset scales (see showZoomMenu()).
    setResizable (true, true);
    setResizeLimits (nativeWidth / 2, nativeHeight / 2, 4000, 2500);

    for (auto* edge : { &rightEdge, &bottomEdge })
    {
        edge->setAlwaysOnTop (true);
        edge->setRepaintsOnMouseActivity (true);
        addAndMakeVisible (edge);
    }

    setSize (savedWidth, savedHeight);
    startTimerHz (60);
}

OscilloscopeAudioProcessorEditor::~OscilloscopeAudioProcessorEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

//==============================================================================
void OscilloscopeAudioProcessorEditor::timerCallback()
{
    updateStatusText();
    followTransport();

    // The Standalone has no other way of getting the keyboard: nothing else in the window wants it.
    if (getWantsKeyboardFocus() && ! hasKeyboardFocus (true) && isShowing()
        && juce::Process::isForegroundProcess() && juce::ModalComponentManager::getInstance()->getNumModalComponents() == 0)
        grabKeyboardFocus();

    if (isFrozen)
        return;

    // Until the audio thread has acted on a reset, what it has is what was just cleared away.
    if (audioProcessor.isCaptureResetPending())
    {
        lastSeenCaptureGeneration = audioProcessor.getCaptureGeneration();
        return;
    }

    const auto isSync = audioProcessor.getCaptureMode() == OscilloscopeAudioProcessor::CaptureMode::sync;
    const auto isBarsUnit = audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars;

    scopeDisplay.setTimeGrid (isBarsUnit, audioProcessor.getCurrentBpm(),
                               audioProcessor.getTimeSignatureNumerator(), audioProcessor.getTimeSignatureDenominator(),
                               audioProcessor.getSampleRate());

    // The bars/Hz-configured window length: in Sync mode this is also the
    // actual cycle length, locked in at the start of each cycle so a
    // mid-cycle settings change doesn't jump the x-axis; AudioTriggered mode
    // has no "cycle start" to lock at, so it uses the live value.
    const auto referenceSamples = isSync
                                       ? juce::jmax (1, audioProcessor.getActiveSyncTargetSamples())
                                       : juce::jmax (1, audioProcessor.getConfiguredWindowSamples());

    // A capture that just finished is always the authoritative picture.
    const auto generation = audioProcessor.getCaptureGeneration();

    if (generation != lastSeenCaptureGeneration)
    {
        lastSeenCaptureGeneration = generation;
        audioProcessor.copyLatestCapture (capturedWaveform);
        scopeDisplay.updateLiveWaveform (capturedWaveform, referenceSamples);
        return;
    }

    // Otherwise, if a capture is currently being recorded, draw it growing
    // in real time instead of waiting for it to finish.
    const auto inProgressLen = audioProcessor.copyInProgressCapture (inProgressWaveform);

    if (inProgressLen <= 0)
        return;

    scopeDisplay.updateLiveWaveform (inProgressWaveform, referenceSamples);
}

void OscilloscopeAudioProcessorEditor::followTransport()
{
    // Let go by hand, and it's no longer the transport's to let go. A freeze
    // of your own survives stop and start.
    if (! isFrozen)
        frozenByTransport = false;

    const auto playing = audioProcessor.getHostPlaying();

    if (playing < 0 || playing == lastHostPlaying)
        return;

    const auto first = lastHostPlaying < 0;
    lastHostPlaying = playing;

    // Only the moments it changes count: opening the editor on a stopped
    // transport stays live, and you can unfreeze while stopped.
    if (first)
        return;

    if (playing == 0 && ! isFrozen)
    {
        setFrozen (true);
        frozenByTransport = true;
    }
    else if (playing == 1 && frozenByTransport)
    {
        setFrozen (false);
        frozenByTransport = false;
    }
}

void OscilloscopeAudioProcessorEditor::setFrozen (bool shouldFreeze)
{
    isFrozen = shouldFreeze;
    updateFreezeButtonState();

    // The capture ran on behind the empty screen, so it starts over for the
    // trace to begin at x 0 rather than wherever that had got to.
    if (! isFrozen && heldAfterReset)
    {
        heldAfterReset = false;
        audioProcessor.requestCaptureReset();
    }
}

void OscilloscopeAudioProcessorEditor::resetDisplay()
{
    // Back at x 0, and it stays there until play. With the transport already
    // running, that's now.
    const auto hold = audioProcessor.getHostPlaying() != 1;
    heldAfterReset = false;
    setFrozen (hold);
    frozenByTransport = hold;
    heldAfterReset = hold;

    audioProcessor.requestCaptureReset();
    lastSeenCaptureGeneration = audioProcessor.getCaptureGeneration();
    capturedWaveform.clear();
    inProgressWaveform.clear();
    scopeDisplay.updateLiveWaveform (capturedWaveform, computeDisplayReferenceSamples());
}

bool OscilloscopeAudioProcessorEditor::keyPressed (const juce::KeyPress& key)
{
    if (key != juce::KeyPress (juce::KeyPress::spaceKey) || isInHost (audioProcessor))
        return false;

    frozenByTransport = false;
    setFrozen (! isFrozen);
    return true;
}

void OscilloscopeAudioProcessorEditor::EdgeHandle::paint (juce::Graphics& g)
{
    if (isMouseOverOrDragging())
        g.fillAll (Palette::accent.withAlpha (0.5f));
}

void OscilloscopeAudioProcessorEditor::nudgeHz (float multiplier)
{
    const auto newHz = juce::jlimit (minHz, maxHz, audioProcessor.getSyncHz() * multiplier);
    audioProcessor.setSyncHz (newHz);
}

void OscilloscopeAudioProcessorEditor::showBarsMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel (&lookAndFeel);   // menus open as their own windows: they don't inherit it

    for (int i = 0; i < numBarsSteps; ++i)
        menu.addItem (i + 1, barsLabels[i], true, i == barsStepIndex);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (resolutionValueDisplay),
        [this] (int result)
        {
            if (result <= 0)
                return;

            barsStepIndex = result - 1;
            audioProcessor.setSyncBars (barsValues[(size_t) barsStepIndex]);
            refreshResolutionLabel();
        });
}

void OscilloscopeAudioProcessorEditor::styleButton (juce::TextButton& button, bool active)
{
    // Keys stay dark; the selected state lights the key's LED strip (drawn by
    // ScopeLookAndFeel from the toggle state).
    button.setToggleState (active, juce::dontSendNotification);
    button.setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void OscilloscopeAudioProcessorEditor::updateModeButtonStates()
{
    const auto mode = audioProcessor.getCaptureMode();

    styleButton (syncModeButton, mode == OscilloscopeAudioProcessor::CaptureMode::sync);
    styleButton (audioModeButton, mode == OscilloscopeAudioProcessor::CaptureMode::audioTriggered);
}

void OscilloscopeAudioProcessorEditor::updateFreezeButtonState()
{
    styleButton (freezeButton, isFrozen);
}

void OscilloscopeAudioProcessorEditor::updateSyncUnitControls()
{
    const auto isBars = audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars;

    styleButton (barsUnitButton, isBars);
    styleButton (hzUnitButton, ! isBars);
    resolutionValueDisplay.setShowsMenu (isBars);

    refreshResolutionLabel();
}

void OscilloscopeAudioProcessorEditor::refreshResolutionLabel()
{
    const auto isBars = audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars;

    if (isBars)
        resolutionValueDisplay.setText (barsLabels[barsStepIndex]);
    else
        resolutionValueDisplay.setText (juce::String (audioProcessor.getSyncHz(), 1) + " Hz");

    // In Audio mode, once a capture finishes the display goes static --
    // nothing re-renders it until the next hit. Without this, changing the
    // resolution while looking at an old capture would silently do nothing
    // visible until new audio arrives. Sync mode already redraws every
    // cycle at its own locked-in scale, so it doesn't need this.
    if (audioProcessor.getCaptureMode() != OscilloscopeAudioProcessor::CaptureMode::sync && ! capturedWaveform.empty())
        scopeDisplay.updateLiveWaveform (capturedWaveform, computeDisplayReferenceSamples());
}

int OscilloscopeAudioProcessorEditor::computeDisplayReferenceSamples() const
{
    // audioProcessor.getConfiguredWindowSamples() is computed on the audio
    // thread once per block, from whatever bars/Hz value was current *when
    // that block ran* -- so right after a GUI change it's still one block
    // stale (the fix above landed too late to be visible on the very next
    // click, only the one after). Recomputing the same formula here, from
    // values we just set, is immediate and avoids that lag entirely.
    const auto isBars = audioProcessor.getSyncUnit() == OscilloscopeAudioProcessor::SyncUnit::bars;
    double windowSeconds;

    if (isBars)
    {
        const auto bars = (double) barsValues[(size_t) barsStepIndex];
        const auto beatsPerBar = (double) audioProcessor.getTimeSignatureNumerator() * 4.0
                                      / (double) audioProcessor.getTimeSignatureDenominator();
        const auto secondsPerBeat = 60.0 / juce::jmax (1.0, audioProcessor.getCurrentBpm());
        windowSeconds = bars * beatsPerBar * secondsPerBeat;
    }
    else
    {
        const auto hz = (double) juce::jmax (0.001f, audioProcessor.getSyncHz());
        windowSeconds = 1.0 / hz;
    }

    return juce::jmax (1, (int) std::round (windowSeconds * audioProcessor.getSampleRate()));
}

void OscilloscopeAudioProcessorEditor::paint (juce::Graphics& g)
{
    // The real drawing happens in paintContent(), on contentComponent, so
    // it's scaled along with everything else. This is just a safety fill
    // for any rounding gap at the very edge during a live resize drag.
    g.fillAll (Palette::bg);
}

void OscilloscopeAudioProcessorEditor::updateStatusText()
{
    const auto rate = audioProcessor.getSampleRate();
    const auto newText = juce::String (audioProcessor.getCurrentBpm(), 1) + " BPM  "
                       + juce::String (audioProcessor.getTimeSignatureNumerator()) + "/"
                       + juce::String (audioProcessor.getTimeSignatureDenominator()) + "  "
                       + (rate > 0.0 ? juce::String (rate / 1000.0, 1) + " kHz" : juce::String ("--"));

    if (newText != statusText)
    {
        statusText = newText;
        contentComponent.repaint (statusBounds);
    }
}

void OscilloscopeAudioProcessorEditor::paintContent (juce::Graphics& g)
{
    // The static layer (clay body, the family mark, panels, the controls' legends), rendered once per layout and scale.
    const auto window = contentComponent.getLocalBounds();
    staticLayer.draw (g, window, 1, [this, window] (juce::Graphics& layer)
    {
        const auto all = window.toFloat();
        mangroove::style::drawBody (layer, all);
        mangroove::style::drawSketchLine (layer, { 14.0f, (float) headerHeight - 1.0f },
                                          { all.getRight() - 14.0f, (float) headerHeight - 1.0f }, Palette::strokeStrong);
        {
            const juce::Graphics::ScopedSaveState save (layer);
            layer.addTransform (juce::AffineTransform::scale (brandScale));
            mangroove::style::drawBrand (layer, { 0.0f, 3.0f }, "Oscilloscope", {},
                                         mangroove::style::fonts::display (19.0f), legendFont (8.5f));
        }

        mangroove::style::drawSlab (layer, scopeCardBounds.toFloat(), all);
        mangroove::style::drawSlab (layer, controlsCardBounds.toFloat(), all);
        drawCardTitle (layer, scopeCardBounds.toFloat(), "Waveform");

        for (const auto& legend : groupLegends)
            drawLegend (layer, legend.text, legend.area.toFloat(), juce::Justification::centredLeft, 9.5f, Palette::textDim);

        for (auto x : groupDividers)
            mangroove::style::drawSketchLine (layer, { (float) x, (float) controlsCardBounds.getY() + 12.0f },
                                              { (float) x, (float) controlsCardBounds.getBottom() - 12.0f }, Palette::strokeStrong);
    });

    const auto status = statusBounds.toFloat();
    drawWell (g, status);
    drawLegend (g, "Host", status.reduced (12.0f, 0.0f), juce::Justification::centredLeft, 8.5f, Palette::textDim);
    g.setColour (Palette::text);
    g.setFont (monoFont (12.0f));
    g.drawText (statusText, status.reduced (12.0f, 0.0f), juce::Justification::centredRight, false);

}

void OscilloscopeAudioProcessorEditor::showZoomMenu()
{
    static constexpr int percentages[] = { 50, 75, 100, 125, 150, 200 };
    const auto currentScale = getUiScale();
    const auto currentPercent = (int) std::round (100.0 * currentScale);

    juce::PopupMenu menu;
    menu.setLookAndFeel (&lookAndFeel);

    for (auto pct : percentages)
        menu.addItem (pct, juce::String (pct) + "%", true, pct == currentPercent);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (zoomButton),
        [this, currentScale] (int result)
        {
            if (result <= 0)
                return;

            // Keeps the window's shape, so a stretched scope stays stretched.
            const auto factor = result / 100.0 / currentScale;
            setSize ((int) std::round (getWidth() * factor), (int) std::round (getHeight() * factor));
        });
}

void OscilloscopeAudioProcessorEditor::updateZoomButtonText()
{
    const auto currentPercent = (int) std::round (100.0 * getUiScale());
    zoomButton.setButtonText ("Size " + juce::String (currentPercent) + "%");
}

double OscilloscopeAudioProcessorEditor::getUiScale() const
{
    return juce::jmin (getWidth() / (double) nativeWidth, getHeight() / (double) nativeHeight);
}

void OscilloscopeAudioProcessorEditor::resized()
{
    audioProcessor.editorWidth = getWidth();
    audioProcessor.editorHeight = getHeight();

    // The scale is whatever fits the native layout, so the controls keep their
    // proportions and never get cut off. Whatever room that leaves over, in
    // either direction, goes to the waveform.
    const auto scale = getUiScale();
    contentWidth = (int) std::ceil (getWidth() / scale);
    const auto contentHeight = (int) std::ceil (getHeight() / scale);
    contentComponent.setTransform (juce::AffineTransform::scale ((float) scale));
    contentComponent.setBounds (0, 0, contentWidth, contentHeight);

    constexpr int edgeThickness = 5, cornerSize = 18;
    rightEdge.setBounds (getWidth() - edgeThickness, 0, edgeThickness, getHeight() - cornerSize);
    bottomEdge.setBounds (0, getHeight() - edgeThickness, getWidth() - cornerSize, edgeThickness);

    // Header: SIZE key at the right-hand end, the host status screen next to it.
    zoomButton.setBounds (contentWidth - cardMargin - zoomButtonWidth, 11, zoomButtonWidth, 34);
    statusBounds = juce::Rectangle<int> (zoomButton.getX() - 12 - 236, 10, 236, 36);

    // Cards: the scope fills the room between the header and the controls.
    controlsCardBounds = juce::Rectangle<int> (cardMargin, contentHeight - cardMargin - controlsHeight,
                                               contentWidth - cardMargin * 2, controlsHeight);
    scopeCardBounds = juce::Rectangle<int> (cardMargin, headerHeight + cardMargin, contentWidth - cardMargin * 2,
                                            controlsCardBounds.getY() - cardMargin - (headerHeight + cardMargin));
    scopeDisplay.setBounds (scopeCardBounds.withTrimmedTop (32).reduced (12, 0).withTrimmedBottom (12));

    // Controls: groups laid out left to right, each with its legend above
    // the keys and a hairline between groups.
    groupLegends.clear();
    groupDividers.clear();

    const auto legendY = controlsCardBounds.getY() + 10;
    const auto keyY = controlsCardBounds.getY() + 28;
    const auto keyHeight = controlsCardBounds.getBottom() - 12 - keyY;
    auto x = controlsCardBounds.getX() + 14;
    auto groupStart = x;

    const auto place = [&] (juce::Component& c, int w, int gapAfter)
    {
        c.setBounds (x, keyY, w, keyHeight);
        x += w + gapAfter;
    };

    const auto endGroup = [&] (const juce::String& legend)
    {
        groupLegends.push_back ({ legend, { groupStart, legendY, juce::jmax (80, x - groupStart), 12 } });
        groupDividers.push_back (x + 14);
        x += 28;
        groupStart = x;
    };

    // Resolution: value readout and the stepper pair.
    place (resolutionValueDisplay, 92, 6);
    place (prevResolutionButton, 30, 4);
    place (nextResolutionButton, 30, 0);
    endGroup ("Resolution");

    place (barsUnitButton, 60, 6);
    place (hzUnitButton, 60, 0);
    endGroup ("Unit");

    // Timing source.
    place (syncModeButton, 64, 6);
    place (audioModeButton, 64, 0);
    endGroup ("Capture");

    place (freezeButton, 76, 6);
    place (resetButton, 76, 0);
    groupLegends.push_back ({ "Display", { groupStart, legendY, 80, 12 } });

    updateZoomButtonText();
}
