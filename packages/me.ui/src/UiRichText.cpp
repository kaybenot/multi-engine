#include "me/ui/UiRichText.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

#include "me/ui/UiInstance.h"

namespace me::ui {

namespace {

constexpr const char* kIconChar = "\xEF\xBF\xBC";  // U+FFFC OBJECT REPLACEMENT CHARACTER
constexpr float kFauxBoldExtra = 0.04f;             // of the font size: how much wider faux bold glyphs get

struct Style {
    float size = 24.0f;
    Color color;
    bool hasColor = false;
    uint8_t flags = 0;  // kRunBold / Italic / Underline / Strike (before fonts are chosen)
    int16_t link = -1;
};

// A piece of the shown text in one style.
struct Segment {
    uint32_t begin = 0, end = 0;
    Style style;
    AssetId icon = 0;
};

bool equalsNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

bool isBlank(char c) { return c == ' ' || c == '\t'; }

uint32_t nextChar(std::string_view s, uint32_t i) {
    const uint32_t n = static_cast<uint32_t>(s.size());
    if (i >= n) return n;
    ++i;
    while (i < n && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
}

AssetId parseAssetHex(std::string_view s) {
    if (s.size() != 16) return 0;
    AssetId id = 0;
    for (char c : s) {
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return 0;
        id = id << 4 | static_cast<AssetId>(d);
    }
    return id;
}

// Markup -> the shown text and its segments.
class Parser {
public:
    Parser(const TextLayoutParams& p, TextLayout& out) : p_(p), out_(out) { style_.size = p.size; }

    void run(std::string_view src) {
        if (!p_.rich) {
            out_.text.assign(src);
            if (!src.empty()) segments.push_back({0, static_cast<uint32_t>(src.size()), style_, 0});
            return;
        }
        size_t i = 0;
        while (i < src.size()) {
            const char c = src[i];
            if (c == '<') {
                if (i + 1 < src.size() && src[i + 1] == '<') {
                    append("<");
                    i += 2;
                    continue;
                }
                const size_t close = src.find('>', i + 1);
                if (close != std::string_view::npos && tag(src.substr(i + 1, close - i - 1))) {
                    i = close + 1;
                    continue;
                }
            }
            size_t j = i + 1;
            while (j < src.size() && src[j] != '<') ++j;
            append(src.substr(i, j - i));
            i = j;
        }
    }

    std::vector<Segment> segments;

private:
    void append(std::string_view text, AssetId icon = 0) {
        if (text.empty()) return;
        const uint32_t begin = static_cast<uint32_t>(out_.text.size());
        out_.text.append(text);
        const uint32_t end = static_cast<uint32_t>(out_.text.size());
        if (!icon && !segments.empty() && !segments.back().icon && segments.back().end == begin && sameStyle(segments.back().style, style_)) {
            segments.back().end = end;
            return;
        }
        segments.push_back({begin, end, style_, icon});
    }

    static bool sameStyle(const Style& a, const Style& b) {
        return a.size == b.size && a.hasColor == b.hasColor && (!a.hasColor || a.color == b.color) && a.flags == b.flags && a.link == b.link;
    }

    // The inside of <...>: true when it was a tag (applied), false to show it as text.
    bool tag(std::string_view t) {
        if (t.empty() || t.find('<') != std::string_view::npos) return false;
        const bool closing = t[0] == '/';
        if (closing) t.remove_prefix(1);
        std::string_view name = t, value;
        if (const size_t eq = t.find('='); eq != std::string_view::npos) {
            name = t.substr(0, eq);
            value = t.substr(eq + 1);
            while (!value.empty() && isBlank(value.front())) value.remove_prefix(1);
            while (!value.empty() && isBlank(value.back())) value.remove_suffix(1);
            if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front()) value = value.substr(1, value.size() - 2);
        }
        while (!name.empty() && isBlank(name.back())) name.remove_suffix(1);
        static constexpr const char* kTags[] = {"b", "i", "u", "s", "color", "size", "icon", "link"};
        const char* known = nullptr;
        for (const char* k : kTags)
            if (equalsNoCase(name, k)) known = k;
        if (!known) return false;
        const std::string_view k(known);
        if (closing) {
            if (!value.empty() || k == "icon") return false;
            for (size_t s = stack_.size(); s-- > 0;)  // the latest open tag of that name; tags opened inside it close too
                if (stack_[s].first == k) {
                    style_ = stack_[s].second;
                    stack_.resize(s);
                    return true;
                }
            return false;
        }
        if (k == "icon") {
            if (value.empty()) return false;
            AssetId id = p_.icon ? p_.icon(value) : 0;
            if (!id) id = parseAssetHex(value);
            if (id) append(kIconChar, id);
            return true;  // an unknown icon shows nothing
        }
        Style next = style_;
        if (k == "b") next.flags |= kRunBold;
        else if (k == "i") next.flags |= kRunItalic;
        else if (k == "u") next.flags |= kRunUnderline;
        else if (k == "s") next.flags |= kRunStrike;
        else if (k == "color") {
            Color c;
            if (!value.empty() && value[0] == '$') {
                if (!p_.token || !p_.token(value.substr(1), c)) return false;
            } else if (!parseColor(value, c)) {
                return false;
            }
            next.color = c;
            next.hasColor = true;
        } else if (k == "size") {
            if (value.empty()) return false;
            const std::string v(value);
            char* end = nullptr;
            const double n = std::strtod(v.c_str(), &end);
            if (end == v.c_str() || n <= 0.0) return false;
            if (*end == '%') next.size = style_.size * static_cast<float>(n) / 100.0f;
            else if (*end == 0) next.size = static_cast<float>(n);
            else return false;
            next.size = std::clamp(next.size, 1.0f, 1000.0f);
        } else if (k == "link") {
            if (value.empty()) return false;
            next.link = static_cast<int16_t>(out_.links.size());
            out_.links.emplace_back(value);
        }
        stack_.emplace_back(k, style_);
        style_ = next;
        return true;
    }

    const TextLayoutParams& p_;
    TextLayout& out_;
    Style style_;
    std::vector<std::pair<std::string_view, Style>> stack_;
};

// A run as it will be measured and drawn: fonts chosen, faux styles where a font is missing.
TextRun makeRun(const Segment& s, const TextLayoutParams& p, UiResources& res) {
    TextRun r;
    r.begin = s.begin;
    r.end = s.end;
    r.size = s.style.size;
    r.color = s.style.color;
    r.hasColor = s.style.hasColor;
    r.link = s.style.link;
    r.font = p.font;
    r.flags = s.style.flags & (kRunBold | kRunItalic | kRunUnderline | kRunStrike);
    if (s.style.flags & kRunBold) {
        if (p.boldFont) r.font = p.boldFont;
        else r.flags |= kRunFauxBold;
    }
    if (s.style.flags & kRunItalic) {
        if (p.italicFont && !(s.style.flags & kRunBold && p.boldFont)) r.font = p.italicFont;
        else r.flags |= kRunFauxItalic;
    }
    if (s.icon) {
        r.icon = s.icon;
        Vec2 px;
        const float h = r.size;
        r.iconSize = res.imageSize(s.icon, px) && px.y > 0 ? Vec2{h * px.x / px.y, h} : Vec2{h, h};
    }
    return r;
}

float measure(const TextRun& r, std::string_view text, UiResources& res) {
    if (r.icon) return r.iconSize.x;
    if (text.empty()) return 0.0f;
    float w = res.measureText(r.font, r.size, text, 0.0f).x;
    if (r.flags & kRunFauxBold) w += r.size * kFauxBoldExtra;
    return w;
}

}  // namespace

void layoutText(std::string_view source, const TextLayoutParams& p, UiResources& res, TextLayout& out) {
    out = TextLayout{};
    Parser parser(p, out);
    parser.run(source);
    std::vector<TextRun> styles;
    styles.reserve(parser.segments.size());
    for (const Segment& s : parser.segments) styles.push_back(makeRun(s, p, res));
    const std::string_view text = out.text;
    const uint32_t n = static_cast<uint32_t>(text.size());

    // pieces: words, blanks, line breaks, each within one style (icons are words of their own character)
    struct Piece {
        uint32_t begin, end;
        uint32_t style;
        float width;
        enum Kind : uint8_t { Word, Blank, Break } kind;
    };
    std::vector<Piece> pieces;
    for (uint32_t si = 0; si < styles.size(); ++si) {
        const TextRun& st = styles[si];
        if (st.icon) {
            pieces.push_back({st.begin, st.end, si, st.iconSize.x, Piece::Word});
            continue;
        }
        uint32_t i = st.begin;
        while (i < st.end) {
            if (text[i] == '\n') {
                pieces.push_back({i, i + 1, si, 0.0f, Piece::Break});
                ++i;
                continue;
            }
            const bool blank = isBlank(text[i]);
            uint32_t j = i;
            while (j < st.end && text[j] != '\n' && isBlank(text[j]) == blank) ++j;
            pieces.push_back({i, j, si, measure(st, text.substr(i, j - i), res), blank ? Piece::Blank : Piece::Word});
            i = j;
        }
    }

    const float wrap = p.wrapWidth;
    const float spacing = p.lineSpacing > 0.0f ? p.lineSpacing : 1.0f;
    float y = 0.0f;
    TextLine line;
    float x = 0.0f, contentW = 0.0f;
    auto addRun = [&](uint32_t style, uint32_t b, uint32_t e, float w) {
        if (b >= e && !styles[style].icon) return;
        if (line.runCount > 0) {
            TextRun& last = out.runs.back();
            if (last.end == b && !last.icon && !styles[style].icon && last.font == styles[style].font && last.size == styles[style].size &&
                last.flags == styles[style].flags && last.hasColor == styles[style].hasColor && last.color == styles[style].color &&
                last.link == styles[style].link) {
                last.end = e;
                last.width += w;
                x += w;
                return;
            }
        }
        TextRun r = styles[style];
        r.begin = b;
        r.end = e;
        r.x = x;
        r.width = w;
        out.runs.push_back(r);
        ++line.runCount;
        x += w;
    };
    auto finishLine = [&](uint32_t end) {
        line.end = end;
        line.width = contentW;
        float ascent = 0.0f, descent = 0.0f, natural = 0.0f;
        for (uint32_t k = line.firstRun; k < line.firstRun + line.runCount; ++k) {
            const TextRun& r = out.runs[k];
            const float lh = res.lineHeight(r.font, r.size);
            float a = res.ascent(r.font, r.size);
            float d = lh - a;
            if (r.icon) a = std::max(a, r.iconSize.y - d);  // from the text's bottom (its descent below the baseline) up
            ascent = std::max(ascent, a);
            descent = std::max(descent, d);
            natural = std::max(natural, a + d);
        }
        if (line.runCount == 0) {  // an empty line: the style it ends in decides its height
            uint32_t style = 0;
            for (uint32_t s = 0; s < styles.size(); ++s)
                if (styles[s].begin <= line.begin) style = s;
            const AssetId font = styles.empty() ? p.font : styles[style].font;
            const float size = styles.empty() ? p.size : styles[style].size;
            natural = res.lineHeight(font, size);
            ascent = res.ascent(font, size);
        }
        line.y = y;
        line.height = natural * spacing;
        line.baseline = y + (line.height - natural) * 0.5f + ascent;
        y += line.height;
        out.lines.push_back(line);
        line = TextLine{};
        line.begin = end;
        line.firstRun = static_cast<uint32_t>(out.runs.size());
        x = 0.0f;
        contentW = 0.0f;
    };

    line.begin = 0;
    size_t k = 0;
    while (k < pieces.size()) {
        const Piece& pc = pieces[k];
        if (pc.kind == Piece::Break) {
            finishLine(pc.begin);
            line.begin = pc.end;
            ++k;
            continue;
        }
        if (pc.kind == Piece::Blank) {
            addRun(pc.style, pc.begin, pc.end, pc.width);  // blanks keep their place, but not in the line's width
            ++k;
            continue;
        }
        // a word: the words pieces up to the next blank or break, in whatever styles
        size_t e = k;
        float w = 0.0f;
        while (e < pieces.size() && pieces[e].kind == Piece::Word) w += pieces[e++].width;
        if (wrap > 0.0f && contentW > 0.0f && x + w > wrap) {
            // to the next line; blanks at the end of this one stay on it, past its width
            finishLine(pc.begin);
        }
        if (wrap > 0.0f && w > wrap && contentW == 0.0f) {
            // longer than a whole line: as many characters as fit on each line
            for (size_t q = k; q < e; ++q) {
                const Piece& wp = pieces[q];
                const TextRun& st = styles[wp.style];
                if (st.icon) {
                    if (contentW > 0.0f && x + wp.width > wrap) finishLine(wp.begin);
                    addRun(wp.style, wp.begin, wp.end, wp.width);
                    contentW = x;
                    continue;
                }
                uint32_t b = wp.begin;
                while (b < wp.end) {
                    uint32_t fit = b;
                    float fw = 0.0f;
                    for (uint32_t c = b; c < wp.end;) {
                        const uint32_t nx = nextChar(text, c);
                        const float cw = measure(st, text.substr(b, nx - b), res);
                        if (x + cw > wrap) break;
                        fit = nx;
                        fw = cw;
                        c = nx;
                    }
                    if (fit == b) {
                        if (contentW > 0.0f) {  // the next line has room
                            finishLine(b);
                            continue;
                        }
                        fit = nextChar(text, b);  // not even one character fits a line: one per line
                        fw = measure(st, text.substr(b, fit - b), res);
                    }
                    addRun(wp.style, b, fit, fw);
                    contentW = x;
                    b = fit;
                    if (b < wp.end) finishLine(b);
                }
            }
            k = e;
            continue;
        }
        for (size_t q = k; q < e; ++q) addRun(pieces[q].style, pieces[q].begin, pieces[q].end, pieces[q].width);
        contentW = x;
        k = e;
    }
    finishLine(n);

    // alignment
    float widest = 0.0f;
    for (const TextLine& l : out.lines) widest = std::max(widest, l.width);
    const float area = p.alignWidth > 0.0f ? p.alignWidth : widest;
    for (TextLine& l : out.lines) {
        float shift = 0.0f;
        if (p.align == TextAlign::Center) shift = (area - l.width) * 0.5f;
        else if (p.align == TextAlign::Right) shift = area - l.width;
        l.x = shift;
        for (uint32_t r = l.firstRun; r < l.firstRun + l.runCount; ++r) out.runs[r].x += shift;
    }
    out.size = {widest, y};
}

// ============================================================================ carets

int TextLayout::lineOf(uint32_t byte) const {
    for (size_t i = lines.size(); i-- > 0;)
        if (lines[i].begin <= byte) return static_cast<int>(i);
    return 0;
}

float TextLayout::caretX(uint32_t byte, UiResources& res) const {
    if (lines.empty()) return 0.0f;
    const TextLine& l = lines[static_cast<size_t>(lineOf(byte))];
    float x = l.x;
    for (uint32_t k = l.firstRun; k < l.firstRun + l.runCount; ++k) {
        const TextRun& r = runs[k];
        if (byte <= r.begin) return r.x;
        if (byte < r.end) return r.icon ? r.x : r.x + measure(r, std::string_view(text).substr(r.begin, byte - r.begin), res);
        x = r.x + r.width;
    }
    return x;
}

uint32_t TextLayout::caretOnLine(int index, float x, UiResources& res) const {
    if (lines.empty()) return 0;
    index = std::clamp(index, 0, static_cast<int>(lines.size()) - 1);
    const TextLine& l = lines[static_cast<size_t>(index)];
    // the last position of the line: a wrapped line ends before the blank it broke at (the caret stays on it)
    uint32_t last = l.end;
    const bool wrapped = static_cast<size_t>(index) + 1 < lines.size() && lines[static_cast<size_t>(index) + 1].begin == l.end;
    if (wrapped && last > l.begin) last = static_cast<uint32_t>(std::max<int>(static_cast<int>(l.begin), static_cast<int>(last) - 1));
    if (l.runCount == 0 || x <= runs[l.firstRun].x) return l.begin;
    const std::string_view t(text);
    for (uint32_t k = l.firstRun; k < l.firstRun + l.runCount; ++k) {
        const TextRun& r = runs[k];
        if (x > r.x + r.width) continue;
        if (r.icon) return x < r.x + r.width * 0.5f ? r.begin : std::min(r.end, last);
        uint32_t best = r.begin;
        float prev = r.x;
        for (uint32_t c = r.begin; c < r.end;) {
            const uint32_t nx = nextChar(t, c);
            const float cx = r.x + measure(r, t.substr(r.begin, nx - r.begin), res);
            if (x < (prev + cx) * 0.5f) return std::min(c, last);
            best = nx;
            prev = cx;
            c = nx;
        }
        return std::min(best, last);
    }
    return last;
}

uint32_t TextLayout::caretAt(Vec2 p, UiResources& res) const {
    if (lines.empty()) return 0;
    int line = static_cast<int>(lines.size()) - 1;
    for (size_t i = 0; i < lines.size(); ++i)
        if (p.y < lines[i].y + lines[i].height) {
            line = static_cast<int>(i);
            break;
        }
    return caretOnLine(line, p.x, res);
}

int TextLayout::linkAt(Vec2 p) const {
    for (const TextLine& l : lines) {
        if (p.y < l.y || p.y >= l.y + l.height) continue;
        for (uint32_t k = l.firstRun; k < l.firstRun + l.runCount; ++k) {
            const TextRun& r = runs[k];
            if (r.link >= 0 && p.x >= r.x && p.x < r.x + r.width) return r.link;
        }
    }
    return -1;
}

// ============================================================================ escaping

std::string escapeRichText(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        out += c;
        if (c == '<') out += '<';
    }
    return out;
}

std::string stripRichText(std::string_view source) {
    TextLayoutParams p;
    p.rich = true;
    TextLayout l;
    Parser parser(p, l);
    parser.run(source);
    return l.text;
}

}  // namespace me::ui
