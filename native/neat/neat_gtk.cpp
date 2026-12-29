/*
 * Nife.Neat native Linux backend: GTK 3 controls/layout. Optional embedded
 * <webview>/<webframe> elements use WebKitGTK when available at build time;
 * the Neat UI itself is native GTK and never uses Nife.WebFrame.
 */
#ifndef NEATUI_BUILDING_LIBRARY
#define NEATUI_BUILDING_LIBRARY 1
#endif

#include "neatui.h"
#include "neat_common.h"
#include "neat_doc.h"

#include <gtk/gtk.h>

#if defined(NIFE_NEAT_HAVE_WEBKIT) && NIFE_NEAT_HAVE_WEBKIT
#include <webkit2/webkit2.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>

namespace {

using namespace neatu;

constexpr const char *kWindowCss = "* { padding: 0; margin: 0; }";

struct GtkHost : std::enable_shared_from_this<GtkHost> {
    std::unique_ptr<Document> doc;
    GtkWidget *window = nullptr;
    GtkWidget *rootFixed = nullptr;
    int width = 0;
    int height = 0;
    bool closed = false;
    bool updating = false;
    bool relayouting = false;
    EventQueue events;
    MessageQueue messages;
    std::string startupError;
    std::unordered_map<Node *, GtkWidget *> widgets;
    std::unordered_map<Node *, GtkWidget *> labels;
    std::unordered_map<Node *, GtkWidget *> inputs;
    std::unordered_map<Node *, GtkWidget *> webviews;
    std::unordered_map<Node *, GtkWidget *> scrollFixed;
    std::unordered_map<gpointer, Node *> nodeForWidget;
    std::unordered_map<GtkWidget *, Node *> reloadButton;
    uint64_t eventsQueued = 0;
    uint64_t messagesOut = 0;
    uint64_t messagesIn = 0;
    uint64_t rebuilds = 0;

    ~GtkHost() { destroyWindow(); }

    void destroyWindow() {
        widgets.clear();
        labels.clear();
        inputs.clear();
        webviews.clear();
        scrollFixed.clear();
        nodeForWidget.clear();
        reloadButton.clear();
        if (window) {
            GtkWidget *toDestroy = window;
            window = nullptr;
            rootFixed = nullptr;
            gtk_widget_destroy(toDestroy);
            while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
        }
    }
};

thread_local std::string g_lastStartupError;
std::atomic<uint64_t> g_nextId{1};
thread_local std::unordered_map<uint64_t, std::shared_ptr<GtkHost>> g_hosts;

void setStartupError(const std::string &message) {
    g_lastStartupError = message.substr(0, 1000);
}

std::shared_ptr<GtkHost> lookup(uint64_t id) {
    auto it = g_hosts.find(id);
    return it == g_hosts.end() ? nullptr : it->second;
}

std::string appCss(const Style &s, bool includePadding, bool includePaddingZero = false) {
    std::string css = "* {";
    if (!s.bg.empty()) css += "background-color: " + s.bg + "; background-image: none;";
    else css += "background-color: transparent; background-image: none;";
    if (!s.fg.empty()) css += "color: " + s.fg + ";";
    if (s.border_width > 0) {
        css += "border: " + std::to_string(s.border_width) + "px solid " +
               (s.border_color.empty() ? std::string("#354151") : s.border_color) + ";";
    } else {
        css += "border: none;";
    }
    css += "border-radius: " + std::to_string(std::max(0, s.radius)) + "px;";
    css += "font-size: " + std::to_string(std::max(1, static_cast<int>(s.font_size * 0.75))) + "pt;";
    css += std::string("font-weight: ") + (s.bold ? "bold;" : "normal;");
    if (includePadding) {
        css += "padding: " + std::to_string(s.padding.t) + "px " + std::to_string(s.padding.r) + "px " +
               std::to_string(s.padding.b) + "px " + std::to_string(s.padding.l) + "px;";
    } else if (includePaddingZero) {
        css += "padding: 0;";
    }
    css += "min-width: 0; min-height: 0; }";
    return css;
}

std::string textCss(const Style &s) {
    std::string css = "* {";
    if (!s.fg.empty()) css += "color: " + s.fg + ";";
    css += "font-size: " + std::to_string(std::max(1, static_cast<int>(s.font_size * 0.75))) + "pt;";
    css += std::string("font-weight: ") + (s.bold ? "bold;" : "normal;");
    css += "background-color: transparent; border: none; padding: 0; }";
    return css;
}

void addCss(GtkWidget *widget, const std::string &css) {
    if (!widget || !GTK_IS_WIDGET(widget)) return;
    GtkCssProvider *provider = gtk_css_provider_new();
    GError *error = nullptr;
    gtk_css_provider_load_from_data(provider, css.c_str(), -1, &error);
    if (error) g_error_free(error);
    GtkStyleContext *context = gtk_widget_get_style_context(widget);
    gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

void addTextCss(GtkWidget *widget, const Style &style) {
    addCss(widget, textCss(style));
}

void addBoxCss(GtkWidget *widget, const Style &style, bool includePadding = false, bool paddingZero = false) {
    if (!widget || !GTK_IS_WIDGET(widget)) return;
    GtkCssProvider *provider = gtk_css_provider_new();
    GError *error = nullptr;
    const std::string css = appCss(style, includePadding, paddingZero);
    gtk_css_provider_load_from_data(provider, css.c_str(), -1, &error);
    if (error) g_error_free(error);
    GtkStyleContext *context = gtk_widget_get_style_context(widget);
    gtk_style_context_add_provider(context, GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    gtk_widget_set_opacity(widget, std::clamp(style.opacity, 0, 100) / 100.0);
}

void setPlacement(GtkFixed *fixed, GtkWidget *widget, int x, int y, int w, int h) {
    if (!fixed || !widget) return;
    gtk_widget_set_size_request(widget, std::max(1, w), std::max(1, h));
    gtk_fixed_put(fixed, widget, x, y);
}

void resolvePlacement(GtkHost &host, Node *node, GtkWidget *&fixed, int &originX, int &originY) {
    fixed = host.rootFixed;
    originX = 0;
    originY = 0;
    for (Node *parent = node ? node->parent : nullptr; parent; parent = parent->parent) {
        auto it = host.scrollFixed.find(parent);
        if (it != host.scrollFixed.end()) {
            fixed = GTK_WIDGET(it->second);
            originX = parent->content_x;
            originY = parent->content_y;
            break;
        }
    }
}

void captureNodeState(GtkHost &host) {
    bool previous = host.updating;
    host.updating = true;
    for (auto &[node, widget] : host.widgets) {
        (void)widget;
        auto input = host.inputs.find(node);
        if (node->tag == "input" && input != host.inputs.end() && GTK_IS_ENTRY(input->second)) {
            node->setAttr("value", gtk_entry_get_text(GTK_ENTRY(input->second)));
        } else if (node->tag == "textarea" && input != host.inputs.end() && GTK_IS_TEXT_VIEW(input->second)) {
            GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input->second));
            GtkTextIter start, end;
            gtk_text_buffer_get_bounds(buffer, &start, &end);
            gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
            node->setAttr("value", text ? text : "");
            node->text = text ? text : "";
            g_free(text);
        } else if (node->tag == "checkbox" && input != host.inputs.end() && GTK_IS_TOGGLE_BUTTON(input->second)) {
            node->setAttr("checked", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(input->second)) ? "true" : "false");
        } else if (node->tag == "slider" && input != host.inputs.end() && GTK_IS_RANGE(input->second)) {
            GtkAdjustment *adj = gtk_range_get_adjustment(GTK_RANGE(input->second));
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%.10g", gtk_adjustment_get_value(adj));
            node->setAttr("value", buffer);
        } else if (node->tag == "select" && input != host.inputs.end() && GTK_IS_COMBO_BOX(input->second)) {
            int active = gtk_combo_box_get_active(GTK_COMBO_BOX(input->second));
            if (active >= 0) {
                int index = 0;
                for (auto &child : node->children) {
                    if (child->tag != "option") continue;
                    if (index == active) {
                        node->setAttr("value", child->getAttr("value", child->text));
                        break;
                    }
                    ++index;
                }
            }
        }
    }
    host.updating = previous;
}

[[maybe_unused]] void queueWebviewLoaded(GtkHost &host, Node *node) {
    if (!node || host.closed) return;
    std::string message = "{\"neat\":\"webview\",\"event\":\"loaded\",\"id\":\"" +
                          jsonEscape(node->id) + "\",\"src\":\"" + jsonEscape(node->src) + "\"}";
    host.messages.push(std::move(message));
}

void requestClose(GtkHost &host) {
    if (host.closed) return;
    host.closed = true;
    host.events.push(NEATUI_EVENT_CLOSE_REQUESTED);
    if (host.window) gtk_widget_hide(host.window);
}

bool allowsEvent(const Node *node, const std::string &type) {
    if (node->boolAttr("disabled", false)) return false;
    const std::string events = node->getAttr("events");
    if (!events.empty()) {
        std::string padded = " " + events + " ";
        return padded.find(" " + type + " ") != std::string::npos;
    }
    if (node->tag == "button") return type == "click";
    if (node->tag == "input" || node->tag == "textarea" || node->tag == "slider")
        return type == "input" || type == "change";
    if (node->tag == "checkbox" || node->tag == "select") return type == "change";
    return false;
}

std::string widgetValue(GtkHost &host, Node *node, bool &isBool) {
    isBool = false;
    auto input = host.inputs.find(node);
    if (node->tag == "checkbox" && input != host.inputs.end() && GTK_IS_TOGGLE_BUTTON(input->second)) {
        isBool = true;
        return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(input->second)) ? "true" : "false";
    }
    if (node->tag == "input" && input != host.inputs.end() && GTK_IS_ENTRY(input->second))
        return gtk_entry_get_text(GTK_ENTRY(input->second));
    if (node->tag == "textarea" && input != host.inputs.end() && GTK_IS_TEXT_VIEW(input->second)) {
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(input->second));
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
        std::string result = text ? text : "";
        g_free(text);
        return result;
    }
    if (node->tag == "select" && input != host.inputs.end() && GTK_IS_COMBO_BOX(input->second)) {
        int active = gtk_combo_box_get_active(GTK_COMBO_BOX(input->second));
        int index = 0;
        for (auto &child : node->children) {
            if (child->tag != "option") continue;
            if (index++ == active) return child->getAttr("value", child->text);
        }
        return {};
    }
    if (node->tag == "slider" && input != host.inputs.end() && GTK_IS_RANGE(input->second)) {
        GtkAdjustment *adj = gtk_range_get_adjustment(GTK_RANGE(input->second));
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.10g", gtk_adjustment_get_value(adj));
        return buffer;
    }
    return node->text;
}

void emitNodeEvent(GtkHost &host, Node *node, const std::string &type) {
    if (!node || host.updating || !allowsEvent(node, type)) return;
    bool isBool = false;
    const std::string value = widgetValue(host, node, isBool);
    host.messages.push(eventMessage(type, node->id, node->action, node->name, value, isBool, isBool));
    if (type == "click" && node->action == "close") requestClose(host);
}

void onButtonClicked(GtkButton *button, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->nodeForWidget.find(static_cast<gpointer>(button));
    if (it != host->nodeForWidget.end()) emitNodeEvent(*host, it->second, "click");
}

void onEntryChanged(GtkEditable *editable, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->nodeForWidget.find(static_cast<gpointer>(editable));
    if (it == host->nodeForWidget.end()) return;
    Node *node = it->second;
    if (host->updating) return;
    node->setAttr("value", gtk_entry_get_text(GTK_ENTRY(editable)));
    emitNodeEvent(*host, node, "input");
    emitNodeEvent(*host, node, "change");
}

void onCheckToggled(GtkToggleButton *toggle, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->nodeForWidget.find(static_cast<gpointer>(toggle));
    if (it == host->nodeForWidget.end()) return;
    Node *node = it->second;
    if (host->updating) return;
    node->setAttr("checked", gtk_toggle_button_get_active(toggle) ? "true" : "false");
    emitNodeEvent(*host, node, "change");
}

void onComboChanged(GtkComboBox *combo, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->nodeForWidget.find(static_cast<gpointer>(combo));
    if (it == host->nodeForWidget.end()) return;
    Node *node = it->second;
    if (host->updating) return;
    bool isBool = false;
    std::string value = widgetValue(*host, node, isBool);
    node->setAttr("value", value);
    emitNodeEvent(*host, node, "change");
}

void onScaleChanged(GtkRange *range, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->nodeForWidget.find(static_cast<gpointer>(range));
    if (it == host->nodeForWidget.end()) return;
    Node *node = it->second;
    if (host->updating) return;
    GtkAdjustment *adj = gtk_range_get_adjustment(range);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.10g", gtk_adjustment_get_value(adj));
    node->setAttr("value", buffer);
    emitNodeEvent(*host, node, "input");
    emitNodeEvent(*host, node, "change");
}

void onTextBufferChanged(GtkTextBuffer *buffer, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->nodeForWidget.find(static_cast<gpointer>(buffer));
    if (it == host->nodeForWidget.end()) return;
    Node *node = it->second;
    if (host->updating) return;
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
    node->setAttr("value", text ? text : "");
    node->text = text ? text : "";
    g_free(text);
    emitNodeEvent(*host, node, "input");
    emitNodeEvent(*host, node, "change");
}



void buildUi(GtkHost &host);

#if defined(NIFE_NEAT_HAVE_WEBKIT) && NIFE_NEAT_HAVE_WEBKIT
std::string resolveWebUri(const GtkHost &host, const std::string &src) {
    if (src.empty()) return {};
    const std::string low = toLower(src);
    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0 ||
        low.rfind("data:", 0) == 0 || low.rfind("file://", 0) == 0) return src;
    std::string path = src;
    if (!path.empty() && path[0] != '/')
        path = host.doc->base_dir.empty() ? path : host.doc->base_dir + "/" + path;
    gchar *uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    std::string result = uri ? uri : std::string();
    g_free(uri);
    return result;
}

void onWebviewLoadChanged(WebKitWebView *view, WebKitLoadEvent event, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    if (event != WEBKIT_LOAD_FINISHED) return;
    for (auto &[node, widget] : host->webviews) {
        if (GTK_WIDGET(view) == widget) {
            queueWebviewLoaded(*host, node);
            break;
        }
    }
}

gboolean onWebviewDecidePolicy(WebKitWebView *, WebKitPolicyDecision *decision,
                               WebKitPolicyDecisionType type, gpointer) {
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    return FALSE;
}

gboolean onWebviewPermissionRequest(WebKitWebView *, WebKitPermissionRequest *request, gpointer) {
    webkit_permission_request_deny(request);
    return TRUE;
}

bool sandboxAllows(const Node *node, const char *token) {
    const std::string sandbox = node->sandbox;
    if (sandbox.empty()) return true;
    for (const auto &item : splitClasses(sandbox))
        if (item == token) return true;
    return false;
}

#endif

void onWebviewReload(GtkButton *button, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    auto it = host->reloadButton.find(GTK_WIDGET(button));
    if (it == host->reloadButton.end()) return;
#if defined(NIFE_NEAT_HAVE_WEBKIT) && NIFE_NEAT_HAVE_WEBKIT
    auto view = host->webviews.find(it->second);
    if (view != host->webviews.end() && view->second && WEBKIT_IS_WEB_VIEW(view->second))
        webkit_web_view_reload(WEBKIT_WEB_VIEW(view->second));
#endif
}

GtkWidget *makeLeafWidget(GtkHost &host, Node *node) {
    const Style &style = node->style;
    GtkWidget *root = nullptr;
    const std::string &tag = node->tag;
    if (tag == "text" || tag == "label" || tag == "heading" || tag == "badge") {
        root = gtk_event_box_new();
        addBoxCss(root, style);
        GtkWidget *label = gtk_label_new(node->text.c_str());
        gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_xalign(GTK_LABEL(label), style.text_align == 1 ? 0.5f : style.text_align == 2 ? 1.0f : 0.0f);
        gtk_label_set_yalign(GTK_LABEL(label), 0.0f);
        gtk_widget_set_halign(label, GTK_ALIGN_FILL);
        gtk_widget_set_valign(label, GTK_ALIGN_START);
        addTextCss(label, style);
        gtk_container_add(GTK_CONTAINER(root), label);
        host.labels[node] = label;
        host.nodeForWidget[label] = node;
    } else if (tag == "button") {
        root = gtk_button_new_with_label(node->text.c_str());
        addBoxCss(root, style, false, true);
        gtk_button_set_relief(GTK_BUTTON(root), GTK_RELIEF_NONE);
        gtk_widget_set_sensitive(root, !node->boolAttr("disabled", false));
        g_signal_connect(root, "clicked", G_CALLBACK(onButtonClicked), &host);
        host.nodeForWidget[root] = node;
    } else if (tag == "input") {
        root = gtk_entry_new();
        addBoxCss(root, style, true);
        if (toLower(node->getAttr("type")) == "password")
            gtk_entry_set_visibility(GTK_ENTRY(root), FALSE);
        gtk_entry_set_placeholder_text(GTK_ENTRY(root), node->placeholder.c_str());
        gtk_entry_set_text(GTK_ENTRY(root), node->getAttr("value").c_str());
        gtk_editable_set_editable(GTK_EDITABLE(root), !node->boolAttr("readonly", false));
        gtk_widget_set_sensitive(root, !node->boolAttr("disabled", false));
        g_signal_connect(root, "changed", G_CALLBACK(onEntryChanged), &host);
        host.inputs[node] = root;
        host.nodeForWidget[root] = node;
    } else if (tag == "textarea") {
        root = gtk_scrolled_window_new(nullptr, nullptr);
        addBoxCss(root, style, true);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(root), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        GtkWidget *view = gtk_text_view_new();
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
        std::string text = node->text.empty() ? node->getAttr("value") : node->text;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text.c_str(), -1);
        gtk_widget_set_sensitive(view, !node->boolAttr("disabled", false));
        addTextCss(view, style);
        gtk_container_add(GTK_CONTAINER(root), view);
        GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        host.inputs[node] = view;
        host.nodeForWidget[view] = node;
        host.nodeForWidget[buffer] = node;
        g_signal_connect(buffer, "changed", G_CALLBACK(onTextBufferChanged), &host);
        host.nodeForWidget[root] = node;
    } else if (tag == "checkbox") {
        root = gtk_check_button_new_with_label(node->text.c_str());
        addBoxCss(root, style, false, true);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(root), node->boolAttr("checked", false));
        gtk_widget_set_sensitive(root, !node->boolAttr("disabled", false));
        g_signal_connect(root, "toggled", G_CALLBACK(onCheckToggled), &host);
        host.inputs[node] = root;
        host.nodeForWidget[root] = node;
    } else if (tag == "select") {
        root = gtk_combo_box_text_new();
        addBoxCss(root, style, true);
        int active = -1;
        int index = 0;
        const std::string want = node->getAttr("value");
        for (auto &child : node->children) {
            if (child->tag != "option") continue;
            std::string value = child->getAttr("value", child->text);
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(root), value.c_str(), child->text.c_str());
            if (child->boolAttr("selected", false) || (!want.empty() && value == want)) active = index;
            ++index;
        }
        if (active < 0 && index > 0) active = 0;
        if (active >= 0) gtk_combo_box_set_active(GTK_COMBO_BOX(root), active);
        gtk_widget_set_sensitive(root, !node->boolAttr("disabled", false));
        g_signal_connect(root, "changed", G_CALLBACK(onComboChanged), &host);
        host.inputs[node] = root;
        host.nodeForWidget[root] = node;
    } else if (tag == "slider") {
        double min = 0.0, max = 100.0, step = 1.0, value = 0.0;
        auto parseDouble = [](const std::string &text, double fallback) {
            try { return std::stod(text); } catch (...) { return fallback; }
        };
        min = parseDouble(node->getAttr("min", "0"), 0.0);
        max = parseDouble(node->getAttr("max", "100"), 100.0);
        step = parseDouble(node->getAttr("step", "1"), 1.0);
        value = parseDouble(node->getAttr("value", "0"), min);
        GtkAdjustment *adj = gtk_adjustment_new(value, min, max, step, step * 10.0, 0.0);
        root = gtk_scale_new(GTK_ORIENTATION_HORIZONTAL, adj);
        gtk_scale_set_draw_value(GTK_SCALE(root), FALSE);
        addBoxCss(root, style, false, true);
        g_signal_connect(root, "value-changed", G_CALLBACK(onScaleChanged), &host);
        host.inputs[node] = root;
        host.nodeForWidget[root] = node;
    } else if (tag == "progress") {
        double max = 1.0, value = 0.0;
        try { max = std::max(1.0, std::stod(node->getAttr("max", "100"))); } catch (...) { max = 100.0; }
        try { value = std::stod(node->getAttr("value", "0")); } catch (...) { value = 0.0; }
        root = gtk_progress_bar_new();
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(root), std::clamp(value / max, 0.0, 1.0));
        addBoxCss(root, style, false, true);
        host.nodeForWidget[root] = node;
    } else if (tag == "image") {
        root = gtk_event_box_new();
        addBoxCss(root, style);
        GtkWidget *image = nullptr;
        std::string src = node->src;
        if (!src.empty() && toLower(src).rfind("http", 0) != 0) {
            std::string path = src;
            if (path[0] != '/')
                path = host.doc->base_dir.empty() ? path : host.doc->base_dir + "/" + path;
            GError *error = nullptr;
            int targetW = std::max(1, node->rect.w);
            int targetH = std::max(1, node->rect.h);
            GdkPixbuf *pixbuf = gdk_pixbuf_new_from_file_at_scale(path.c_str(), targetW, targetH, TRUE, &error);
            if (pixbuf) {
                image = gtk_image_new_from_pixbuf(pixbuf);
                g_object_unref(pixbuf);
            } else if (error) {
                g_error_free(error);
            }
        }
        if (!image) image = gtk_label_new(node->getAttr("alt", "image").c_str());
        addTextCss(image, style);
        gtk_container_add(GTK_CONTAINER(root), image);
        host.nodeForWidget[root] = node;
    } else if (tag == "webview") {
        root = gtk_event_box_new();
        addBoxCss(root, style);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        bool showBar = node->boolAttr("toolbar", true) || !node->title.empty();
        if (showBar) {
            GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            GtkWidget *title = gtk_label_new((node->title.empty() ? node->src : node->title).c_str());
            gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
            gtk_widget_set_hexpand(title, TRUE);
            GtkWidget *reload = gtk_button_new_with_label("Reload");
            g_signal_connect(reload, "clicked", G_CALLBACK(onWebviewReload), &host);
            host.reloadButton[reload] = node;
            gtk_box_pack_start(GTK_BOX(bar), title, TRUE, TRUE, 0);
            gtk_box_pack_end(GTK_BOX(bar), reload, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
        }
#if defined(NIFE_NEAT_HAVE_WEBKIT) && NIFE_NEAT_HAVE_WEBKIT
        WebKitWebView *view = WEBKIT_WEB_VIEW(webkit_web_view_new());
        GtkWidget *viewWidget = GTK_WIDGET(view);
        WebKitSettings *settings = webkit_web_view_get_settings(view);
        if (settings) {
            webkit_settings_set_hardware_acceleration_policy(settings, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
            webkit_settings_set_enable_developer_extras(settings, FALSE);
            webkit_settings_set_enable_page_cache(settings, FALSE);
            webkit_settings_set_enable_javascript(settings, sandboxAllows(node, "allow-scripts"));
        }
        gtk_widget_set_vexpand(viewWidget, TRUE);
        g_signal_connect(view, "load-changed", G_CALLBACK(onWebviewLoadChanged), &host);
        g_signal_connect(view, "decide-policy", G_CALLBACK(onWebviewDecidePolicy), &host);
        g_signal_connect(view, "permission-request", G_CALLBACK(onWebviewPermissionRequest), &host);
        gtk_box_pack_start(GTK_BOX(box), viewWidget, TRUE, TRUE, 0);
        host.webviews[node] = viewWidget;
        host.nodeForWidget[viewWidget] = node;
        const std::string uri = resolveWebUri(host, node->src);
        if (!uri.empty()) webkit_web_view_load_uri(view, uri.c_str());
#else
        GtkWidget *placeholder = gtk_label_new("Embedded WebView requires WebKitGTK");
        gtk_box_pack_start(GTK_BOX(box), placeholder, TRUE, TRUE, 0);
#endif
        gtk_container_add(GTK_CONTAINER(root), box);
        host.nodeForWidget[root] = node;
    } else {
        return nullptr;
    }
    host.widgets[node] = root;
    return root;
}

GtkWidget *createContainerWidget(GtkHost &host, Node *node) {
    const Style &style = node->style;
    GtkWidget *widget = nullptr;
    if (style.scroll) {
        GtkWidget *scrolled = gtk_scrolled_window_new(nullptr, nullptr);
        addBoxCss(scrolled, style, true);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        int innerH = std::max(1, node->scroll_height - style.padding.t - style.padding.b - style.border_width * 2);
        int innerW = std::max(1, node->rect.w - style.padding.l - style.padding.r - style.border_width * 2);
        GtkWidget *fixed = gtk_fixed_new();
        gtk_widget_set_size_request(fixed, innerW, innerH);
        gtk_container_add(GTK_CONTAINER(scrolled), fixed);
        host.scrollFixed[node] = fixed;
        widget = scrolled;
    } else {
        widget = gtk_event_box_new();
        addBoxCss(widget, style);
    }
    host.widgets[node] = widget;
    host.nodeForWidget[widget] = node;
    return widget;
}

void buildUi(GtkHost &host) {
    if (host.rootFixed && host.window) {
        gtk_container_remove(GTK_CONTAINER(host.window), host.rootFixed);
        host.rootFixed = nullptr;
        while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
    }
    host.widgets.clear();
    host.labels.clear();
    host.inputs.clear();
    host.webviews.clear();
    host.scrollFixed.clear();
    host.nodeForWidget.clear();
    host.reloadButton.clear();
    host.rootFixed = gtk_fixed_new();
    gtk_widget_set_size_request(host.rootFixed, host.width, host.height);
    gtk_container_add(GTK_CONTAINER(host.window), host.rootFixed);
    auto addContainer = [&](Node *node, auto &&self) -> void {
        if (node->hidden_override || node->style.hidden) return;
        if (node->is_container) {
            int x = 0, y = 0;
            GtkWidget *fixed = nullptr;
            resolvePlacement(host, node, fixed, x, y);
            GtkWidget *widget = createContainerWidget(host, node);
            setPlacement(GTK_FIXED(fixed), widget, node->rect.x - x, node->rect.y - y, node->rect.w, node->rect.h);
        }
        for (auto &child : node->children) self(child.get(), self);
    };
    // Container backgrounds first, then leaves on top. Root gets its own box.
    if (host.doc->root)
        addContainer(host.doc->root.get(), addContainer);
    auto addLeaves = [&](Node *node, auto &&self) -> void {
        if (node->hidden_override || node->style.hidden) return;
        if (!node->is_container) {
            int x = 0, y = 0;
            GtkWidget *fixed = nullptr;
            resolvePlacement(host, node, fixed, x, y);
            GtkWidget *widget = makeLeafWidget(host, node);
            if (widget) setPlacement(GTK_FIXED(fixed), widget, node->rect.x - x, node->rect.y - y, node->rect.w, node->rect.h);
        }
        for (auto &child : node->children) self(child.get(), self);
    };
    if (host.doc->root)
        addLeaves(host.doc->root.get(), addLeaves);
    gtk_widget_show_all(host.window);
}

void relayoutHost(GtkHost &host, int width, int height) {
    if (!host.doc || !host.rootFixed || width <= 0 || height <= 0) return;
    if (host.relayouting) return;
    host.relayouting = true;
    host.width = width;
    host.height = height;
    gtk_widget_set_size_request(host.rootFixed, width, height);
    layoutDocument(*host.doc, width, height);
    for (auto &[node, widget] : host.widgets) {
        if (!widget || !gtk_widget_get_parent(widget)) continue;
        int x = 0, y = 0;
        GtkWidget *fixed = nullptr;
        resolvePlacement(host, node, fixed, x, y);
        if (GTK_IS_FIXED(fixed) && gtk_widget_get_parent(widget) == fixed) {
            gtk_fixed_move(GTK_FIXED(fixed), widget, std::max(0, node->rect.x - x), std::max(0, node->rect.y - y));
            gtk_widget_set_size_request(widget, std::max(1, node->rect.w), std::max(1, node->rect.h));
        }
    }
    for (auto &[node, fixed] : host.scrollFixed) {
        if (!GTK_IS_FIXED(fixed)) continue;
        const Style &style = node->style;
        int innerH = std::max(1, node->scroll_height - style.padding.t - style.padding.b - style.border_width * 2);
        int innerW = std::max(1, node->rect.w - style.padding.l - style.padding.r - style.border_width * 2);
        gtk_widget_set_size_request(fixed, innerW, innerH);
    }
    host.relayouting = false;
}

gboolean onWindowDelete(GtkWidget *, GdkEvent *, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    requestClose(*host);
    return TRUE;
}

void onWindowDestroy(GtkWidget *widget, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    if (host->window == widget) {
        host->window = nullptr;
        host->rootFixed = nullptr;
        requestClose(*host);
    }
}

gboolean onWindowConfigure(GtkWidget *, GdkEvent *event, gpointer data) {
    auto *host = static_cast<GtkHost *>(data);
    if (!host || !event) return FALSE;
    int width = static_cast<int>(event->configure.width);
    int height = static_cast<int>(event->configure.height);
    if (width > 0 && height > 0 && (width != host->width || height != host->height))
        relayoutHost(*host, width, height);
    return FALSE;
}


void applyCommand(GtkHost &host, const HostCommand &command) {
    if (command.kind == "class" || command.kind == "visible") {
        std::vector<Node *> targets;
        auto addTarget = [&](Node *node) {
            if (node && std::find(targets.begin(), targets.end(), node) == targets.end())
                targets.push_back(node);
        };
        if (!command.id.empty()) addTarget(findById(*host.doc, command.id));
        for (const auto &id : command.ids) addTarget(findById(*host.doc, id));
        if (targets.empty()) return;
        captureNodeState(host);
        for (Node *node : targets) {
            if (command.kind == "class") {
                std::vector<std::string> classes = splitClasses(node->getAttr("class"));
                for (const auto &name : command.remove_classes)
                    classes.erase(std::remove(classes.begin(), classes.end(), name), classes.end());
                for (const auto &name : command.add_classes) {
                    if (std::find(classes.begin(), classes.end(), name) == classes.end()) classes.push_back(name);
                }
                std::string joined;
                for (const auto &name : classes) joined += (joined.empty() ? "" : " ") + name;
                node->setAttr("class", joined);
            } else {
                node->has_hidden_override = true;
                node->hidden_override = !command.visible;
            }
        }
        applyStyles(*host.doc);
        layoutDocument(*host.doc, host.width, host.height);
        ++host.rebuilds;
        buildUi(host);
        return;
    }
    Node *node = findById(*host.doc, command.id);
    if (!node) return;
    bool previous = host.updating;
    host.updating = true;
    if (command.kind == "update" && command.has_text) {
        node->text = command.text;
        auto labelIt = host.labels.find(node);
        if (labelIt != host.labels.end() && GTK_IS_LABEL(labelIt->second))
            gtk_label_set_text(GTK_LABEL(labelIt->second), node->text.c_str());
        else if (node->tag == "button" || node->tag == "checkbox") {
            auto widgetIt = host.widgets.find(node);
            if (widgetIt != host.widgets.end() && GTK_IS_BUTTON(widgetIt->second))
                gtk_button_set_label(GTK_BUTTON(widgetIt->second), node->text.c_str());
        }
    } else if (command.kind == "value") {
        if (command.has_value) node->setAttr("value", command.value);
        if (command.has_checked) node->setAttr("checked", command.checked ? "true" : "false");
        if (command.has_disabled) node->setAttr("disabled", command.disabled ? "true" : "false");
        auto inputIt = host.inputs.find(node);
        if (inputIt != host.inputs.end() && inputIt->second) {
            GtkWidget *widget = inputIt->second;
            if (command.has_value) {
                if (GTK_IS_ENTRY(widget)) gtk_entry_set_text(GTK_ENTRY(widget), command.value.c_str());
                else if (GTK_IS_TEXT_VIEW(widget))
                    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget)), command.value.c_str(), -1);
                else if (GTK_IS_COMBO_BOX(widget)) {
                    GtkTreeModel *model = gtk_combo_box_get_model(GTK_COMBO_BOX(widget));
                    for (int index = 0; model && index < gtk_tree_model_iter_n_children(model, nullptr); ++index) {
                        GtkTreeIter iter;
                        if (!gtk_tree_model_iter_nth_child(model, &iter, nullptr, index)) continue;
                        gchar *text = nullptr;
                        gtk_tree_model_get(model, &iter, 0, &text, -1);
                        bool match = text && command.value == text;
                        g_free(text);
                        if (match) { gtk_combo_box_set_active(GTK_COMBO_BOX(widget), index); break; }
                    }
                } else if (GTK_IS_RANGE(widget)) {
                    try { gtk_range_set_value(GTK_RANGE(widget), std::stod(command.value)); } catch (...) {}
                }
            }
            if (command.has_checked && GTK_IS_TOGGLE_BUTTON(widget))
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), command.checked);
            if (command.has_disabled) gtk_widget_set_sensitive(widget, !command.disabled);
        }
        if (command.has_value && node->tag == "progress") {
            auto widgetIt = host.widgets.find(node);
            if (widgetIt != host.widgets.end() && widgetIt->second && GTK_IS_PROGRESS_BAR(widgetIt->second)) {
                double max = 100.0, value = 0.0;
                try { max = std::max(1.0, std::stod(node->getAttr("max", "100"))); } catch (...) { max = 100.0; }
                try { value = std::stod(command.value); } catch (...) { value = 0.0; }
                gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(widgetIt->second), std::clamp(value / max, 0.0, 1.0));
            }
        }
        if (command.has_disabled) {
            auto widgetIt = host.widgets.find(node);
            if (widgetIt != host.widgets.end() && widgetIt->second)
                gtk_widget_set_sensitive(widgetIt->second, !command.disabled);
        }
    } else if (command.kind == "navigate") {
        if (!command.src.empty()) node->setAttr("src", command.src);
#if defined(NIFE_NEAT_HAVE_WEBKIT) && NIFE_NEAT_HAVE_WEBKIT
        auto it = host.webviews.find(node);
        if (it != host.webviews.end() && it->second && GTK_IS_WIDGET(it->second)) {
            const std::string uri = resolveWebUri(host, command.src);
            if (!uri.empty()) webkit_web_view_load_uri(WEBKIT_WEB_VIEW(it->second), uri.c_str());
        }
#endif
    }
    host.updating = previous;
}


void metricsJson(const GtkHost &host, std::string &out) {
    out = "{\"abi_version\":1,\"native\":\"gtk3\",\"nodes\":";
    std::function<int(const Node *)> count = [&](const Node *node) -> int {
        int total = 1;
        for (const auto &child : node->children) total += count(child.get());
        return total;
    };
    out += std::to_string(host.doc && host.doc->root ? count(host.doc->root.get()) : 0);
    out += ",\"rebuilds\":" + std::to_string(host.rebuilds);
    out += ",\"messages_out\":" + std::to_string(host.messagesOut);
    out += ",\"messages_in\":" + std::to_string(host.messagesIn);
    out += "}";
}

} // namespace

extern "C" {

int32_t neatui_abi_version(void) { return static_cast<int32_t>(NEATUI_ABI_VERSION); }

uint64_t neatui_host_create(const char *title, int32_t width, int32_t height,
                            const char *markup_path, const char *css_path) {
    try {
        if (!title || std::strlen(title) > 4096 || width < 1 || height < 1 || width > 16384 ||
            height > 16384 || !markup_path || !*markup_path || std::strlen(markup_path) > 131072 ||
            (css_path && std::strlen(css_path) > 131072))
            throw std::runtime_error("Invalid title, dimensions, or markup path");
        if (!gtk_init_check(nullptr, nullptr))
            throw std::runtime_error("GTK display unavailable (set DISPLAY or WAYLAND_DISPLAY)");
        auto host = std::make_shared<GtkHost>();
        host->width = width;
        host->height = height;
        std::string error;
        host->doc = loadDocument(markup_path, css_path ? css_path : "", error);
        if (!host->doc) throw std::runtime_error(error.empty() ? "Neat document load failed" : error);
        layoutDocument(*host->doc, width, height);
        host->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        if (!host->window) throw std::runtime_error("Failed to create GTK window");
        gtk_window_set_title(GTK_WINDOW(host->window), title);
        gtk_window_set_default_size(GTK_WINDOW(host->window), width, height);
        gtk_style_context_add_class(gtk_widget_get_style_context(host->window), "neat-window");
        addCss(host->window, kWindowCss);
        gtk_window_set_resizable(GTK_WINDOW(host->window), TRUE);
        g_signal_connect(host->window, "delete-event", G_CALLBACK(onWindowDelete), host.get());
        g_signal_connect(host->window, "destroy", G_CALLBACK(onWindowDestroy), host.get());
        g_signal_connect(host->window, "configure-event", G_CALLBACK(onWindowConfigure), host.get());
        buildUi(*host);

        host->events.push(NEATUI_EVENT_LOAD_STARTED, host->doc->markup_path);
        host->events.push(NEATUI_EVENT_LOAD_FINISHED, host->doc->markup_path);
        host->messages.push("{\"neat\":\"ready\",\"version\":1}");

        const uint64_t id = g_nextId++;
        g_hosts.emplace(id, std::move(host));
        g_lastStartupError.clear();
        return id;
    } catch (const std::exception &error) {
        setStartupError(error.what());
    } catch (...) {
        setStartupError("Neat native startup failed");
    }
    return 0;
}

int32_t neatui_host_load(uint64_t id, const char *asset_path) {
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    if (!asset_path) return NEATUI_ERROR_INVALID_ARGUMENT;
    (void)asset_path;
    return NEATUI_OK;
}

int32_t neatui_host_wait(uint64_t id, int32_t timeout_ms) {
    auto host = lookup(id);
    if (!host || timeout_ms < 0) return NEATUI_ERROR_INVALID_ARGUMENT;
    auto start = std::chrono::steady_clock::now();
    auto deadline = start + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (!host->events.empty() || !host->messages.empty()) return 1;
        while (gtk_events_pending()) {
            if (!gtk_main_iteration_do(FALSE)) break;
        }
        if (!host->events.empty() || !host->messages.empty()) return 1;
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return 0;
        auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min<long long>(remaining, 4)));
    }
}

int32_t neatui_poll_event(uint64_t id, void *out, int32_t capacity) {
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    return host->events.poll(out, capacity);
}

int32_t neatui_host_poll_message(uint64_t id, char *out, int32_t capacity) {
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    return host->messages.poll(out, capacity);
}

int32_t neatui_host_send_buffer(uint64_t id, const void *data, int32_t length) {
    auto host = lookup(id);
    if (!host || !data || length <= 0 || length > static_cast<int32_t>(NEATUI_MESSAGE_MAX_SIZE))
        return NEATUI_ERROR_INVALID_ARGUMENT;
    std::string text(static_cast<const char *>(data), static_cast<std::size_t>(length));
    if (text.find('\0') != std::string::npos) return NEATUI_ERROR_INVALID_ARGUMENT;
    HostCommand command;
    if (!parseHostCommand(text, command)) return NEATUI_ERROR_INVALID_ARGUMENT;
    ++host->messagesIn;
    applyCommand(*host, command);
    return NEATUI_OK;
}

int32_t neatui_last_error(uint64_t id, char *out, int32_t capacity) {
    if (id == 0) return writeTextOut(g_lastStartupError, out, capacity);
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    return writeTextOut(host->startupError, out, capacity);
}

int32_t neatui_metrics(uint64_t id, char *out, int32_t capacity) {
    if (id == 0) return NEATUI_ERROR_INVALID_ARGUMENT;
    auto host = lookup(id);
    if (!host) return NEATUI_ERROR_INVALID_ARGUMENT;
    std::string json;
    metricsJson(*host, json);
    return writeTextOut(json, out, capacity);
}

void neatui_host_destroy(uint64_t id) {
    auto it = g_hosts.find(id);
    if (it == g_hosts.end()) return;
    auto host = it->second;
    g_hosts.erase(it);
    host->closed = true;
    host->messages.clear();
    host->destroyWindow();
}

} // extern "C"
