#pragma once

#include "Copy.hpp"
#include "PrintLook.hpp"
#include "StabilityPolicy.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace d2::ui {

inline juce::String u8(std::string_view sv) {
    return juce::String::fromUTF8(sv.data(), static_cast<int>(sv.size()));
}

// Middle-elide a filename while preserving extension (START_HERE.md 2.3).
inline juce::String elideFileNameMiddle(const juce::String& name, int maxChars = 34) {
    if (name.length() <= maxChars) return name;
    const int dot = name.lastIndexOfChar('.');
    const juce::String ext = (dot > 0 && name.length() - dot <= 8) ? name.substring(dot) : "";
    const juce::String stem = name.dropLastCharacters(ext.length());
    const int avail = std::max(8, maxChars - ext.length() - 3);
    const int head = (avail * 2) / 3;
    const int tail = avail - head;
    return stem.substring(0, head) + "..." + stem.substring(stem.length() - tail) + ext;
}

// Draw flat geometric speaker icon (distinct from Play triangle!).
inline void drawSpeakerIcon(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c) {
    g.setColour(c);
    const float cx = r.getCentreX();
    const float cy = r.getCentreY();
    g.fillRect(cx - 7.0f, cy - 3.0f, 4.0f, 6.0f);
    juce::Path cone;
    cone.addTriangle(cx - 3.0f, cy - 3.0f, cx + 1.0f, cy - 7.0f, cx + 1.0f, cy + 7.0f);
    cone.addTriangle(cx - 3.0f, cy - 3.0f, cx + 1.0f, cy + 7.0f, cx - 3.0f, cy + 3.0f);
    g.fillPath(cone);
    g.drawLine(cx + 4.0f, cy - 4.0f, cx + 4.0f, cy + 4.0f, 2.0f);
    g.drawLine(cx + 7.0f, cy - 6.0f, cx + 7.0f, cy + 6.0f, 2.0f);
}

// Full-surface keyboard-focusable drop zone for empty SOURCE / TARGET states (START_HERE.md 2.2).
class DropSurface final : public juce::Component {
public:
    std::function<void()> onClick;

    DropSurface() {
        setWantsKeyboardFocus(true);
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void setContent(const juce::String& title, const juce::String& roleSub,
                    const juce::String& formatHint, bool isTarget) {
        title_ = title;
        roleSub_ = roleSub;
        formatHint_ = formatHint;
        isTarget_ = isTarget;
        setTitle(title);
        repaint();
    }

    void setDragHover(bool over) {
        if (dragOver_ == over) return;
        dragOver_ = over;
        repaint();
    }

    void setBusyText(const juce::String& fileName, const juce::String& stage) {
        busyFile_ = fileName;
        busyStage_ = stage;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto bounds = getLocalBounds().reduced(2, 2);
        auto card = bounds.withTrimmedRight(4).withTrimmedBottom(4);
        patterns::drawPanelBox(g, card,
                               dragOver_ ? col::orange()
                                         : (hover_ ? col::surfaceRaised() : col::paperLight()),
                               true);

        // Dashed inner print border
        g.setColour(isTarget_ ? col::cobalt() : col::tomato());
        const int m = 12;
        auto inner = card.reduced(m);
        for (int x = inner.getX(); x < inner.getRight(); x += 12) {
            g.fillRect(x, inner.getY(), std::min(7, inner.getRight() - x), 2);
            g.fillRect(x, inner.getBottom() - 2, std::min(7, inner.getRight() - x), 2);
        }
        for (int y = inner.getY(); y < inner.getBottom(); y += 12) {
            g.fillRect(inner.getX(), y, 2, std::min(7, inner.getBottom() - y));
            g.fillRect(inner.getRight() - 2, y, 2, std::min(7, inner.getBottom() - y));
        }

        // Geometric icon (straight lines + squares only)
        const int cx = card.getCentreX();
        const int cy = card.getCentreY() - 34;
        g.setColour(isTarget_ ? col::cobalt() : col::tomato());
        g.drawRect(cx - 22, cy - 16, 44, 34, 3);
        g.fillRect(cx - 2, cy - 8, 4, 18);
        g.fillRect(cx - 10, cy + 4, 20, 4);
        g.fillRect(cx - 14, cy + 20, 28, 4);

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        auto makeFont = [&](float sz) { return lf ? lf->font(sz) : juce::Font(juce::FontOptions(sz)); };

        if (busyStage_.isNotEmpty()) {
            g.setColour(col::cobalt());
            g.setFont(makeFont(22.0f));
            g.drawText(busyStage_, card.getX() + 20, cy + 36, card.getWidth() - 40, 30,
                       juce::Justification::centred, false);
            if (busyFile_.isNotEmpty()) {
                g.setColour(col::ink());
                g.setFont(makeFont(16.0f));
                g.drawText(elideFileNameMiddle(busyFile_, 42), card.getX() + 20, cy + 70,
                           card.getWidth() - 40, 24, juce::Justification::centred, false);
            }
        } else {
            g.setColour(col::ink());
            g.setFont(makeFont(22.0f));
            g.drawText(title_, card.getX() + 20, cy + 36, card.getWidth() - 40, 30,
                       juce::Justification::centred, false);

            g.setColour(col::inkSoft());
            g.setFont(makeFont(16.0f));
            g.drawText(roleSub_, card.getX() + 20, cy + 70, card.getWidth() - 40, 24,
                       juce::Justification::centred, false);

            g.setFont(makeFont(14.0f));
            g.drawText(formatHint_, card.getX() + 20, cy + 96, card.getWidth() - 40, 22,
                       juce::Justification::centred, false);
        }

        if (hasKeyboardFocus(true)) {
            patterns::drawFocusRing(g, card);
        }
    }

    void mouseEnter(const juce::MouseEvent&) override { hover_ = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hover_ = false; repaint(); }
    void mouseUp(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() || !isEnabled()) return;
        if (onClick && getLocalBounds().contains(e.getPosition())) onClick();
    }
    bool keyPressed(const juce::KeyPress& k) override {
        if (k == juce::KeyPress::returnKey || k == juce::KeyPress::spaceKey) {
            if (onClick) onClick();
            return true;
        }
        return false;
    }

private:
    juce::String title_;
    juce::String roleSub_;
    juce::String formatHint_;
    juce::String busyFile_;
    juce::String busyStage_;
    bool isTarget_ = false;
    bool hover_ = false;
    bool dragOver_ = false;
};

// Flat speaker preview button (distinct from Play/Pause).
class SpeakerButton final : public juce::Button {
public:
    SpeakerButton() : juce::Button("Preview") { setWantsKeyboardFocus(true); }

    void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
        auto r = getLocalBounds().reduced(1);
        if (isEnabled() && down) r = r.translated(1, 1);
        g.setColour(!isEnabled() ? col::surfaceRaised()
                    : highlighted ? col::orange()
                    : col::paperLight());
        g.fillRect(r);
        g.setColour(isEnabled() ? col::ink() : col::disabled());
        g.drawRect(r, 2);
        drawSpeakerIcon(g, r.toFloat(), isEnabled() ? col::ink() : col::disabled());
        if (hasKeyboardFocus(true)) patterns::drawFocusRing(g, r);
    }
};

// Slim loaded-input row: role chip + middle-elided filename (click to replace) + range/menu + speaker preview.
class InputRow final : public juce::Component {
public:
    std::function<void()> onReplace;
    std::function<void()> onPreview;
    std::function<void()> onMoreMenu;

    InputRow() {
        addAndMakeVisible(replaceBtn_);
        replaceBtn_.onClick = [this] { if (onReplace) onReplace(); };
        addAndMakeVisible(moreBtn_);
        moreBtn_.onClick = [this] { if (onMoreMenu) onMoreMenu(); };
        addAndMakeVisible(previewBtn_);
        previewBtn_.onClick = [this] { if (onPreview) onPreview(); };
    }

    void setData(const juce::String& roleText, const juce::String& fileName,
                 const juce::String& fullPath, const juce::String& changeHint,
                 const juce::String& previewA11y, bool isTarget,
                 const juce::String& moreA11y = {}) {
        role_ = roleText;
        isTarget_ = isTarget;
        replaceBtn_.setButtonText(elideFileNameMiddle(fileName, 40));
        replaceBtn_.setTooltip(fullPath + "\n" + changeHint);
        previewBtn_.setTooltip(previewA11y);
        previewBtn_.setTitle(previewA11y);
        if (moreA11y.isNotEmpty()) {
            moreBtn_.setTooltip(moreA11y);
            moreBtn_.setTitle(moreA11y);
        }
        repaint();
    }

    void setBusy(bool busy) {
        if (busy_ == busy) return;
        busy_ = busy;
        repaint();
    }

    void setDragHover(bool over) {
        if (dragOver_ == over) return;
        dragOver_ = over;
        repaint();
    }

    void mouseUp(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu() && onMoreMenu) onMoreMenu();
    }

    void paint(juce::Graphics& g) override {
        auto card = getLocalBounds().reduced(0, 0).withTrimmedRight(2).withTrimmedBottom(2);
        patterns::drawPanelBox(g, card, dragOver_ ? col::orange() : col::paperLight(), false);

        // Role swatch bar
        auto chip = juce::Rectangle<int>(card.getX(), card.getY(), 110, card.getHeight());
        g.setColour(busy_ ? col::mustard() : (isTarget_ ? col::cobalt() : col::tomato()));
        g.fillRect(chip);
        g.setColour(col::ink());
        g.fillRect(chip.getRight() - 2, chip.getY(), 2, chip.getHeight());

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        g.setFont(lf ? lf->font(15.0f) : juce::Font(juce::FontOptions(15.0f)));
        g.setColour(busy_ ? col::ink() : col::paperLight());
        g.drawText(role_, chip.reduced(6, 0), juce::Justification::centred, false);
    }

    void resized() override {
        auto card = getLocalBounds().withTrimmedRight(2).withTrimmedBottom(2);
        auto inner = card.withTrimmedLeft(116).reduced(4, 5);
        previewBtn_.setBounds(inner.removeFromRight(38));
        inner.removeFromRight(4);
        moreBtn_.setBounds(inner.removeFromRight(34));
        inner.removeFromRight(4);
        replaceBtn_.setBounds(inner);
    }

private:
    juce::String role_;
    bool isTarget_ = false;
    bool busy_ = false;
    bool dragOver_ = false;
    juce::TextButton replaceBtn_;
    juce::TextButton moreBtn_{"..."};
    SpeakerButton previewBtn_;
};

// Cached result waveform view: static peaks cached into Image so playhead ticks only repaint
// the old/new playhead columns (START_HERE.md 5.3 / V16!).
class WaveformView final : public juce::Component {
public:
    std::function<juce::File()> dragFileProvider;

    WaveformView() {
        addAndMakeVisible(dragBtn_);
        dragBtn_.setTooltip("WAV");
        dragBtn_.onClick = [] {};
        dragBtn_.addMouseListener(this, false);
    }

    void setHeaderText(const juce::String& resultLabel, const juce::String& dragLabel,
                       const juce::String& dragHint) {
        resultLabel_ = resultLabel;
        dragLabel_ = dragLabel;
        dragBtn_.setButtonText(preparingWav_ ? preparingLabel_ : dragLabel_);
        dragBtn_.setTooltip(dragHint);
        dragBtn_.setTitle(dragBtn_.getButtonText());
        repaint(getLocalBounds().removeFromTop(34));
    }

    void setPreparingWav(bool preparing, const juce::String& preparingLabel) {
        preparingWav_ = preparing;
        preparingLabel_ = preparingLabel;
        dragBtn_.setButtonText(preparing ? preparingLabel_ : dragLabel_);
        repaint(getLocalBounds().removeFromTop(34));
    }

    void setProcessingMessage(const juce::String& msg) {
        if (processingMsg_ == msg) return;
        processingMsg_ = msg;
        repaint();
    }

    void setPendingBadge(const juce::String& badge) {
        if (pendingBadge_ == badge) return;
        pendingBadge_ = badge;
        repaint(getLocalBounds().removeFromTop(34));
    }

    void setExternalDropHover(stable::Drop target, bool isResynth,
                              const juce::String& srcTitle, const juce::String& srcFile,
                              const juce::String& tgtTitle, const juce::String& tgtFile) {
        if (extDrop_ == target && extResynth_ == isResynth &&
            extSrcTitle_ == srcTitle && extSrcFile_ == srcFile &&
            extTgtTitle_ == tgtTitle && extTgtFile_ == tgtFile) return;
        extDrop_ = target;
        extResynth_ = isResynth;
        extSrcTitle_ = srcTitle;
        extSrcFile_ = srcFile;
        extTgtTitle_ = tgtTitle;
        extTgtFile_ = tgtFile;
        repaint();
    }

    void clearExternalDropHover() {
        if (extDrop_ == stable::Drop::Reject) return;
        extDrop_ = stable::Drop::Reject;
        repaint();
    }

    void setDragEnabled(bool enabled) { dragBtn_.setEnabled(enabled && !preparingWav_); }

    void setPeaks(std::vector<float> peaks, bool isResynth) {
        peaks_ = std::move(peaks);
        isResynth_ = isResynth;
        rebuildCache();
        repaint();
    }

    void setProgress(double p) {
        const double clamped = std::clamp(p, 0.0, 1.0);
        if (std::abs(clamped - progress_) < 1e-4) return;
        const auto wave = waveRect();
        const int oldX = wave.getX() + static_cast<int>(progress_ * wave.getWidth());
        const int newX = wave.getX() + static_cast<int>(clamped * wave.getWidth());
        progress_ = clamped;
        if (oldX != newX) {
            repaint(oldX - 6, wave.getY(), 13, wave.getHeight());
            repaint(newX - 6, wave.getY(), 13, wave.getHeight());
        }
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (e.eventComponent == &dragBtn_) dragStarted_ = false;
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (e.eventComponent == &dragBtn_ && dragBtn_.isEnabled() && !preparingWav_ &&
            !dragStarted_ && e.getDistanceFromDragStart() >= 6 && dragFileProvider) {
            dragStarted_ = true;
            const auto f = dragFileProvider();
            if (f.existsAsFile()) {
                juce::DragAndDropContainer::performExternalDragDropOfFiles(
                    {f.getFullPathName()}, false, this);
            }
        }
    }

    void mouseUp(const juce::MouseEvent&) override { dragStarted_ = false; }

    void resized() override {
        auto top = getLocalBounds().reduced(10, 6).removeFromTop(30);
        dragBtn_.setBounds(top.removeFromRight(142));
        rebuildCache();
    }

    void paint(juce::Graphics& g) override {
        auto card = getLocalBounds().withTrimmedRight(4).withTrimmedBottom(4);
        patterns::drawPanelBox(g, card, col::paperLight(), true);

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        auto makeFont = [&](float sz) { return lf ? lf->font(sz) : juce::Font(juce::FontOptions(sz)); };

        g.setFont(makeFont(16.0f));
        g.setColour(col::ink());
        g.drawText(resultLabel_, card.getX() + 12, card.getY() + 6, 120, 28,
                   juce::Justification::centredLeft, false);

        if (pendingBadge_.isNotEmpty()) {
            g.setColour(col::cobalt());
            g.setFont(makeFont(14.0f));
            g.drawText(pendingBadge_, card.getX() + 130, card.getY() + 6,
                       std::max(40, card.getWidth() - 290), 28,
                       juce::Justification::centredLeft, true);
        }

        const auto wave = waveRect();
        if (cache_.isValid()) {
            g.drawImageAt(cache_, wave.getX(), wave.getY());
        } else {
            g.setColour(col::paperLight());
            g.fillRect(wave);
            g.setColour(col::ink());
            g.drawRect(wave, 2);
        }

        // Playhead line (tomato 2px + top triangle marker)
        if (!peaks_.empty()) {
            const int px = wave.getX() + static_cast<int>(progress_ * wave.getWidth());
            g.setColour(col::tomato());
            g.fillRect(px - 1, wave.getY() + 1, 2, wave.getHeight() - 2);
            juce::Path tri;
            tri.addTriangle(static_cast<float>(px - 5), static_cast<float>(wave.getY()),
                            static_cast<float>(px + 5), static_cast<float>(wave.getY()),
                            static_cast<float>(px), static_cast<float>(wave.getY() + 8));
            g.fillPath(tri);
        }

        // Inline processing stage overlay when waiting for first result or rendering
        if (processingMsg_.isNotEmpty()) {
            const int bw = std::min(wave.getWidth() - 24, 340);
            const auto pill = wave.withSizeKeepingCentre(bw, 36);
            g.setColour(col::paperLight().withAlpha(0.92f));
            g.fillRect(pill);
            g.setColour(col::cobalt());
            g.drawRect(pill, 2);
            g.setFont(makeFont(15.0f));
            g.drawText(processingMsg_, pill.reduced(8, 0), juce::Justification::centred, true);
        }

        // Dynamic external drag-drop split overlay (P0/P1 §5.2)!
        if (extDrop_ != stable::Drop::Reject) {
            if (!extResynth_) {
                g.setColour(col::tomato().withAlpha(0.24f));
                g.fillRect(wave);
                g.setColour(col::tomato());
                g.drawRect(wave, 3);
                g.setFont(makeFont(20.0f));
                g.drawText(extSrcTitle_, wave.getX() + 12, wave.getCentreY() - 24, wave.getWidth() - 24, 26,
                           juce::Justification::centred, true);
                if (extSrcFile_.isNotEmpty()) {
                    g.setColour(col::ink());
                    g.setFont(makeFont(14.0f));
                    g.drawText(elideFileNameMiddle(extSrcFile_, 38),
                               wave.getX() + 12, wave.getCentreY() + 6, wave.getWidth() - 24, 22,
                               juce::Justification::centred, true);
                }
            } else {
                const int halfW = wave.getWidth() / 2;
                const auto leftR = wave.withWidth(halfW);
                const auto rightR = wave.withTrimmedLeft(halfW);
                const bool hitL = (extDrop_ == stable::Drop::Source);
                const bool hitR = (extDrop_ == stable::Drop::Target);

                g.setColour(col::tomato().withAlpha(hitL ? 0.30f : 0.10f));
                g.fillRect(leftR);
                g.setColour(col::cobalt().withAlpha(hitR ? 0.30f : 0.10f));
                g.fillRect(rightR);

                g.setColour(hitL ? col::tomato() : col::inkSoft());
                g.drawRect(leftR, hitL ? 3 : 1);
                g.setColour(hitR ? col::cobalt() : col::inkSoft());
                g.drawRect(rightR, hitR ? 3 : 1);

                g.setColour(col::ink());
                g.fillRect(rightR.getX() - 1, wave.getY(), 2, wave.getHeight());

                g.setFont(makeFont(17.0f));
                g.setColour(hitL ? col::tomato() : col::ink());
                g.drawText(extSrcTitle_, leftR.getX() + 8, leftR.getCentreY() - 22, leftR.getWidth() - 16, 24,
                           juce::Justification::centred, true);
                g.setFont(makeFont(13.0f));
                g.setColour(col::ink());
                if (extSrcFile_.isNotEmpty()) {
                    g.drawText(elideFileNameMiddle(extSrcFile_, 26),
                               leftR.getX() + 8, leftR.getCentreY() + 6, leftR.getWidth() - 16, 20,
                               juce::Justification::centred, true);
                }

                g.setFont(makeFont(17.0f));
                g.setColour(hitR ? col::cobalt() : col::ink());
                g.drawText(extTgtTitle_, rightR.getX() + 8, rightR.getCentreY() - 22, rightR.getWidth() - 16, 24,
                           juce::Justification::centred, true);
                g.setFont(makeFont(13.0f));
                g.setColour(col::ink());
                if (extTgtFile_.isNotEmpty()) {
                    g.drawText(elideFileNameMiddle(extTgtFile_, 26),
                               rightR.getX() + 8, rightR.getCentreY() + 6, rightR.getWidth() - 16, 20,
                               juce::Justification::centred, true);
                }
            }
        }
    }

private:
    juce::Rectangle<int> waveRect() const {
        auto card = getLocalBounds().withTrimmedRight(4).withTrimmedBottom(4);
        return card.withTrimmedTop(40).reduced(10, 8);
    }

    void rebuildCache() {
        const auto w = waveRect();
        if (w.getWidth() <= 4 || w.getHeight() <= 4) {
            cache_ = {};
            return;
        }
        cache_ = juce::Image(juce::Image::ARGB, w.getWidth(), w.getHeight(), false);
        juce::Graphics cg(cache_);
        cg.fillAll(col::paperLight());

        // Faint centerline
        cg.setColour(col::inkSoft().withAlpha(0.35f));
        cg.fillRect(0, w.getHeight() / 2, w.getWidth(), 1);

        // Actual result peaks only (never fake waves)
        if (!peaks_.empty()) {
            cg.setColour(isResynth_ ? col::cobalt() : col::ink());
            const float halfH = static_cast<float>(w.getHeight()) * 0.44f;
            const float mid = static_cast<float>(w.getHeight()) * 0.5f;
            const float step = static_cast<float>(w.getWidth()) / static_cast<float>(peaks_.size());
            const int barW = std::max(2, static_cast<int>(std::floor(step)) - 1);
            for (std::size_t i = 0; i < peaks_.size(); ++i) {
                const float h = std::max(1.0f, peaks_[i] * halfH);
                const int x = static_cast<int>(static_cast<float>(i) * step);
                cg.fillRect(x, static_cast<int>(mid - h), barW, std::max(2, static_cast<int>(h * 2.0f)));
            }
        }
        cg.setColour(col::ink());
        cg.drawRect(0, 0, w.getWidth(), w.getHeight(), 2);
    }

    juce::String resultLabel_;
    juce::String dragLabel_{"WAV"};
    juce::String preparingLabel_{"WAV..."};
    juce::String processingMsg_;
    juce::String pendingBadge_;
    bool preparingWav_ = false;
    juce::TextButton dragBtn_{"WAV"};
    std::vector<float> peaks_;
    bool isResynth_ = false;
    double progress_ = 0.0;
    bool dragStarted_ = false;
    stable::Drop extDrop_ = stable::Drop::Reject;
    bool extResynth_ = false;
    juce::String extSrcTitle_, extSrcFile_, extTgtTitle_, extTgtFile_;
    juce::Image cache_;
};

// Interactive 2D Material XY Pad — commits ONLY on mouseUp / doubleClick (START_HERE.md 5.3).
class MaterialPad2D final : public juce::Component {
public:
    std::function<void()> onGestureStart;
    std::function<void(double x, double y, bool commit)> onChange;

    MaterialPad2D() { setWantsKeyboardFocus(true); }

    void setXY(double x, double y) {
        x_ = std::clamp(x, -1.0, 1.0);
        y_ = std::clamp(y, -1.0, 1.0);
        repaint();
    }

    void setLabels(const juce::String& mech, const juce::String& dig,
                   const juce::String& deg, const juce::String& alien,
                   const juce::String& autoLbl) {
        mech_ = mech; dig_ = dig; deg_ = deg; alien_ = alien; auto_ = autoLbl;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().reduced(1);
        g.setColour(col::paperLight());
        g.fillRect(b);
        g.setColour(col::ink());
        g.drawRect(b, 2);

        g.setColour(col::inkSoft().withAlpha(0.5f));
        g.drawLine(static_cast<float>(b.getCentreX()), static_cast<float>(b.getY() + 2),
                   static_cast<float>(b.getCentreX()), static_cast<float>(b.getBottom() - 2), 1.0f);
        g.drawLine(static_cast<float>(b.getX() + 2), static_cast<float>(b.getCentreY()),
                   static_cast<float>(b.getRight() - 2), static_cast<float>(b.getCentreY()), 1.0f);

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        g.setFont(lf ? lf->font(14.0f) : juce::Font(juce::FontOptions(14.0f)));
        g.setColour(col::inkSoft());
        g.drawText(mech_, b.getX() + 6, b.getY() + 4, 90, 18, juce::Justification::left, false);
        g.drawText(dig_, b.getRight() - 96, b.getY() + 4, 90, 18, juce::Justification::right, false);
        g.drawText(deg_, b.getX() + 6, b.getBottom() - 22, 90, 18, juce::Justification::left, false);
        g.drawText(alien_, b.getRight() - 96, b.getBottom() - 22, 90, 18, juce::Justification::right, false);
        g.drawText(auto_, b.getCentreX() - 32, b.getCentreY() + 4, 64, 18, juce::Justification::centred, false);

        const int px = b.getX() + static_cast<int>((x_ + 1.0) * 0.5 * b.getWidth());
        const int py = b.getY() + static_cast<int>((y_ + 1.0) * 0.5 * b.getHeight());
        g.setColour(col::tomato());
        g.fillRect(px - 6, py - 6, 12, 12);
        g.setColour(col::ink());
        g.drawRect(px - 6, py - 6, 12, 12, 2);

        if (hasKeyboardFocus(true)) patterns::drawFocusRing(g, b);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (onGestureStart) onGestureStart();
        updateFrom(e, false);
    }
    void mouseDrag(const juce::MouseEvent& e) override { updateFrom(e, false); }
    void mouseUp(const juce::MouseEvent& e) override { updateFrom(e, true); }
    void mouseDoubleClick(const juce::MouseEvent&) override {
        if (onGestureStart) onGestureStart();
        x_ = 0.0;
        y_ = 0.0;
        repaint();
        if (onChange) onChange(0.0, 0.0, true);
    }
    bool keyPressed(const juce::KeyPress& k) override {
        const double step = k.getModifiers().isShiftDown() ? 0.2 : 0.05;
        double dx = 0.0, dy = 0.0;
        if (k == juce::KeyPress::leftKey) dx = -step;
        else if (k == juce::KeyPress::rightKey) dx = step;
        else if (k == juce::KeyPress::upKey) dy = -step;
        else if (k == juce::KeyPress::downKey) dy = step;
        else return false;
        if (onGestureStart) onGestureStart();
        x_ = std::clamp(x_ + dx, -1.0, 1.0);
        y_ = std::clamp(y_ + dy, -1.0, 1.0);
        repaint();
        if (onChange) onChange(x_, y_, true);
        return true;
    }

private:
    void updateFrom(const juce::MouseEvent& e, bool commit) {
        const auto b = getLocalBounds().reduced(1).toFloat();
        x_ = std::clamp(static_cast<double>((e.position.x - b.getX()) / std::max(1.0f, b.getWidth())) * 2.0 - 1.0,
                        -1.0, 1.0);
        y_ = std::clamp(static_cast<double>((e.position.y - b.getY()) / std::max(1.0f, b.getHeight())) * 2.0 - 1.0,
                        -1.0, 1.0);
        repaint();
        if (onChange) onChange(x_, y_, commit);
    }

    double x_ = 0.0;
    double y_ = 0.0;
    juce::String mech_, dig_, deg_, alien_, auto_;
};

// Flat geometric 3-dot ("...") or down-triangle menu button (zero text clipping!).
class GlyphMenuButton final : public juce::Button {
public:
    enum class Kind { Dots, DownArrow };
    explicit GlyphMenuButton(Kind kind) : juce::Button("Menu"), kind_(kind) {
        setWantsKeyboardFocus(true);
    }
    void paintButton(juce::Graphics& g, bool highlighted, bool down) override {
        auto r = getLocalBounds().reduced(1);
        if (isEnabled() && down) r = r.translated(1, 1);
        g.setColour(!isEnabled() ? col::surfaceRaised()
                    : highlighted ? col::orange()
                    : col::paperLight());
        g.fillRect(r);
        g.setColour(isEnabled() ? col::ink() : col::disabled());
        g.drawRect(r, 2);

        const int cx = r.getCentreX();
        const int cy = r.getCentreY();
        if (kind_ == Kind::Dots) {
            g.fillRect(cx - 8, cy - 2, 4, 4);
            g.fillRect(cx - 2, cy - 2, 4, 4);
            g.fillRect(cx + 4, cy - 2, 4, 4);
        } else {
            juce::Path tri;
            tri.addTriangle(static_cast<float>(cx - 5), static_cast<float>(cy - 3),
                            static_cast<float>(cx + 5), static_cast<float>(cy - 3),
                            static_cast<float>(cx), static_cast<float>(cy + 4));
            g.fillPath(tri);
        }
        if (hasKeyboardFocus(true)) patterns::drawFocusRing(g, r);
    }
private:
    Kind kind_;
};

// Flat Kit role pad (START_HERE.md 2.4 & 3.2):
// click/Enter = preview 1x, drag >= 6px = cancel preview & external WAV drag 1x,
// menu badge or Shift+F10 = Replace / Lock menu.
class KitPad final : public juce::Component {
public:
    std::function<void()> onPreview;
    std::function<void()> onOpenMenu;
    std::function<juce::File()> dragFileProvider;

    explicit KitPad(int roleIndex) : roleIndex_(roleIndex), menuBtn_(GlyphMenuButton::Kind::Dots) {
        setWantsKeyboardFocus(true);
        addAndMakeVisible(menuBtn_);
        menuBtn_.onClick = [this] { if (onOpenMenu) onOpenMenu(); };
    }

    void setData(const juce::String& roleName, bool filled, bool locked, bool dragReady,
                 const juce::String& moreTip, bool bodyLocked = false) {
        roleName_ = roleName;
        filled_ = filled;
        locked_ = locked;
        bodyLocked_ = bodyLocked;
        dragReady_ = dragReady;
        menuBtn_.setTooltip(moreTip);
        menuBtn_.setTitle(moreTip);
        setTitle(roleName);
        repaint();
    }

    void resized() override {
        menuBtn_.setBounds(getWidth() - 36, 4, 30, 26);
    }

    void paint(juce::Graphics& g) override {
        auto card = getLocalBounds().withTrimmedRight(3).withTrimmedBottom(3);
        patterns::drawPanelBox(g, card,
                               !filled_ ? col::surfaceRaised()
                                        : (down_ ? col::orange()
                                                 : (hover_ ? col::surfaceRaised() : col::paperLight())),
                               true);

        // Left pattern swatch mapped to original Drumulizer LOW/MID/HIGH/TEXTURE palette
        auto swatch = card.withWidth(22).reduced(2, 2);
        switch (roleIndex_) {
        case 0: patterns::drawWideBand(g, swatch, col::tomato(), col::orange(), 5, 10); break;
        case 1: patterns::drawDiagonal(g, swatch, col::paperLight(), col::mustard(), col::paper(), 6); break;
        case 2: patterns::drawHalftone(g, swatch, col::paperLight(), col::cobalt(), 8, 2.0f); break;
        default: patterns::drawStepped(g, swatch, col::paperLight(), col::teal().withAlpha(0.55f), col::violet().withAlpha(0.45f), 8, 6); break;
        }
        g.setColour(col::ink());
        g.fillRect(swatch.getRight(), card.getY(), 2, card.getHeight());

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        g.setFont(lf ? lf->font(18.0f) : juce::Font(juce::FontOptions(18.0f)));
        g.setColour(filled_ ? col::ink() : col::disabled());
        auto textArea = card.withTrimmedLeft(30).withTrimmedRight(40);
        g.drawText(roleName_, textArea, juce::Justification::centredLeft, false);

        if (locked_) {
            // Flat padlock badge (full lock takes precedence over body lock)
            const int lx = card.getRight() - 56;
            const int ly = card.getBottom() - 22;
            g.setColour(col::cobalt());
            g.fillRect(lx, ly, 12, 10);
            g.drawRect(lx + 2, ly - 5, 8, 6, 2);
        } else if (bodyLocked_) {
            // Subtle body-lock hollow padlock badge (SOUND-P2 §4)
            const int lx = card.getRight() - 56;
            const int ly = card.getBottom() - 22;
            g.setColour(col::mustard());
            g.drawRect(lx, ly, 12, 10, 2);
            g.drawRect(lx + 2, ly - 5, 8, 6, 2);
        }

        if (hasKeyboardFocus(true)) patterns::drawFocusRing(g, card);
    }

    void mouseEnter(const juce::MouseEvent&) override { hover_ = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hover_ = false; down_ = false; repaint(); }
    void mouseDown(const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu()) {
            if (onOpenMenu) onOpenMenu();
            return;
        }
        down_ = true;
        dragging_ = false;
        repaint();
    }
    void mouseDrag(const juce::MouseEvent& e) override {
        if (!down_ || dragging_ || !filled_ || !dragReady_) return;
        if (e.getDistanceFromDragStart() >= 6) {
            dragging_ = true;
            down_ = false;
            repaint();
            if (dragFileProvider) {
                const auto f = dragFileProvider();
                if (f.existsAsFile()) {
                    juce::DragAndDropContainer::performExternalDragDropOfFiles(
                        {f.getFullPathName()}, false, this);
                }
            }
        }
    }
    void mouseUp(const juce::MouseEvent& e) override {
        const bool wasClick = down_ && !dragging_ && getLocalBounds().contains(e.getPosition());
        down_ = false;
        dragging_ = false;
        repaint();
        if (wasClick && filled_ && onPreview) onPreview();
    }
    bool keyPressed(const juce::KeyPress& k) override {
        if (k == juce::KeyPress::returnKey || k == juce::KeyPress::spaceKey) {
            if (filled_ && onPreview) onPreview();
            return true;
        }
        if ((k == juce::KeyPress::F10Key && k.getModifiers().isShiftDown()) ||
            k.getKeyCode() == 0x5D /* VK_APPS / Menu key */) {
            if (onOpenMenu) onOpenMenu();
            return true;
        }
        return false;
    }

private:
    int roleIndex_ = 0;
    juce::String roleName_;
    bool filled_ = false;
    bool locked_ = false;
    bool bodyLocked_ = false;
    bool dragReady_ = false;
    bool hover_ = false;
    bool down_ = false;
    bool dragging_ = false;
    GlyphMenuButton menuBtn_;
};

// Top-layer modal overlay host (P0 §4.1):
// Always positioned independently of MainComponent empty/result branches, blocks clicks/drags behind it,
// draws dim scrim and print panel frame in its own paint(), and hosts all modal children cleanly.
class OverlayHost final : public juce::Component {
public:
    std::function<void()> onBackgroundClick;
    std::function<void(juce::Graphics&, juce::Rectangle<int>)> onPaintCard;
    std::function<void(juce::Rectangle<int>)> onLayoutCard;

    OverlayHost() {
        setInterceptsMouseClicks(true, true);
        setFocusContainerType(FocusContainerType::focusContainer);
    }

    void setCardBounds(juce::Rectangle<int> card) {
        card_ = card;
        if (onLayoutCard) onLayoutCard(card_);
        repaint();
    }

    juce::Rectangle<int> cardBounds() const noexcept { return card_; }

    void paint(juce::Graphics& g) override {
        g.setColour(col::ink().withAlpha(0.58f));
        g.fillRect(getLocalBounds());
        if (!card_.isEmpty()) {
            patterns::drawPanelBox(g, card_, col::paperLight(), true);
            g.setColour(col::ink());
            g.fillRect(card_.getX(), card_.getY() + 42, card_.getWidth(), 2);
            if (onPaintCard) onPaintCard(g, card_);
        }
    }

    void resized() override {
        if (onLayoutCard) onLayoutCard(card_);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        if (!card_.contains(e.getPosition()) && onBackgroundClick) {
            onBackgroundClick();
        }
    }

private:
    juce::Rectangle<int> card_;
};

// Interactive Range Editor waveform canvas (min/max peaks, start/end handles, body pan, wheel zoom).
class RangeWaveformCanvas final : public juce::Component {
public:
    std::function<void(std::int64_t firstFrame, std::int64_t endFrame)> onRangeChanged;

    void setOverview(std::vector<float> mins, std::vector<float> maxs,
                     std::int64_t totalFrames, std::int64_t selFirst, std::int64_t selEnd) {
        mins_ = std::move(mins);
        maxs_ = std::move(maxs);
        totalFrames_ = std::max<std::int64_t>(1, totalFrames);
        viewStart_ = 0.0;
        viewSpan_ = 1.0;
        selFirst_ = std::clamp<std::int64_t>(selFirst, 0, totalFrames_);
        selEnd_ = std::clamp<std::int64_t>(selEnd, selFirst_, totalFrames_);
        repaint();
    }

    void setSelection(std::int64_t first, std::int64_t end) {
        selFirst_ = std::clamp<std::int64_t>(first, 0, totalFrames_);
        selEnd_ = std::clamp<std::int64_t>(end, selFirst_, totalFrames_);
        repaint();
    }

    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().reduced(1);
        g.setColour(col::paperLight());
        g.fillRect(b);

        if (!mins_.empty() && mins_.size() == maxs_.size()) {
            const float mid = static_cast<float>(b.getCentreY());
            const float halfH = static_cast<float>(b.getHeight()) * 0.44f;
            const std::size_t n = mins_.size();
            g.setColour(col::ink());
            for (int x = 0; x < b.getWidth(); ++x) {
                const double norm = viewStart_ + (static_cast<double>(x) / std::max(1, b.getWidth())) * viewSpan_;
                if (norm < 0.0 || norm >= 1.0) continue;
                const std::size_t idx = std::min(n - 1, static_cast<std::size_t>(norm * static_cast<double>(n)));
                const float y1 = mid - maxs_[idx] * halfH;
                const float y2 = mid - mins_[idx] * halfH;
                g.fillRect(b.getX() + x, static_cast<int>(y1), 1, std::max(1, static_cast<int>(y2 - y1)));
            }
        }

        const int x0 = frameToX(selFirst_);
        const int x1 = frameToX(selEnd_);
        // Shade unselected regions
        g.setColour(col::ink().withAlpha(0.28f));
        if (x0 > b.getX()) g.fillRect(b.getX(), b.getY(), std::min(b.getWidth(), x0 - b.getX()), b.getHeight());
        if (x1 < b.getRight()) g.fillRect(std::max(b.getX(), x1), b.getY(), b.getRight() - std::max(b.getX(), x1), b.getHeight());

        // Selection border + handles
        const int sx0 = std::clamp(x0, b.getX(), b.getRight() - 1);
        const int sx1 = std::clamp(x1, sx0 + 1, b.getRight());
        g.setColour(col::tomato());
        g.fillRect(sx0 - 2, b.getY(), 4, b.getHeight());
        g.fillRect(sx1 - 2, b.getY(), 4, b.getHeight());
        g.drawRect(sx0, b.getY(), std::max(1, sx1 - sx0), b.getHeight(), 2);

        g.setColour(col::ink());
        g.drawRect(b, 2);
    }

    void mouseDown(const juce::MouseEvent& e) override {
        const int x0 = frameToX(selFirst_);
        const int x1 = frameToX(selEnd_);
        dragStartFirst_ = selFirst_;
        dragStartEnd_ = selEnd_;
        dragStartX_ = e.x;
        if (std::abs(e.x - x0) <= 10) dragMode_ = DragMode::Start;
        else if (std::abs(e.x - x1) <= 10) dragMode_ = DragMode::End;
        else if (e.x > x0 && e.x < x1) dragMode_ = DragMode::Move;
        else dragMode_ = DragMode::None;
    }

    void mouseDrag(const juce::MouseEvent& e) override {
        if (dragMode_ == DragMode::None) return;
        const std::int64_t df = xToFrame(e.x) - xToFrame(dragStartX_);
        if (dragMode_ == DragMode::Start) {
            selFirst_ = std::clamp<std::int64_t>(dragStartFirst_ + df, 0, selEnd_ - 1);
        } else if (dragMode_ == DragMode::End) {
            selEnd_ = std::clamp<std::int64_t>(dragStartEnd_ + df, selFirst_ + 1, totalFrames_);
        } else if (dragMode_ == DragMode::Move) {
            const std::int64_t len = dragStartEnd_ - dragStartFirst_;
            const std::int64_t nf = std::clamp<std::int64_t>(dragStartFirst_ + df, 0, totalFrames_ - len);
            selFirst_ = nf;
            selEnd_ = nf + len;
        }
        repaint();
        if (onRangeChanged) onRangeChanged(selFirst_, selEnd_);
    }

    void mouseUp(const juce::MouseEvent&) override { dragMode_ = DragMode::None; }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override {
        if (std::abs(w.deltaY) < 1e-4f) return;
        const double focusNorm = viewStart_ + (static_cast<double>(e.x) / std::max(1, getWidth())) * viewSpan_;
        const double factor = (w.deltaY > 0) ? 0.75 : 1.3333;
        viewSpan_ = std::clamp(viewSpan_ * factor, 0.01, 1.0);
        const double frac = static_cast<double>(e.x) / std::max(1, getWidth());
        viewStart_ = std::clamp(focusNorm - frac * viewSpan_, 0.0, 1.0 - viewSpan_);
        repaint();
    }

private:
    enum class DragMode { None, Start, End, Move };
    int frameToX(std::int64_t f) const {
        const double norm = static_cast<double>(f) / static_cast<double>(std::max<std::int64_t>(1, totalFrames_));
        return static_cast<int>(((norm - viewStart_) / std::max(1e-6, viewSpan_)) * getWidth());
    }
    std::int64_t xToFrame(int x) const {
        const double norm = viewStart_ + (static_cast<double>(x) / std::max(1, getWidth())) * viewSpan_;
        return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(norm * totalFrames_)), 0, totalFrames_);
    }

    std::vector<float> mins_, maxs_;
    std::int64_t totalFrames_ = 1;
    std::int64_t selFirst_ = 0;
    std::int64_t selEnd_ = 1;
    double viewStart_ = 0.0;
    double viewSpan_ = 1.0;
    DragMode dragMode_ = DragMode::None;
    std::int64_t dragStartFirst_ = 0;
    std::int64_t dragStartEnd_ = 1;
    int dragStartX_ = 0;
};

} // namespace d2::ui
