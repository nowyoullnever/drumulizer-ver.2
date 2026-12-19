#pragma once

#include "Copy.hpp"
#include "PrintLook.hpp"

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

// Slim loaded-input row: role chip + middle-elided filename (click to replace) + speaker preview.
class InputRow final : public juce::Component {
public:
    std::function<void()> onReplace;
    std::function<void()> onPreview;

    InputRow() {
        addAndMakeVisible(replaceBtn_);
        replaceBtn_.onClick = [this] { if (onReplace) onReplace(); };
        addAndMakeVisible(previewBtn_);
        previewBtn_.onClick = [this] { if (onPreview) onPreview(); };
    }

    void setData(const juce::String& roleText, const juce::String& fileName,
                 const juce::String& fullPath, const juce::String& changeHint,
                 const juce::String& previewA11y, bool isTarget) {
        role_ = roleText;
        isTarget_ = isTarget;
        replaceBtn_.setButtonText(elideFileNameMiddle(fileName, 44));
        replaceBtn_.setTooltip(fullPath + "\n" + changeHint);
        previewBtn_.setTooltip(previewA11y);
        previewBtn_.setTitle(previewA11y);
        repaint();
    }

    void setDragHover(bool over) {
        if (dragOver_ == over) return;
        dragOver_ = over;
        repaint();
    }

    void paint(juce::Graphics& g) override {
        auto card = getLocalBounds().reduced(0, 0).withTrimmedRight(2).withTrimmedBottom(2);
        patterns::drawPanelBox(g, card, dragOver_ ? col::orange() : col::paperLight(), false);

        // Role swatch bar
        auto chip = juce::Rectangle<int>(card.getX(), card.getY(), 110, card.getHeight());
        g.setColour(isTarget_ ? col::cobalt() : col::tomato());
        g.fillRect(chip);
        g.setColour(col::ink());
        g.fillRect(chip.getRight() - 2, chip.getY(), 2, chip.getHeight());

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        g.setFont(lf ? lf->font(15.0f) : juce::Font(juce::FontOptions(15.0f)));
        g.setColour(col::paperLight());
        g.drawText(role_, chip.reduced(6, 0), juce::Justification::centred, false);
    }

    void resized() override {
        auto card = getLocalBounds().withTrimmedRight(2).withTrimmedBottom(2);
        auto inner = card.withTrimmedLeft(116).reduced(4, 5);
        previewBtn_.setBounds(inner.removeFromRight(40));
        inner.removeFromRight(6);
        replaceBtn_.setBounds(inner);
    }

private:
    juce::String role_;
    bool isTarget_ = false;
    bool dragOver_ = false;
    juce::TextButton replaceBtn_;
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
        dragBtn_.setButtonText(dragLabel);
        dragBtn_.setTooltip(dragHint);
        dragBtn_.setTitle(dragLabel);
        repaint(getLocalBounds().removeFromTop(28));
    }

    void setDragEnabled(bool enabled) { dragBtn_.setEnabled(enabled); }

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

    void mouseDrag(const juce::MouseEvent& e) override {
        if (e.eventComponent == &dragBtn_ && dragBtn_.isEnabled() &&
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
        dragBtn_.setBounds(top.removeFromRight(124));
        rebuildCache();
    }

    void paint(juce::Graphics& g) override {
        auto card = getLocalBounds().withTrimmedRight(4).withTrimmedBottom(4);
        patterns::drawPanelBox(g, card, col::paperLight(), true);

        auto* lf = dynamic_cast<PrintLook*>(&getLookAndFeel());
        g.setFont(lf ? lf->font(16.0f) : juce::Font(juce::FontOptions(16.0f)));
        g.setColour(col::ink());
        g.drawText(resultLabel_, card.getX() + 12, card.getY() + 6, 180, 28,
                   juce::Justification::centredLeft, false);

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
        const int px = wave.getX() + static_cast<int>(progress_ * wave.getWidth());
        g.setColour(col::tomato());
        g.fillRect(px - 1, wave.getY() + 1, 2, wave.getHeight() - 2);
        juce::Path tri;
        tri.addTriangle(static_cast<float>(px - 5), static_cast<float>(wave.getY()),
                        static_cast<float>(px + 5), static_cast<float>(wave.getY()),
                        static_cast<float>(px), static_cast<float>(wave.getY() + 8));
        g.fillPath(tri);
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
    juce::TextButton dragBtn_{"WAV"};
    std::vector<float> peaks_;
    bool isResynth_ = false;
    double progress_ = 0.0;
    bool dragStarted_ = false;
    juce::Image cache_;
};

// Interactive 2D Material XY Pad — commits ONLY on mouseUp / doubleClick (START_HERE.md 5.3).
class MaterialPad2D final : public juce::Component {
public:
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

    void mouseDown(const juce::MouseEvent& e) override { updateFrom(e, false); }
    void mouseDrag(const juce::MouseEvent& e) override { updateFrom(e, false); }
    void mouseUp(const juce::MouseEvent& e) override { updateFrom(e, true); }
    void mouseDoubleClick(const juce::MouseEvent&) override {
        x_ = 0.0;
        y_ = 0.0;
        repaint();
        if (onChange) onChange(0.0, 0.0, true);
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
                 const juce::String& moreTip) {
        roleName_ = roleName;
        filled_ = filled;
        locked_ = locked;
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
            // Flat padlock badge
            const int lx = card.getRight() - 56;
            const int ly = card.getBottom() - 22;
            g.setColour(col::cobalt());
            g.fillRect(lx, ly, 12, 10);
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
        if (k == juce::KeyPress::F10Key && k.getModifiers().isShiftDown()) {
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
    bool dragReady_ = false;
    bool hover_ = false;
    bool down_ = false;
    bool dragging_ = false;
    GlyphMenuButton menuBtn_;
};

} // namespace d2::ui
