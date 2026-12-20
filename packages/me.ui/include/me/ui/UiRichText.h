#pragma once
// Text layout with styled runs (package me.ui): rich text in labels and the lines of multi-line text fields.
//
// Rich text is opt-in per element (ElementDesc::richText) and uses a few tags, case-insensitive:
//
//   <b>bold</b>  <i>italic</i>  <u>underline</u>  <s>strike</s>
//   <color=#ff4040>red</color>  <color=$accent>a token</color>
//   <size=32>units</size>  <size=150%>relative</size>
//   <icon=coin>  <icon=3fa1c0d2e4b59a10>     an inline image: a name from the document's / style sheets'
//                                           icons, or a texture asset id; as high as the text
//   <link=quest42>a link</link>              clickable: UiLinkClicked (C#) with the id
//
// "<<" is a literal '<'; a '<' that does not start a known tag is shown as it is ("<3"). Bold and italic use
// the style's boldFont / italicFont when set, otherwise the regular font drawn thicker / slanted.
//
// The layout is computed here, without ImGui (UiResources measures), so the size an element gets and what
// is drawn agree, and tests can check it; UiTextDraw.h draws it.
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "me/ui/UiModel.h"

namespace me::ui {

class UiResources;

enum TextRunFlags : uint8_t {
    kRunBold = 1u << 0,
    kRunItalic = 1u << 1,
    kRunUnderline = 1u << 2,
    kRunStrike = 1u << 3,
    kRunFauxBold = 1u << 4,    // bold without a bold font: drawn twice, a little apart
    kRunFauxItalic = 1u << 5,  // italic without an italic font: the glyphs are slanted
};

// A piece of one line in one style.
struct TextRun {
    uint32_t begin = 0, end = 0;  // bytes of TextLayout::text
    float x = 0.0f, width = 0.0f;  // from the layout's left edge (alignment included)
    float size = 24.0f;            // font size, units
    AssetId font = 0;
    Color color;                   // used when hasColor (else the element's text color)
    bool hasColor = false;
    uint8_t flags = 0;
    AssetId icon = 0;              // an inline image: the run is one placeholder character
    Vec2 iconSize;
    int16_t link = -1;             // index into TextLayout::links
};

struct TextLine {
    uint32_t begin = 0, end = 0;   // bytes: up to the next line (a '\n' is not included)
    float y = 0.0f, height = 0.0f;  // top and height, units
    float baseline = 0.0f;          // from the layout's top
    float x = 0.0f;                 // left edge of the content (alignment)
    float width = 0.0f;             // without trailing blanks
    uint32_t firstRun = 0, runCount = 0;
};

struct TextLayoutParams {
    AssetId font = 0, boldFont = 0, italicFont = 0;
    float size = 24.0f;
    float wrapWidth = 0.0f;   // <= 0: lines break only at '\n'
    float alignWidth = 0.0f;  // the width lines are aligned in (0: the widest line)
    TextAlign align = TextAlign::Left;
    float lineSpacing = 1.0f;  // times the font's line height
    bool rich = false;         // parse tags (otherwise the text is shown as it is)
    // rich text: color tokens ("$accent") and icon names
    std::function<bool(std::string_view, Color&)> token;
    std::function<AssetId(std::string_view)> icon;
};

struct TextLayout {
    std::string text;  // what is shown (tags removed; an icon is U+FFFC)
    std::vector<TextRun> runs;
    std::vector<TextLine> lines;
    std::vector<std::string> links;
    Vec2 size;         // width of the widest line, height of all lines

    // The line that holds a caret at `byte` (the last line for the end).
    int lineOf(uint32_t byte) const;
    // x of a caret before `byte` (on its line).
    float caretX(uint32_t byte, UiResources& res) const;
    // The caret position nearest to a point (layout units).
    uint32_t caretAt(Vec2 p, UiResources& res) const;
    // The caret position on line `line` nearest to x.
    uint32_t caretOnLine(int line, float x, UiResources& res) const;
    // The link under a point, or -1.
    int linkAt(Vec2 p) const;
};

// Lays out `source` (markup when params.rich).
void layoutText(std::string_view source, const TextLayoutParams& params, UiResources& res, TextLayout& out);

// "<" -> "<<": text from players (names, chat) shown in a rich text element cannot add tags. Bindings in
// rich text elements escape what they insert by themselves, except localized strings.
std::string escapeRichText(std::string_view text);
// The text without tags (what layoutText shows), e.g. for the length of a label.
std::string stripRichText(std::string_view source);

}  // namespace me::ui
