#pragma once

#include "DrumAssets.h"
#include "Ink.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace d2::ui {

namespace col {
inline juce::Colour fromHex(std::uint32_t argb) noexcept { return juce::Colour(argb); }
inline juce::Colour paper() noexcept { return fromHex(v1::inkset::paper); }
inline juce::Colour paperLight() noexcept { return fromHex(v1::inkset::paperLight); }
inline juce::Colour surfaceRaised() noexcept { return fromHex(v1::inkset::surfaceRaised); }
inline juce::Colour ink() noexcept { return fromHex(v1::inkset::ink); }
inline juce::Colour inkSoft() noexcept { return fromHex(v1::inkset::inkSoft); }
inline juce::Colour tomato() noexcept { return fromHex(v1::inkset::tomato); }
inline juce::Colour orange() noexcept { return fromHex(v1::inkset::orange); }
inline juce::Colour mustard() noexcept { return fromHex(v1::inkset::mustard); }
inline juce::Colour cobalt() noexcept { return fromHex(v1::inkset::cobalt); }
inline juce::Colour teal() noexcept { return fromHex(v1::inkset::teal); }
inline juce::Colour violet() noexcept { return fromHex(v1::inkset::violet); }
inline juce::Colour success() noexcept { return fromHex(v1::inkset::success); }
inline juce::Colour warning() noexcept { return fromHex(v1::inkset::warning); }
inline juce::Colour danger() noexcept { return fromHex(v1::inkset::danger); }
inline juce::Colour disabled() noexcept { return fromHex(v1::inkset::controlDisabled); }
} // namespace col

// Original Drumulizer print-paper geometric patterns (design/styles/patterns.css).
namespace patterns {

inline void drawChecker(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour base,
                        juce::Colour overlay, int cell = 8) {
    g.saveState();
    g.reduceClipRegion(area);
    g.setColour(base);
    g.fillRect(area);
    g.setColour(overlay);
    const int x0 = area.getX();
    const int y0 = area.getY();
    for (int y = 0; y < area.getHeight(); y += cell) {
        for (int x = 0; x < area.getWidth(); x += cell) {
            if (((x / cell) + (y / cell)) % 2 == 0) {
                g.fillRect(x0 + x, y0 + y, cell, cell);
            }
        }
    }
    g.restoreState();
}

inline void drawDiagonal(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour base,
                         juce::Colour stripeA, juce::Colour stripeB, int width = 8) {
    g.saveState();
    g.reduceClipRegion(area);
    g.setColour(base);
    g.fillRect(area);
    const int period = width * 2;
    const int total = area.getWidth() + area.getHeight();
    for (int d = -area.getHeight(); d < total; d += period) {
        juce::Path p1;
        p1.addTriangle(static_cast<float>(area.getX() + d), static_cast<float>(area.getBottom()),
                       static_cast<float>(area.getX() + d + width), static_cast<float>(area.getBottom()),
                       static_cast<float>(area.getX() + d + width + area.getHeight()), static_cast<float>(area.getY()));
        p1.addTriangle(static_cast<float>(area.getX() + d), static_cast<float>(area.getBottom()),
                       static_cast<float>(area.getX() + d + width + area.getHeight()), static_cast<float>(area.getY()),
                       static_cast<float>(area.getX() + d + area.getHeight()), static_cast<float>(area.getY()));
        g.setColour(stripeA);
        g.fillPath(p1);

        juce::Path p2;
        const int d2 = d + width;
        p2.addTriangle(static_cast<float>(area.getX() + d2), static_cast<float>(area.getBottom()),
                       static_cast<float>(area.getX() + d2 + width), static_cast<float>(area.getBottom()),
                       static_cast<float>(area.getX() + d2 + width + area.getHeight()), static_cast<float>(area.getY()));
        p2.addTriangle(static_cast<float>(area.getX() + d2), static_cast<float>(area.getBottom()),
                       static_cast<float>(area.getX() + d2 + width + area.getHeight()), static_cast<float>(area.getY()),
                       static_cast<float>(area.getX() + d2 + area.getHeight()), static_cast<float>(area.getY()));
        g.setColour(stripeB);
        g.fillPath(p2);
    }
    g.restoreState();
}

inline void drawHalftone(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour base,
                         juce::Colour dot, int spacing = 10, float radius = 2.0f) {
    g.saveState();
    g.reduceClipRegion(area);
    g.setColour(base);
    g.fillRect(area);
    g.setColour(dot);
    for (int y = area.getY() + spacing / 2; y < area.getBottom(); y += spacing) {
        for (int x = area.getX() + spacing / 2; x < area.getRight(); x += spacing) {
            g.fillEllipse(static_cast<float>(x) - radius, static_cast<float>(y) - radius,
                          radius * 2.0f, radius * 2.0f);
        }
    }
    g.restoreState();
}

inline void drawStepped(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour base,
                        juce::Colour cTeal, juce::Colour cViolet, int cellW = 12, int cellH = 6) {
    g.saveState();
    g.reduceClipRegion(area);
    g.setColour(base);
    g.fillRect(area);
    for (int y = area.getY(); y < area.getBottom(); y += cellH * 2) {
        for (int x = area.getX(); x < area.getRight(); x += cellW * 2) {
            g.setColour(cTeal);
            g.fillRect(x, y, cellW, cellH * 2);
            g.setColour(cViolet);
            g.fillRect(x, y + cellH, cellW * 2, cellH);
        }
    }
    g.restoreState();
}

inline void drawWideBand(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour base,
                         juce::Colour band, int bandH = 6, int period = 12) {
    g.saveState();
    g.reduceClipRegion(area);
    g.setColour(base);
    g.fillRect(area);
    g.setColour(band);
    for (int y = area.getY(); y < area.getBottom(); y += period) {
        g.fillRect(area.getX(), y, area.getWidth(), bandH);
    }
    g.restoreState();
}

inline void drawPanelBox(juce::Graphics& g, juce::Rectangle<int> area,
                         juce::Colour fill = col::paperLight(), bool shadow = true) {
    if (shadow) {
        g.setColour(col::ink());
        g.fillRect(area.translated(4, 4));
    }
    g.setColour(fill);
    g.fillRect(area);
    g.setColour(col::ink());
    g.drawRect(area, v1::inkset::border);
}

inline void drawFocusRing(juce::Graphics& g, juce::Rectangle<int> area) {
    g.setColour(col::teal());
    g.drawRect(area.expanded(2), 3);
}

} // namespace patterns

// Component property keys for specialized button roles in PrintLook.
namespace props {
inline constexpr const char* role = "d2.role"; // "primary" | "tab" | "lang" | "menu" | "flat"
inline constexpr const char* selected = "d2.selected";
inline constexpr const char* keepShadow = "d2.shadow";
} // namespace props

// Native JUCE 8 LookAndFeel implementing the original Drumulizer print-paper pixel aesthetic
// and embedded x10y12pxDenkiChipHangul typeface (OTF unpacked from verified WOFF2).
class PrintLook final : public juce::LookAndFeel_V4 {
public:
    PrintLook() {
        face_ = juce::Typeface::createSystemTypefaceFor(
            DrumAssets::DenkiChip_otf,
            static_cast<std::size_t>(DrumAssets::DenkiChip_otfSize));
        if (face_ != nullptr) {
            setDefaultSansSerifTypeface(face_);
        }

        // Baseline colour palette so OS dialogs/scrollbars/popups never flash dark/blue.
        setColour(juce::ResizableWindow::backgroundColourId, col::paper());
        setColour(juce::Label::textColourId, col::ink());
        setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::TextButton::buttonColourId, col::paperLight());
        setColour(juce::TextButton::buttonOnColourId, col::cobalt());
        setColour(juce::TextButton::textColourOffId, col::ink());
        setColour(juce::TextButton::textColourOnId, col::paperLight());
        setColour(juce::ToggleButton::textColourId, col::ink());
        setColour(juce::ToggleButton::tickColourId, col::ink());
        setColour(juce::ToggleButton::tickDisabledColourId, col::disabled());
        setColour(juce::ComboBox::backgroundColourId, col::paperLight());
        setColour(juce::ComboBox::textColourId, col::ink());
        setColour(juce::ComboBox::outlineColourId, col::ink());
        setColour(juce::ComboBox::arrowColourId, col::ink());
        setColour(juce::PopupMenu::backgroundColourId, col::paperLight());
        setColour(juce::PopupMenu::textColourId, col::ink());
        setColour(juce::PopupMenu::highlightedBackgroundColourId, col::cobalt());
        setColour(juce::PopupMenu::highlightedTextColourId, col::paperLight());
        setColour(juce::PopupMenu::headerTextColourId, col::inkSoft());
        setColour(juce::TextEditor::backgroundColourId, col::paperLight());
        setColour(juce::TextEditor::textColourId, col::ink());
        setColour(juce::TextEditor::outlineColourId, col::ink());
        setColour(juce::TextEditor::focusedOutlineColourId, col::teal());
        setColour(juce::TextEditor::highlightColourId, col::cobalt());
        setColour(juce::TextEditor::highlightedTextColourId, col::paperLight());
        setColour(juce::CaretComponent::caretColourId, col::ink());
        setColour(juce::Slider::textBoxTextColourId, col::ink());
        setColour(juce::Slider::textBoxBackgroundColourId, col::paperLight());
        setColour(juce::Slider::textBoxOutlineColourId, col::ink());
        setColour(juce::TooltipWindow::backgroundColourId, col::paperLight());
        setColour(juce::TooltipWindow::textColourId, col::ink());
        setColour(juce::TooltipWindow::outlineColourId, col::ink());
        setColour(juce::ScrollBar::thumbColourId, col::inkSoft());
        setColour(juce::ScrollBar::backgroundColourId, col::paper());
    }

    bool hasDenki() const noexcept { return face_ != nullptr; }

    juce::Font font(float h) const {
        if (face_ == nullptr) return juce::Font(juce::FontOptions(h));
        return juce::Font(juce::FontOptions(face_).withHeight(h));
    }

    juce::Font getTextButtonFont(juce::TextButton&, int) override { return font(16.0f); }
    juce::Font getComboBoxFont(juce::ComboBox&) override { return font(16.0f); }
    juce::Font getPopupMenuFont() override { return font(16.0f); }
    juce::Font getLabelFont(juce::Label& l) override {
        const float h = l.getFont().getHeight();
        return font(std::max(14.0f, h));
    }
    juce::Font getAlertWindowTitleFont() override { return font(20.0f); }
    juce::Font getAlertWindowMessageFont() override { return font(16.0f); }
    juce::Font getAlertWindowFont() override { return font(16.0f); }

    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour&, bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override {
        auto bounds = button.getLocalBounds().reduced(1);
        const bool enabled = button.isEnabled();
        const juce::String role = button.getProperties().getWithDefault(props::role, "").toString();
        const bool isSelected = static_cast<bool>(button.getProperties().getWithDefault(props::selected, false)) ||
                                button.getToggleState();

        juce::Colour bg = col::paperLight();
        if (!enabled) {
            bg = col::surfaceRaised();
        } else if (isSelected) {
            bg = col::cobalt();
        } else if (role == "primary") {
            bg = shouldDrawButtonAsHighlighted ? col::orange() : col::mustard();
        } else if (shouldDrawButtonAsHighlighted) {
            bg = col::orange();
        }

        // Tactile (+2, +2) shift on press with fixed hit area.
        auto box = bounds;
        if (enabled && shouldDrawButtonAsDown) box = box.translated(2, 2);

        g.setColour(bg);
        g.fillRect(box);
        g.setColour(enabled ? col::ink() : col::disabled());
        g.drawRect(box, v1::inkset::border);

        // Selected tab/radio emphasis bottom bar.
        if (isSelected && (role == "tab" || role == "lang")) {
            g.setColour(col::mustard());
            g.fillRect(box.getX() + 2, box.getBottom() - 4, box.getWidth() - 4, 3);
        }

        if (button.hasKeyboardFocus(true)) {
            patterns::drawFocusRing(g, bounds);
        }
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool,
                        bool shouldDrawButtonAsDown) override {
        const bool enabled = button.isEnabled();
        const bool isSelected = static_cast<bool>(button.getProperties().getWithDefault(props::selected, false)) ||
                                button.getToggleState();
        juce::Colour fg = col::ink();
        if (!enabled) fg = col::disabled();
        else if (isSelected) fg = col::paperLight();

        auto textBounds = button.getLocalBounds().reduced(10, 2);
        if (enabled && shouldDrawButtonAsDown) textBounds = textBounds.translated(2, 2);

        g.setFont(font(16.0f));
        g.setColour(fg);
        g.drawText(button.getButtonText(), textBounds, juce::Justification::centred, false);
    }

    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                          bool shouldDrawButtonAsHighlighted,
                          bool shouldDrawButtonAsDown) override {
        const auto bounds = button.getLocalBounds();
        const int boxSize = 18;
        juce::Rectangle<int> box(bounds.getX() + 4, bounds.getCentreY() - boxSize / 2, boxSize, boxSize);
        if (button.isEnabled() && shouldDrawButtonAsDown) box = box.translated(1, 1);

        g.setColour(!button.isEnabled() ? col::surfaceRaised()
                    : shouldDrawButtonAsHighlighted ? col::orange()
                    : col::paperLight());
        g.fillRect(box);
        g.setColour(button.isEnabled() ? col::ink() : col::disabled());
        g.drawRect(box, v1::inkset::border);

        if (button.getToggleState()) {
            g.setColour(button.isEnabled() ? col::cobalt() : col::disabled());
            g.fillRect(box.reduced(4));
        }

        g.setFont(font(16.0f));
        g.setColour(button.isEnabled() ? col::ink() : col::disabled());
        auto textArea = bounds.withTrimmedLeft(boxSize + 12);
        g.drawText(button.getButtonText(), textArea, juce::Justification::centredLeft, false);

        if (button.hasKeyboardFocus(true)) {
            patterns::drawFocusRing(g, bounds.reduced(1));
        }
    }

    void drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown,
                      int, int, int, int, juce::ComboBox& box) override {
        juce::Rectangle<int> r(0, 0, width, height);
        r.reduce(1, 1);
        if (box.isEnabled() && isButtonDown) r = r.translated(1, 1);

        g.setColour(box.isEnabled() ? col::paperLight() : col::surfaceRaised());
        g.fillRect(r);
        g.setColour(box.isEnabled() ? col::ink() : col::disabled());
        g.drawRect(r, v1::inkset::border);

        // Flat triangle arrow
        const float cx = static_cast<float>(r.getRight() - 14);
        const float cy = static_cast<float>(r.getCentreY());
        juce::Path tri;
        tri.addTriangle(cx - 5.0f, cy - 3.0f, cx + 5.0f, cy - 3.0f, cx, cy + 4.0f);
        g.fillPath(tri);

        if (box.hasKeyboardFocus(true)) {
            patterns::drawFocusRing(g, r);
        }
    }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override {
        juce::Rectangle<int> r(0, 0, width, height);
        g.setColour(col::paperLight());
        g.fillRect(r);
        g.setColour(col::ink());
        g.drawRect(r, v1::inkset::border);
    }

    void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area,
                           bool isSeparator, bool isActive, bool isHighlighted,
                           bool isTicked, bool hasSubMenu, const juce::String& text,
                           const juce::String& shortcutKeyText, const juce::Drawable*,
                           const juce::Colour*) override {
        if (isSeparator) {
            g.setColour(col::ink());
            g.fillRect(area.getX() + 6, area.getCentreY(), area.getWidth() - 12, 2);
            return;
        }
        auto r = area.reduced(2, 1);
        if (isHighlighted && isActive) {
            g.setColour(col::cobalt());
            g.fillRect(r);
        }
        g.setFont(font(16.0f));
        g.setColour(!isActive ? col::disabled()
                    : (isHighlighted ? col::paperLight() : col::ink()));

        auto textArea = r.withTrimmedLeft(26).withTrimmedRight(hasSubMenu ? 22 : 8);
        if (isTicked) {
            // Flat square check marker
            g.fillRect(r.getX() + 8, r.getCentreY() - 5, 10, 10);
        }
        g.drawText(text, textArea, juce::Justification::centredLeft, false);

        if (shortcutKeyText.isNotEmpty()) {
            g.setFont(font(14.0f));
            g.drawText(shortcutKeyText, textArea, juce::Justification::centredRight, false);
        }
        if (hasSubMenu) {
            const float ax = static_cast<float>(r.getRight() - 10);
            const float ay = static_cast<float>(r.getCentreY());
            juce::Path p;
            p.addTriangle(ax - 4.0f, ay - 5.0f, ax - 4.0f, ay + 5.0f, ax + 3.0f, ay);
            g.fillPath(p);
        }
    }

    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float, float,
                          juce::Slider::SliderStyle, juce::Slider& slider) override {
        const int trackH = 10;
        const int ty = y + (height - trackH) / 2;
        juce::Rectangle<int> track(x, ty, width, trackH);
        g.setColour(col::paper());
        g.fillRect(track);
        g.setColour(slider.isEnabled() ? col::ink() : col::disabled());
        g.drawRect(track, v1::inkset::border);

        const int fillW = std::clamp(static_cast<int>(sliderPos) - x, 0, width);
        if (fillW > 2) {
            g.setColour(slider.isEnabled() ? col::cobalt() : col::disabled());
            g.fillRect(x + 2, ty + 2, std::max(0, fillW - 2), trackH - 4);
        }

        // Sharp square thumb
        const int thumbW = 14;
        const int thumbH = 22;
        const int tx = std::clamp(static_cast<int>(sliderPos) - thumbW / 2, x, x + width - thumbW);
        const int thumbY = y + (height - thumbH) / 2;
        juce::Rectangle<int> thumb(tx, thumbY, thumbW, thumbH);
        g.setColour(slider.isEnabled() ? col::mustard() : col::surfaceRaised());
        g.fillRect(thumb);
        g.setColour(slider.isEnabled() ? col::ink() : col::disabled());
        g.drawRect(thumb, v1::inkset::border);

        if (slider.hasKeyboardFocus(true)) {
            patterns::drawFocusRing(g, juce::Rectangle<int>(x, y, width, height).reduced(1));
        }
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override {
        const float size = static_cast<float>(std::min(width, height)) - 10.0f;
        const float cx = static_cast<float>(x) + static_cast<float>(width) * 0.5f;
        const float cy = static_cast<float>(y) + static_cast<float>(height) * 0.5f;
        const float r = std::max(10.0f, size * 0.5f - 4.0f);
        const float angle = rotaryStartAngle + sliderPos * (rotaryEndAngle - rotaryStartAngle);

        // Outer reference ticks (0 / 50 / 100 — visual reference only, no snapping!)
        g.setColour(slider.isEnabled() ? col::ink() : col::disabled());
        for (float t : {0.0f, 0.5f, 1.0f}) {
            const float a = rotaryStartAngle + t * (rotaryEndAngle - rotaryStartAngle) - juce::MathConstants<float>::halfPi;
            g.drawLine(cx + std::cos(a) * (r + 3.0f), cy + std::sin(a) * (r + 3.0f),
                       cx + std::cos(a) * (r + 8.0f), cy + std::sin(a) * (r + 8.0f), 2.0f);
        }

        // Flat circle body
        g.setColour(slider.isEnabled() ? col::mustard() : col::surfaceRaised());
        g.fillEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
        g.setColour(slider.isEnabled() ? col::ink() : col::disabled());
        g.drawEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f, 2.0f);

        // Bold ink pointer line
        const float pAngle = angle - juce::MathConstants<float>::halfPi;
        g.drawLine(cx, cy, cx + std::cos(pAngle) * (r - 2.0f), cy + std::sin(pAngle) * (r - 2.0f), 3.0f);

        if (slider.hasKeyboardFocus(true)) {
            patterns::drawFocusRing(g, juce::Rectangle<int>(x, y, width, height).reduced(1));
        }
    }

    void fillTextEditorBackground(juce::Graphics& g, int width, int height, juce::TextEditor& te) override {
        g.setColour(te.isEnabled() ? col::paperLight() : col::surfaceRaised());
        g.fillRect(0, 0, width, height);
    }

    void drawTextEditorOutline(juce::Graphics& g, int width, int height, juce::TextEditor& te) override {
        g.setColour(te.hasKeyboardFocus(true) ? col::teal()
                    : (te.isEnabled() ? col::ink() : col::disabled()));
        g.drawRect(0, 0, width, height, te.hasKeyboardFocus(true) ? 3 : v1::inkset::border);
    }

    juce::Label* createSliderTextBox(juce::Slider& slider) override {
        auto* l = juce::LookAndFeel_V4::createSliderTextBox(slider);
        l->setFont(font(14.0f));
        l->setColour(juce::Label::textColourId, col::ink());
        l->setColour(juce::Label::backgroundColourId, col::paperLight());
        l->setColour(juce::Label::outlineColourId, col::ink());
        l->setColour(juce::Label::textWhenEditingColourId, col::ink());
        l->setColour(juce::Label::backgroundWhenEditingColourId, col::paperLight());
        l->setColour(juce::Label::outlineWhenEditingColourId, col::teal());
        l->setJustificationType(juce::Justification::centred);
        return l;
    }

    void drawLabel(juce::Graphics& g, juce::Label& label) override {
        const bool isSliderBox = (dynamic_cast<juce::Slider*>(label.getParentComponent()) != nullptr);
        if (isSliderBox) {
            g.fillAll(col::paperLight());
        } else {
            g.fillAll(label.findColour(juce::Label::backgroundColourId));
        }
        if (!label.isBeingEdited()) {
            const auto alpha = label.isEnabled() ? 1.0f : 0.55f;
            auto fg = isSliderBox ? col::ink() : label.findColour(juce::Label::textColourId);
            g.setColour(fg.withMultipliedAlpha(alpha));
            const float h = std::max(14.0f, label.getFont().getHeight());
            g.setFont(font(h));
            const auto textArea = getLabelBorderSize(label).subtractedFrom(label.getLocalBounds());
            g.drawFittedText(label.getText(), textArea, label.getJustificationType(),
                             juce::jmax(1, static_cast<int>(static_cast<float>(textArea.getHeight()) / h)),
                             label.getMinimumHorizontalScale());
        }
        if (isSliderBox) {
            g.setColour(label.isBeingEdited() ? col::teal() : col::ink());
            g.drawRect(label.getLocalBounds(), 2);
        } else if (!label.findColour(juce::Label::outlineColourId).isTransparent()) {
            g.setColour(label.findColour(juce::Label::outlineColourId));
            g.drawRect(label.getLocalBounds(), 2);
        }
    }

    void drawScrollbar(juce::Graphics& g, juce::ScrollBar&, int x, int y, int width, int height,
                       bool isScrollbarVertical, int thumbStartPosition, int thumbSize,
                       bool isMouseOver, bool) override {
        g.setColour(col::paper());
        g.fillRect(x, y, width, height);
        g.setColour(isMouseOver ? col::orange() : col::inkSoft());
        if (isScrollbarVertical) {
            g.fillRect(x + 2, thumbStartPosition, width - 4, thumbSize);
        } else {
            g.fillRect(thumbStartPosition, y + 2, thumbSize, height - 4);
        }
    }

private:
    juce::Typeface::Ptr face_;
};

} // namespace d2::ui
