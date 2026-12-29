// Native Neat regression test: drives the real GTK widgets through the C ABI.
// Exits 77 (skip) without a display.
#include "neatui.h"

#include <gtk/gtk.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>

static int failures = 0;
#define CHECK(condition) \
    do { if (!(condition)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #condition); ++failures; } } while (0)

static GtkWidget *find(GtkWidget *widget, const std::function<bool(GtkWidget *)> &match) {
    if (match(widget)) return widget;
    GtkWidget *result = nullptr;
    if (GTK_IS_CONTAINER(widget)) {
        GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
        for (GList *it = children; it && !result; it = it->next) result = find(GTK_WIDGET(it->data), match);
        g_list_free(children);
    }
    return result;
}

static std::string drain(uint64_t host) {
    std::string all, buffer(65537, '\0');
    for (int i = 0; i < 20; ++i) {
        neatui_host_wait(host, 10);
        while (neatui_poll_event(host, buffer.data(), 65537) > 0) {}
        int length = 0;
        while ((length = neatui_host_poll_message(host, buffer.data(), 65537)) > 0) all.append(buffer.data(), length);
    }
    return all;
}

static void send(uint64_t host, const char *json) {
    CHECK(neatui_host_send_buffer(host, json, static_cast<int32_t>(std::strlen(json))) == NEATUI_OK);
}

int main(int argc, char **argv) {
    if (!gtk_init_check(&argc, &argv)) return 77;
    const std::string dir = argc > 1 ? argv[1] : ".";
    std::ofstream(dir + "/neat_native.xml") <<
        "<ui><row class=\"bar\"><text id=\"t\">ab</text><button id=\"b\" disabled=\"true\">Go</button></row>"
        "<input id=\"in\" /><checkbox id=\"c\" checked=\"true\">Pick</checkbox>"
        "<text id=\"h\" class=\"hidden\">late</text></ui>";
    std::ofstream(dir + "/neat_native.css") << ".hidden { display: none; }";
    const uint64_t host = neatui_host_create("neat-native", 600, 400, (dir + "/neat_native.xml").c_str(),
                                             (dir + "/neat_native.css").c_str());
    CHECK(host != 0);
    if (!host) return 1;
    drain(host);
    GList *windows = gtk_window_list_toplevels();
    GtkWidget *window = GTK_WIDGET(windows->data);
    g_list_free(windows);
    GtkWidget *check = find(window, [](GtkWidget *w) { return GTK_IS_CHECK_BUTTON(w); });
    GtkWidget *entry = find(window, [](GtkWidget *w) { return GTK_IS_ENTRY(w); });
    CHECK(check && entry);
    if (!check || !entry) return 1;

    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), FALSE);
    CHECK(drain(host).find("\"value\":false") != std::string::npos);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), TRUE);
    CHECK(drain(host).find("\"value\":true") != std::string::npos);

    // Visibility and class changes keep the same widgets, so focus and text survive.
    gtk_widget_grab_focus(entry);
    gtk_entry_set_text(GTK_ENTRY(entry), "abc");
    send(host, "{\"neat\":\"visible\",\"id\":\"h\",\"visible\":true}");
    send(host, "{\"neat\":\"update\",\"id\":\"t\",\"text\":\"a much longer label\"}");
    drain(host);
    CHECK(find(window, [](GtkWidget *w) { return GTK_IS_ENTRY(w); }) == entry);
    CHECK(gtk_window_get_focus(GTK_WINDOW(window)) == entry);
    GtkWidget *late = find(window, [](GtkWidget *w) {
        return GTK_IS_LABEL(w) && !std::strcmp(gtk_label_get_text(GTK_LABEL(w)), "late");
    });
    CHECK(late && gtk_widget_is_visible(late));

    // Layout follows the window in both directions.
    for (int width : {900, 420}) {
        gtk_window_resize(GTK_WINDOW(window), width, 400);
        drain(host);
        CHECK(gtk_widget_get_allocated_width(entry) == gtk_widget_get_allocated_width(window) - 32);
        CHECK(gtk_widget_get_allocated_width(window) == width);
    }
    neatui_host_destroy(host);
    if (!failures) std::puts("neat native: ok");
    return failures ? 1 : 0;
}
