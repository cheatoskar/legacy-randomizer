#include "widgets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "imgui_internal.h"  // FindRenderedTextEnd, CurrentItemFlags
#include "util.h"
#include "../core/timefmt.h"

namespace lr {
namespace ui {

namespace {
UiStyle g_style;

float sc() { return g_style.scale; }

// a themed host (1.10+): its own page card, see-through in Stadium; older hosts: the card surface, nearly opaque
bool hostCards() { return g_style.theme >= 0 && g_style.card.w > 0.0f; }
ImVec4 cardColor() {
    if (hostCards()) return g_style.card;
    ImVec4 s = g_style.surface;
    return ImVec4(s.x, s.y, s.z, 0.96f);
}
} // namespace

void setStyle(const UiStyle& s) { g_style = s; }

// the theme's corners where the host gives them (Stadium square), else the plugin's own
float rad(float fallback) { return g_style.theme >= 0 && g_style.radius >= 0 ? g_style.radius : fallback; }
float pillR(float h) { return g_style.theme >= 0 && g_style.radiusPill >= 0 ? std::fmin(g_style.radiusPill, h * 0.5f) : h * 0.5f; }
const UiStyle& style() { return g_style; }

ImU32 col(const ImVec4& c, float alphaMul) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alphaMul)); }

namespace {
void wrappedTooltip(const char* text) {
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
} // namespace

// ------------------------------------------------------------------ text that fits

std::string ellipsize(const char* text, float maxW, ImFont* font, float size) {
    if (!font) {
        font = ImGui::GetFont();
        if (size <= 0) size = ImGui::GetFontSize();
    }
    if (size <= 0) size = font->FontSize;
    const char* end = ImGui::FindRenderedTextEnd(text);
    if (font->CalcTextSizeA(size, FLT_MAX, 0.0f, text, end).x <= maxW) return std::string(text, end);
    const char* ell = font->FindGlyphNoFallback(0x2026) ? "\xE2\x80\xA6" : "...";
    const float room = maxW - font->CalcTextSizeA(size, FLT_MAX, 0.0f, ell).x;
    const char* fit = text;
    float w = 0;
    for (const char* p = text; p < end;) {
        unsigned int c = 0;
        int n = ImTextCharFromUtf8(&c, p, end);
        if (n <= 0) break;
        float cw = font->CalcTextSizeA(size, FLT_MAX, 0.0f, p, p + n).x;
        if (w + cw > room) break;
        w += cw;
        p += n;
        fit = p;
    }
    std::string s(text, fit);
    // no dangling separator before the ellipsis ("RMC · " -> "RMC…")
    for (;;) {
        if (!s.empty() && (s.back() == ' ' || s.back() == ',')) s.pop_back();
        else if (s.size() >= 2 && s.compare(s.size() - 2, 2, "\xC2\xB7") == 0) s.resize(s.size() - 2);
        else break;
    }
    return s + ell;
}

bool textFit(const char* text, float maxW, const ImVec4* color) {
    if (maxW <= 0) maxW = ImGui::GetContentRegionAvail().x;
    std::string s = ellipsize(text, maxW);
    bool cut = s != std::string(text, ImGui::FindRenderedTextEnd(text));
    if (color) ImGui::TextColored(*color, "%s", s.c_str());
    else ImGui::TextUnformatted(s.c_str());
    if (cut && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) wrappedTooltip(text);
    return cut;
}

float pillWidth(const char* text, bool img) {
    float lh = ImGui::GetTextLineHeight();
    return ImGui::CalcTextSize(text).x + 16 * sc() + (img ? lh + 5 * sc() : 0.0f);
}

void pill(const char* text, const ImVec4& color, bool outline, const char* tip, ImTextureID img) {
    const float lh = ImGui::GetTextLineHeight();
    const float h = lh + 4 * sc(), padX = 8 * sc(), is = img ? lh : 0.0f, ig = img ? 5 * sc() : 0.0f;
    float w = pillWidth(text, img != 0);
    // after SameLine(): to the next line when it doesn't fit; alone on a line: cut the text
    if (ImGui::GetCursorPosX() > ImGui::GetCursorStartPos().x + 1 && ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
    std::string t = text;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (w > avail) {
        t = ellipsize(text, std::max(0.0f, avail - 2 * padX - is - ig));
        w = avail;
    }
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (outline) dl->AddRect(ImVec2(p.x + 0.5f, p.y + 0.5f), ImVec2(p.x + w - 0.5f, p.y + h - 0.5f), col(color, 0.7f), pillR(h), 0, 1.0f * sc());
    else dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), col(color, 0.14f), pillR(h));
    float x = p.x + padX;
    if (img) {
        dl->AddImageRounded(img, ImVec2(x, p.y + 2 * sc()), ImVec2(x + is, p.y + 2 * sc() + is), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, is * 0.18f);
        x += is + ig;
    }
    dl->AddText(ImVec2(x, p.y + (h - lh) * 0.5f), col(color), t.c_str());
    ImGui::Dummy(ImVec2(w, h));
    if (ImGui::IsItemHovered() && (tip || t != text)) wrappedTooltip(tip ? tip : text);
}

void flowNext(float w, float spacing) {
    ImGui::SameLine(0, spacing);
    // Decided as if a scrollbar were there: a wrap makes the page taller, a scrollbar appears and takes width,
    // and without that margin the line flipped between one and two rows every frame ("Run finished", Sunrise).
    if (ImGui::GetContentRegionAvail().x < w + ImGui::GetStyle().ScrollbarSize) ImGui::NewLine();
}

// ------------------------------------------------------------------ cards

void beginCard(const char* title, Icon ic, float width, const char* tip) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, cardColor());
    ImGui::PushStyleColor(ImGuiCol_Border, hostCards() && g_style.line.w > 0.0f ? g_style.line : ImVec4(1, 1, 1, 0.07f));
    // the host's buttons as on its own cards; older hosts: one step lighter than the card, or they vanish
    const bool hostButtons = hostCards() && g_style.button.w > 0.0f;
    ImGui::PushStyleColor(ImGuiCol_Button, hostButtons ? g_style.button : ImVec4(1, 1, 1, 0.07f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hostButtons ? g_style.buttonHover : ImVec4(1, 1, 1, 0.12f));
    // the theme's corners (Stadium square, Exchange rounded); older hosts and Classic: 8 px as before
    const float cardR = g_style.theme == 0 ? 0.0f : 8.0f * sc();
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, cardR);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * sc(), 12.0f * sc()));
    ImGui::BeginChild(title, ImVec2(width, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    // title: a short accent bar, the icon, the name in the title font
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImFont* f = g_style.title ? g_style.title : ImGui::GetFont();
    float h = f->FontSize * 0.8f;
    dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.1f), ImVec2(p.x + 3.0f * sc(), p.y + h * 0.95f), col(g_style.accent), 2.0f);
    drawIcon(dl, ic, ImVec2(p.x + 10 * sc(), p.y + h * 0.08f), h * 0.84f, col(g_style.text2));
    const float tx = p.x + 10 * sc() + h + 6 * sc();
    const float tipS = ImGui::GetTextLineHeight() * 0.8f;
    float room = ImGui::GetContentRegionAvail().x - (tx - p.x) - (tip ? tipS + 8 * sc() : 0.0f);
    std::string shown = title;
    if (g_style.upperLabels)  // Stadium: headings in capitals, like the host's own pages
        for (char& c : shown)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    std::string t = ellipsize(shown.c_str(), room, f, h);
    dl->AddText(f, h, ImVec2(tx, p.y), col(g_style.text), t.c_str());
    if (tip) {
        // (i) after the title: the card's one-line explanation on hover
        float x = tx + f->CalcTextSizeA(h, FLT_MAX, 0.0f, t.c_str()).x + 8 * sc();
        ImVec2 a(x, p.y + (h - tipS) * 0.5f), b(a.x + tipS, a.y + tipS);
        bool hov = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(a.x - 3, a.y - 3), ImVec2(b.x + 3, b.y + 3));
        drawIcon(dl, Icon::Info, a, tipS, col(hov ? g_style.accent : g_style.muted, 0.9f));
        if (hov) wrappedTooltip(tip);
    }
    ImGui::Dummy(ImVec2(0, h + 6 * sc()));
}

void endCard() {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    ImGui::Dummy(ImVec2(0, 4 * sc()));
}

void emptyState(Icon ic, const char* line) {
    float w = ImGui::GetContentRegionAvail().x;
    float is = 34 * sc();
    ImVec2 p = ImGui::GetCursorScreenPos();
    drawIcon(ImGui::GetWindowDrawList(), ic, ImVec2(p.x + (w - is) * 0.5f, p.y + 6 * sc()), is, col(g_style.muted, 0.8f));
    ImGui::Dummy(ImVec2(w, is + 14 * sc()));
    std::string t = ellipsize(line, w);
    float tw = ImGui::CalcTextSize(t.c_str()).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (w - tw) * 0.5f));
    ImGui::TextColored(g_style.muted, "%s", t.c_str());
    ImGui::Dummy(ImVec2(0, 4 * sc()));
}

// ------------------------------------------------------------------ labels, rows

namespace {
float infoTipWidth() { return ImGui::GetTextLineHeight() * 0.8f + ImGui::GetStyle().ItemInnerSpacing.x; }
} // namespace

void fieldLabel(const char* label, const char* tip) {
    ImGui::Dummy(ImVec2(0, 2 * sc()));
    textFit(label, ImGui::GetContentRegionAvail().x - (tip ? infoTipWidth() : 0.0f), &g_style.muted);
    if (tip) infoTip(tip);
}

bool toggle(const char* id, bool* v) {
    const float h = ImGui::GetFrameHeight() * 0.86f, w = h * 1.8f;
    const float lineH = ImGui::GetFrameHeight();
    bool disabled = (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(id, ImVec2(w, lineH));
    if (clicked) *v = !*v;
    // animated knob (TMVS)
    ImGuiStorage* st = ImGui::GetStateStorage();
    ImGuiID key = ImGui::GetItemID();
    float t = st->GetFloat(key, *v ? 1.0f : 0.0f);
    t += ((*v ? 1.0f : 0.0f) - t) * std::min(1.0f, ImGui::GetIO().DeltaTime * 14.0f);
    st->SetFloat(key, t);
    const ImVec4 off(0.25f, 0.26f, 0.31f, 1.0f), on = g_style.accent;
    ImVec4 track(off.x + (on.x - off.x) * t, off.y + (on.y - off.y) * t, off.z + (on.z - off.z) * t, 1.0f);
    float a = ImGui::IsItemHovered() ? 1.0f : 0.85f;
    float y = p.y + (lineH - h) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float tr = pillR(h);
    if (tr < h * 0.5f) {
        // the theme's square switch (Stadium), as the host draws its own: an outlined box with a light knob off, the
        // accent with a dark knob on
        const float k = h - 8.0f * sc(), kx = p.x + 4.0f * sc() + t * (w - h), ky = y + 4.0f * sc();
        const ImVec4 ink = g_style.accentInk.w > 0.0f ? g_style.accentInk : ImVec4(0.02f, 0.07f, 0.05f, 1.0f);
        if (disabled) {
            dl->AddRect(ImVec2(p.x, y), ImVec2(p.x + w, y + h), col(g_style.muted, 0.6f), tr, 0, 1.5f * sc());
            dl->AddRectFilled(ImVec2(kx, ky), ImVec2(kx + k, ky + k), col(g_style.muted, 0.7f), tr);
        } else if (*v) {
            dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + h), col(g_style.accent, a), tr);
            dl->AddRectFilled(ImVec2(kx, ky), ImVec2(kx + k, ky + k), col(ink), tr);
        } else {
            dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + h), ImGui::GetColorU32(ImGuiCol_FrameBg), tr);
            dl->AddRect(ImVec2(p.x, y), ImVec2(p.x + w, y + h), col(g_style.text2, 0.45f), tr, 0, 1.0f * sc());
            dl->AddRectFilled(ImVec2(kx, ky), ImVec2(kx + k, ky + k), col(g_style.text2, 0.9f), tr);
        }
    } else if (disabled) {
        // locked: an outline only and a grey knob, so a locked "on" never looks like a switch you set
        dl->AddRect(ImVec2(p.x, y), ImVec2(p.x + w, y + h), col(g_style.muted, 0.6f), h * 0.5f, 0, 1.5f * sc());
        dl->AddCircleFilled(ImVec2(p.x + h * 0.5f + t * (w - h), y + h * 0.5f), h * 0.5f - 4.0f, col(g_style.muted, 0.7f), 16);
    } else {
        dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + w, y + h), col(track, a), h * 0.5f);
        dl->AddCircleFilled(ImVec2(p.x + h * 0.5f + t * (w - h), y + h * 0.5f), h * 0.5f - 3.0f, IM_COL32(255, 255, 255, 240), 16);
    }
    return clicked;
}

bool switchRow(const char* label, bool* v, const char* tip) {
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    bool disabled = (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0;
    float w = ImGui::GetFrameHeight() * 0.86f * 1.8f;
    // the label gets what the switch leaves (cut with an ellipsis, never under the switch)
    float room = ImGui::GetContentRegionAvail().x - w - ImGui::GetStyle().ItemSpacing.x - (tip ? infoTipWidth() : 0.0f);
    textFit(label, room, disabled ? &g_style.muted : &g_style.text);
    if (tip) infoTip(tip);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - w));
    bool r = toggle("##switch", v);
    ImGui::PopID();
    return r;
}

void infoTip(const char* text) {
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    float s = ImGui::GetTextLineHeight() * 0.8f;
    ImVec2 p = ImGui::GetCursorScreenPos();
    float lh = ImGui::GetTextLineHeight();
    float base = ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset;  // text after AlignTextToFramePadding sits lower
    ImGui::Dummy(ImVec2(s, lh));
    bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);  // explains locked rows too
    drawIcon(ImGui::GetWindowDrawList(), Icon::Info, ImVec2(p.x, p.y + base + (lh - s) * 0.5f), s, col(hov ? g_style.accent : g_style.muted, 0.9f));
    if (hov) wrappedTooltip(text);
}

// ------------------------------------------------------------------ inputs

bool segmented(const char* id, int* value, const char* const* labels, int count, float width, const char* const* tips) {
    ImGui::PushID(id);
    const float h = ImGui::GetFrameHeight();
    const float pad = 12.0f * sc();
    float total = 0;
    std::vector<float> w(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) total += (w[static_cast<size_t>(i)] = ImGui::CalcTextSize(labels[i]).x + pad * 2);
    if (width < 0) width = ImGui::GetContentRegionAvail().x;
    if (width > total) {
        float extra = (width - total) / count;
        for (float& x : w) x += extra;
        total = width;
    } else if (width > 0 && width < total) {
        // too narrow for the labels: equal shares, the labels cut with an ellipsis
        for (float& x : w) x = width / count;
        total = width;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float r = rad(6.0f * sc());
    dl->AddRectFilled(p, ImVec2(p.x + total, p.y + h), ImGui::GetColorU32(ImGuiCol_FrameBg), r);
    bool changed = false;
    float x = p.x;
    for (int i = 0; i < count; ++i) {
        float wi = w[static_cast<size_t>(i)];
        ImGui::SetCursorScreenPos(ImVec2(x, p.y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(wi, h)) && *value != i) {
            *value = i;
            changed = true;
        }
        bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        bool sel = *value == i;
        if (sel) dl->AddRectFilled(ImVec2(x + 2, p.y + 2), ImVec2(x + wi - 2, p.y + h - 2), col(g_style.accent, 0.9f), std::fmax(0.0f, r - 1));
        else if (hov) dl->AddRectFilled(ImVec2(x + 2, p.y + 2), ImVec2(x + wi - 2, p.y + h - 2), IM_COL32(255, 255, 255, 16), std::fmax(0.0f, r - 1));
        std::string lab = ellipsize(labels[i], wi - 10 * sc());
        ImVec2 ts = ImGui::CalcTextSize(lab.c_str());
        dl->AddText(ImVec2(x + (wi - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), sel ? IM_COL32(20, 16, 12, 255) : col(hov ? g_style.text : g_style.text2),
                    lab.c_str());
        if (hov && (tips && tips[i])) wrappedTooltip(tips[i]);
        else if (hov && lab != labels[i]) wrappedTooltip(labels[i]);
        x += wi;
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(total, h));
    ImGui::PopID();
    return changed;
}

bool chip(const char* label, bool on, Icon ic, ImU32 iconColor) {
    ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
    float is = ic == Icon::None ? 0.0f : ts.y * 0.95f;
    float gap = ic == Icon::None ? 0.0f : 6 * sc();
    ImVec2 size(ts.x + is + gap + 22 * sc(), ImGui::GetFrameHeight());
    // wrap to the next line when the chip doesn't fit
    if (ImGui::GetCursorPosX() > ImGui::GetStyle().WindowPadding.x + 1 && ImGui::GetContentRegionAvail().x < size.x) ImGui::NewLine();
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(label, size);
    bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float r = pillR(size.y);
    if (on) dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), col(g_style.accent, 0.9f), r);
    else dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ImGui::GetColorU32(hov ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), r);
    ImU32 ink = on ? IM_COL32(20, 16, 12, 255) : col(hov ? g_style.text : g_style.text2);
    float x = p.x + 11 * sc();
    if (is > 0) {
        drawIcon(dl, ic, ImVec2(x, p.y + (size.y - is) * 0.5f), is, iconColor ? iconColor : ink);
        x += is + gap;
    }
    dl->AddText(ImVec2(x, p.y + (size.y - ts.y) * 0.5f), ink, label, ImGui::FindRenderedTextEnd(label));
    return clicked;
}

bool triState(const char* label, int* v) {
    static const char* const opts[] = {"Any", "Yes", "No"};
    int idx = *v < 0 ? 0 : (*v == 1 ? 1 : 2);
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    float segW = std::min(150 * sc(), ImGui::GetContentRegionAvail().x * 0.55f);
    textFit(label, ImGui::GetContentRegionAvail().x - segW - ImGui::GetStyle().ItemSpacing.x);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - segW));
    bool ch = segmented("tri", &idx, opts, 3, segW);
    ImGui::PopID();
    if (ch) *v = idx == 0 ? -1 : (idx == 1 ? 1 : 0);
    return ch;
}

bool rangeSlider(const char* id, int* loMs, int* hiMs, int maxMs, float width) {
    ImGui::PushID(id);
    const float w = width > 0 ? width : ImGui::GetContentRegionAvail().x;
    const float h = ImGui::GetFrameHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##range", ImVec2(w, h));
    bool active = ImGui::IsItemActive(), hov = ImGui::IsItemHovered();
    // lo 0 = open, hi 0 = open (shown at the right end); typed values beyond the scale show clamped
    int a = std::min(*loMs, maxMs), b = *hiMs > 0 ? std::min(*hiMs, maxMs) : maxMs;
    if (b < a) b = a;
    float knob = h * 0.36f;
    float x0 = p.x + knob, x1 = p.x + w - knob;
    // square-root scale: 0:30 to 2:00 (most maps) get a good part of the track instead of a sliver
    auto toX = [&](int v) { return x0 + (x1 - x0) * std::sqrt(static_cast<float>(v) / static_cast<float>(maxMs)); };
    auto toV = [&](float x) {
        float t = std::clamp((x - x0) / (x1 - x0), 0.0f, 1.0f);
        int v = static_cast<int>(t * t * static_cast<float>(maxMs) + 0.5f);
        return (v + 2500) / 5000 * 5000;  // 5 s steps
    };
    ImGuiStorage* st = ImGui::GetStateStorage();
    ImGuiID dragKey = ImGui::GetID("##which");
    bool changed = false;
    if (ImGui::IsItemActivated()) {
        float mx = ImGui::GetIO().MousePos.x;
        st->SetInt(dragKey, std::fabs(mx - toX(a)) <= std::fabs(mx - toX(b)) && !(a == b && mx > toX(b)) ? 0 : 1);
    }
    if (active) {
        // only the dragged knob's value is written: a typed value on the other side stays as it is
        int v = toV(ImGui::GetIO().MousePos.x);
        if (st->GetInt(dragKey, 0) == 0) {
            v = std::min(v, b);
            if (v != a) {
                a = v;
                *loMs = a;
                changed = true;
            }
        } else {
            v = std::max(v, a);
            if (v != b) {
                b = v;
                *hiMs = b >= maxMs ? 0 : b;
                changed = true;
            }
        }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float cy = p.y + h * 0.5f;
    dl->AddRectFilled(ImVec2(x0, cy - 2 * sc()), ImVec2(x1, cy + 2 * sc()), ImGui::GetColorU32(ImGuiCol_FrameBg), 2 * sc());
    dl->AddRectFilled(ImVec2(toX(a), cy - 2 * sc()), ImVec2(toX(b), cy + 2 * sc()), col(g_style.accent, 0.9f), 2 * sc());
    for (int k = 0; k < 2; ++k) {
        float x = toX(k == 0 ? a : b);
        bool near = hov && std::fabs(ImGui::GetIO().MousePos.x - x) < knob * 1.5f;
        dl->AddCircleFilled(ImVec2(x, cy), knob, near || active ? IM_COL32(255, 255, 255, 255) : IM_COL32(235, 235, 240, 255), 20);
        dl->AddCircle(ImVec2(x, cy), knob, col(g_style.accent), 20, 2.0f * sc());
    }
    ImGui::PopID();
    return changed;
}

bool durationInput(const char* id, int* ms, const char* hint, float width) {
    ImGui::PushID(id);
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID idBad = ImGui::GetID("##bad"), idLast = ImGui::GetID("##last"), idText = ImGui::GetID("##text");
    static std::map<ImGuiID, std::string> texts;  // what is in the field (kept while it is invalid)
    std::string& text = texts[idText];
    bool bad = st->GetBool(idBad, false);
    // the value changed from outside (slider, defaults): show it and forget an invalid entry
    if (st->GetInt(idLast, -1) != *ms) {
        st->SetInt(idLast, *ms);
        text = formatDurationMs(*ms);
        bad = false;
    }
    char buf[32];
    std::snprintf(buf, sizeof buf, "%s", text.c_str());
    if (bad) ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(g_style.bad.x, g_style.bad.y, g_style.bad.z, 0.25f));
    ImGui::SetNextItemWidth(width);
    ImGui::InputTextWithHint("##in", hint, buf, sizeof buf, ImGuiInputTextFlags_CharsNoBlank | ImGuiInputTextFlags_AutoSelectAll);
    if (bad) ImGui::PopStyleColor();
    text = buf;
    bool changed = false;
    if (ImGui::IsItemDeactivated()) {
        int v = 0;
        if (parseDurationMs(text, &v)) {
            bad = false;
            if (v != *ms) {
                *ms = v;
                changed = true;
            }
            st->SetInt(idLast, *ms);
            text = formatDurationMs(*ms);
        } else {
            bad = true;
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(bad ? "Not a time. Use m:ss, m:ss.mmm or h:mm:ss; empty = any." : "m:ss, m:ss.mmm or h:mm:ss; empty = any");
    st->SetBool(idBad, bad);
    ImGui::PopID();
    return changed;
}

bool beginCombo(const char* id, const char* preview) {
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 mn = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();  // the parent's list: still valid once the popup is current
    ImGui::SetNextItemWidth(w);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, rad(6.0f * sc()));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * sc(), ImGui::GetStyle().FramePadding.y));
    const float h = ImGui::GetFrameHeight();
    bool open = ImGui::BeginCombo(id, preview, ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLarge);
    ImGui::PopStyleVar(2);
    // a quiet chevron instead of the arrow box
    float is = h * 0.5f;
    drawIcon(dl, Icon::ChevronDown, ImVec2(mn.x + w - is - 10 * sc(), mn.y + (h - is) * 0.5f), is, col(g_style.text2));
    return open;
}

bool combo(const char* id, int* current, const char* const* items, int count) {
    bool changed = false;
    const char* preview = *current >= 0 && *current < count ? items[*current] : "";
    if (beginCombo(id, preview)) {
        for (int i = 0; i < count; ++i)
            if (ImGui::Selectable(items[i], *current == i)) {
                *current = i;
                changed = true;
            }
        ImGui::EndCombo();
    }
    return changed;
}

bool disclosure(const char* label, bool* open) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    float h = ImGui::GetFrameHeight();
    bool clicked = ImGui::InvisibleButton(label, ImVec2(w, h));
    if (clicked) *open = !*open;
    bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(255, 255, 255, 10), rad(6 * sc()));
    float is = h * 0.5f;
    ImU32 c = col(hov ? g_style.text : g_style.text2);
    drawIcon(dl, *open ? Icon::ChevronDown : Icon::ChevronRight, ImVec2(p.x + 4 * sc(), p.y + (h - is) * 0.5f), is, c);
    dl->AddText(ImVec2(p.x + 4 * sc() + is + 8 * sc(), p.y + (h - ImGui::GetTextLineHeight()) * 0.5f), c, label,
                ImGui::FindRenderedTextEnd(label));
    // a hairline to the right of the label
    float tx = p.x + 4 * sc() + is + 8 * sc() + ImGui::CalcTextSize(label, nullptr, true).x + 10 * sc();
    if (tx < p.x + w) dl->AddLine(ImVec2(tx, p.y + h * 0.5f), ImVec2(p.x + w, p.y + h * 0.5f), IM_COL32(255, 255, 255, 18));
    return clicked;
}

bool bigButton(const char* label, Icon ic, ImVec2 size, bool enabled, const ImVec4* fill) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(label, size) && enabled;
    bool hov = ImGui::IsItemHovered() && enabled;
    bool held = ImGui::IsItemActive() && enabled;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float a = enabled ? (held ? 1.0f : hov ? 0.95f : 0.85f) : 0.3f;
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), col(fill ? *fill : g_style.accent, a), rad(8 * sc()));
    if (g_style.title) ImGui::PushFont(g_style.title);
    float is = ImGui::GetTextLineHeight() * 0.75f, gap = 10 * sc();
    std::string lab = ellipsize(label, size.x - is - gap - 24 * sc());
    ImVec2 ts = ImGui::CalcTextSize(lab.c_str());
    float x = p.x + (size.x - ts.x - is - gap) * 0.5f;
    ImU32 ink = fill ? IM_COL32(255, 255, 255, enabled ? 255 : 160) : IM_COL32(20, 16, 12, enabled ? 255 : 160);
    drawIcon(dl, ic, ImVec2(x, p.y + (size.y - is) * 0.5f), is, ink);
    dl->AddText(ImVec2(x + is + gap, p.y + (size.y - ts.y) * 0.5f), ink, lab.c_str());
    if (g_style.title) ImGui::PopFont();
    return clicked;
}

void textRight(const char* text, float rightX, const ImVec4* c) {
    float w = ImGui::CalcTextSize(text).x;
    ImGui::SameLine(rightX - w);
    if (c) ImGui::TextColored(*c, "%s", text);
    else ImGui::TextUnformatted(text);
}

void medalDot(const ImVec4& c) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = ImGui::GetTextLineHeight();
    float r = h * 0.22f;
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + r + 1, p.y + h * 0.5f), r, ImGui::ColorConvertFloat4ToU32(c), 16);
    ImGui::Dummy(ImVec2(r * 2 + 2, h));
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
}

} // namespace ui
} // namespace lr
