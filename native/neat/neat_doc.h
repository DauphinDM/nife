#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace neatu {

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct Insets {
    int t = 0;
    int r = 0;
    int b = 0;
    int l = 0;
};

struct Style {
    std::string bg;
    std::string fg;
    std::string border_color;
    std::string accent;
    std::string accent_fg;
    std::string detail_fg;
    int border_width = 0;
    int radius = 0;
    Insets padding;
    Insets margin;
    int gap = 12;
    double flex_grow = 0.0;
    double flex_shrink = 0.0;
    bool has_basis = false;
    int basis = 0;
    bool width_set = false;
    int width = 0;
    bool height_set = false;
    int height = 0;
    int min_w = 0;
    int min_h = 0;
    int max_w = -1;
    int max_h = -1;
    double font_size = 14.0;
    bool bold = false;
    int text_align = 0;
    int opacity = 100;
    bool hidden = false;
    bool scroll = false;
    bool stretch = true;
    bool row = false;
    bool flex_direction_set = false;
    int grid_cols = 0;
    bool justify_center = false;
    bool align_center = false;
};

struct SimpleSelector {
    std::string tag;
    std::string id;
    std::vector<std::string> classes;
    bool root_pseudo = false;
};

struct Selector {
    std::vector<SimpleSelector> parts;
    int specificity = 0;
    int order = 0;
};

struct Declaration {
    std::string prop;
    std::string value;
};

struct CssRule {
    std::vector<Selector> selectors;
    std::vector<Declaration> decls;
};

struct Node {
    std::string tag;
    std::string id;
    std::string text;
    std::string placeholder;
    std::string action;
    std::string kind;
    std::string name;
    std::string src;
    std::string title;
    std::string sandbox;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<std::string> classes;
    std::vector<std::unique_ptr<Node>> children;
    Node *parent = nullptr;
    Style style;
    Rect rect;
    int content_x = 0;
    int content_y = 0;
    int scroll_height = 0;
    bool is_container = false;
    bool is_webview = false;
    bool has_hidden_override = false;
    bool hidden_override = false;

    std::string getAttr(std::string_view name, std::string fallback = {}) const;
    bool hasAttr(std::string_view name) const;
    bool boolAttr(std::string_view name, bool fallback = false) const;
    int intAttr(std::string_view name, int fallback = 0) const;
    void setAttr(std::string_view name, std::string value);
    void removeAttr(std::string_view name);
    Node *findById(std::string_view value);
};

struct Document {
    std::unique_ptr<Node> root;
    std::string markup_path;
    std::string css_path;
    std::string base_dir;
    std::string theme;
    std::map<std::string, std::string> vars;
    std::vector<CssRule> rules;
};

// Backends install their real font metrics here; without one, layout falls back
// to an average-glyph estimate. Returns the unwrapped width in pixels.
using TextMeasure = std::function<int(const std::string &text, double font_size, bool bold)>;
// Optionally reports how many lines the backend wraps `text` into at `width`.
using TextLines = std::function<int(const std::string &text, int width, double font_size, bool bold)>;
void setTextMeasure(TextMeasure measure, TextLines lines = {});

// Space between a control's label and its trailing `detail` text.
constexpr int kDetailGap = 12;
// Checkbox indicator size and its distance from the label.
constexpr int kCheckSize = 16;
constexpr int kCheckGap = 10;

std::unique_ptr<Document> loadDocument(const std::string &markup_path,
                                       const std::string &css_path,
                                       std::string &error);
void applyStyles(Document &doc);
void layoutDocument(Document &doc, int width, int height);
Node *findById(Document &doc, std::string_view id);

std::string jsonEscape(std::string_view text);
std::string trim(std::string_view text);
std::string toLower(std::string_view text);

struct HostCommand {
    std::string kind;
    std::string id;
    std::string text;
    std::string value;
    std::string src;
    std::string detail;
    bool has_text = false;
    bool has_detail = false;
    bool has_value = false;
    bool has_checked = false;
    bool has_disabled = false;
    bool has_visible = false;
    bool checked = false;
    bool disabled = false;
    bool visible = true;
    std::vector<std::string> ids;
    std::vector<std::string> add_classes;
    std::vector<std::string> remove_classes;
};

bool parseHostCommand(std::string_view json, HostCommand &out);
std::vector<std::string> splitClasses(std::string_view text);

} // namespace neatu
