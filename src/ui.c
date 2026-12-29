/* ui.c — GTK3 widgets for the Acreetion Login Manager.
 *
 * The look is the dwm-acreetion config.h monochrome palette carried over to
 * GTK: #0a0a0a background, #121212 panel, #1b1b1b box, #2b2b2b border,
 * #8a8a8a accent, #c0c0c0 mint, #ececec bright text, #a3a3a3 muted text,
 * JetBrainsMono Nerd Font, a top bar with right-edge power buttons, and a
 * rounded card with a 2px accent border (same as the rofi themes). */
#include "acreetion.h"

#include <string.h>
#include <time.h>

static gboolean clock_tick(gpointer user_data);
static gboolean on_power_confirm_response(GtkDialog *dialog, gint response_id, gpointer user_data);
static void on_power_clicked(GtkButton *button, gpointer user_data);
static void on_login_clicked(GtkButton *button, gpointer user_data);
static void on_password_activate(GtkEntry *entry, gpointer user_data);
static gboolean on_password_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data);
static gboolean on_window_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data);
static void on_user_row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer user_data);
static void on_session_changed(GtkComboBox *combo, gpointer user_data);

static void add_class(GtkWidget *widget, const char *name)
{
    gtk_style_context_add_class(gtk_widget_get_style_context(widget), name);
}

/* why: without a window manager (Xvfb preview) CSS cannot paint a gradient
 * behind the window, and a configured wallpaper has to be cover-scaled by
 * hand. One cairo pass handles both: flat #0a0a0a, a #8a8a8a glow matching
 * the dwm accent, or the wallpaper dimmed so the card stays readable. */
static gboolean draw_background(GtkWidget *widget, cairo_t *cr, gpointer user_data)
{
    AcreetionApp *app = user_data;
    int width = gtk_widget_get_allocated_width(widget);
    int height = gtk_widget_get_allocated_height(widget);
    if (width <= 0 || height <= 0)
        return FALSE;

    cairo_set_source_rgb(cr, 0x0a / 255.0, 0x0a / 255.0, 0x0a / 255.0);
    cairo_paint(cr);

    if (app->background_pixbuf) {
        int iw = gdk_pixbuf_get_width(app->background_pixbuf);
        int ih = gdk_pixbuf_get_height(app->background_pixbuf);
        if (iw > 0 && ih > 0) {
            double scale = MAX((double)width / iw, (double)height / ih);
            double dw = iw * scale;
            double dh = ih * scale;
            double dx = (width - dw) / 2.0;
            double dy = (height - dh) / 2.0;

            cairo_save(cr);
            cairo_translate(cr, dx, dy);
            cairo_scale(cr, scale, scale);
            gdk_cairo_set_source_pixbuf(cr, app->background_pixbuf, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);

            cairo_set_source_rgba(cr, 0x0a / 255.0, 0x0a / 255.0, 0x0a / 255.0, 0.62);
            cairo_paint(cr);
        }
    } else {
        double cx = width / 2.0;
        double cy = height * 0.34;
        double radius = MAX(width, height) * 0.62;
        cairo_pattern_t *pat = cairo_pattern_create_radial(cx, cy, 0, cx, cy, radius);
        cairo_pattern_add_color_stop_rgba(pat, 0.0,
                                          0x8a / 255.0, 0x8a / 255.0, 0x8a / 255.0, 0.16);
        cairo_pattern_add_color_stop_rgba(pat, 1.0,
                                          0x8a / 255.0, 0x8a / 255.0, 0x8a / 255.0, 0.0);
        cairo_set_source(cr, pat);
        cairo_paint(cr);
        cairo_pattern_destroy(pat);
    }

    return FALSE;
}

static gboolean clock_tick(gpointer user_data)
{
    AcreetionApp *app = user_data;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[64];
    strftime(buf, sizeof buf, "%a %d %b  %H:%M", &tm);
    gtk_label_set_text(GTK_LABEL(app->clock_label), buf);
    return G_SOURCE_CONTINUE;
}

static GtkWidget *make_power_button(AcreetionApp *app, AcreetionPowerAction action,
                                    const char *label, const char *tooltip)
{
    GtkWidget *btn = gtk_button_new_with_label(label);
    add_class(btn, "barbtn");
    gtk_button_set_relief(GTK_BUTTON(btn), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(btn, tooltip);
    /* why: can_power comes from LightDM after connect, so buttons start
     * hidden until acreetion_ui_update_power() decides what this seat allows */
    gtk_widget_set_no_show_all(btn, TRUE);
    gtk_widget_hide(btn);
    g_object_set_data(G_OBJECT(btn), "power-action", GINT_TO_POINTER(action + 1));
    g_signal_connect(btn, "clicked", G_CALLBACK(on_power_clicked), app);
    app->power_button[action] = btn;
    return btn;
}

static void power_text(AcreetionPowerAction action, const char **title,
                       const char **text, const char **ok_label)
{
    switch (action) {
    case ACREETION_POWER_SUSPEND:
        *title = "Suspend";
        *text = "Suspend this machine?";
        *ok_label = "Suspend";
        break;
    case ACREETION_POWER_RESTART:
        *title = "Restart";
        *text = "Restart this machine?";
        *ok_label = "Restart";
        break;
    case ACREETION_POWER_SHUTDOWN:
    default:
        *title = "Power off";
        *text = "Power off this machine?";
        *ok_label = "Power off";
        break;
    }
}

static void on_power_clicked(GtkButton *button, gpointer user_data)
{
    AcreetionApp *app = user_data;
    AcreetionPowerAction action =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "power-action")) - 1;
    const char *title, *text, *ok_label;
    power_text(action, &title, &text, &ok_label);

    GtkWidget *dialog = gtk_dialog_new();
    gtk_window_set_title(GTK_WINDOW(dialog), title);
    gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(app->window));
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_decorated(GTK_WINDOW(dialog), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(dialog), FALSE);
    gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER_ON_PARENT);
    add_class(dialog, "confirm-dialog");

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 20);
    gtk_widget_set_margin_bottom(box, 8);

    GtkWidget *title_label = gtk_label_new(title);
    add_class(title_label, "confirm-title");
    gtk_label_set_xalign(GTK_LABEL(title_label), 0.0f);
    gtk_box_pack_start(GTK_BOX(box), title_label, FALSE, FALSE, 0);

    GtkWidget *text_label = gtk_label_new(text);
    add_class(text_label, "confirm-text");
    gtk_label_set_xalign(GTK_LABEL(text_label), 0.0f);
    gtk_label_set_line_wrap(GTK_LABEL(text_label), TRUE);
    gtk_box_pack_start(GTK_BOX(box), text_label, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(content), box);

    GtkWidget *no = gtk_dialog_add_button(GTK_DIALOG(dialog), "No", GTK_RESPONSE_CANCEL);
    GtkWidget *yes = gtk_dialog_add_button(GTK_DIALOG(dialog), ok_label, GTK_RESPONSE_OK);
    add_class(yes, "destructive");
    gtk_widget_set_margin_start(no, 8);
    gtk_widget_set_margin_bottom(no, 8);
    gtk_widget_set_margin_bottom(yes, 8);
    gtk_widget_set_margin_end(yes, 8);

    /* why: same rule as scripts/session-btn.sh — a stray Enter must cancel,
     * so No is the default response and takes focus */
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
    g_object_set_data(G_OBJECT(dialog), "power-action", GINT_TO_POINTER(action + 1));
    g_signal_connect(dialog, "response", G_CALLBACK(on_power_confirm_response), app);

    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(no);
}

static gboolean on_power_confirm_response(GtkDialog *dialog, gint response_id, gpointer user_data)
{
    AcreetionApp *app = user_data;
    AcreetionPowerAction action =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(dialog), "power-action")) - 1;
    gtk_widget_destroy(GTK_WIDGET(dialog));
    if (response_id != GTK_RESPONSE_OK)
        return FALSE;

    if (app->backend->power) {
        GError *error = NULL;
        if (!app->backend->power(app, action, &error)) {
            acreetion_ui_show_message(app,
                error ? error->message : "Power action failed.", TRUE);
            g_clear_error(&error);
        }
    }
    return FALSE;
}

static void on_login_clicked(GtkButton *button, gpointer user_data)
{
    (void)button;
    AcreetionApp *app = user_data;
    if (app->busy || !app->current_user)
        return;

    const char *password = gtk_entry_get_text(GTK_ENTRY(app->password_entry));
    if (!app->authenticated && (!password || !*password)) {
        acreetion_ui_show_message(app, "Enter your password.", TRUE);
        acreetion_ui_focus_password(app);
        return;
    }

    /* why: show-prompt usually lands before the user can submit, but if they
     * hit Enter early re-arm auth so respond() has a prompt to answer */
    if (!app->in_auth && !app->authenticated && app->backend->authenticate)
        app->backend->authenticate(app, app->current_user);

    char *copy = g_strdup(password);
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
    gtk_widget_hide(app->caps_label);
    if (app->backend->respond)
        app->backend->respond(app, copy);
    g_free(copy);
}

static void on_password_activate(GtkEntry *entry, gpointer user_data)
{
    (void)entry;
    on_login_clicked(NULL, user_data);
}

static gboolean on_password_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
    (void)widget;
    (void)event;
    AcreetionApp *app = user_data;
    GdkKeymap *keymap = gdk_keymap_get_for_display(gdk_display_get_default());
    gboolean caps = keymap && gdk_keymap_get_caps_lock_state(keymap);
    if (caps)
        gtk_widget_show(app->caps_label);
    else
        gtk_widget_hide(app->caps_label);
    return FALSE; /* the entry still needs the keystroke */
}

static gboolean on_window_key_press(GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
    (void)widget;
    AcreetionApp *app = user_data;
    if (event->keyval != GDK_KEY_Escape)
        return FALSE;
    if (app->busy)
        return FALSE;
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
    acreetion_ui_clear_message(app);
    gtk_widget_hide(app->caps_label);
    acreetion_ui_focus_password(app);
    return TRUE;
}

static void on_user_row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer user_data)
{
    (void)box;
    AcreetionApp *app = user_data;
    if (app->syncing_users || !row || app->busy)
        return;
    const char *username = g_object_get_data(G_OBJECT(row), "username");
    if (!username || g_strcmp0(username, app->current_user) == 0)
        return;
    acreetion_ui_select_user(app, username);
}

static void on_session_changed(GtkComboBox *combo, gpointer user_data)
{
    AcreetionApp *app = user_data;
    if (app->syncing_sessions)
        return;
    const char *id = gtk_combo_box_get_active_id(combo);
    if (id && *id) {
        g_free(app->current_session);
        app->current_session = g_strdup(id);
    }
}

static gboolean session_exists(AcreetionApp *app, const char *key)
{
    if (!app->sessions || !key)
        return FALSE;
    for (guint i = 0; i < app->sessions->len; i++) {
        AcreetionSession *s = g_ptr_array_index(app->sessions, i);
        if (g_strcmp0(s->key, key) == 0)
            return TRUE;
    }
    return FALSE;
}

void acreetion_ui_build(AcreetionApp *app)
{
    GtkWidget *window = gtk_application_window_new(app->gtk_app);
    app->window = window;
    gtk_window_set_title(GTK_WINDOW(window), "AcreetionOS Login");
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(window), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(window), TRUE);
    add_class(window, "acreetion-greeter");

    /* why: neither LightDM's greeter session nor Xvfb runs a window manager,
     * so gtk_window_fullscreen is a hint nobody honors. Size the window to the
     * primary monitor ourselves; on a single-monitor box that is the screen. */
    GdkDisplay *display = gdk_display_get_default();
    GdkMonitor *monitor = display ? gdk_display_get_primary_monitor(display) : NULL;
    if (display && !monitor)
        monitor = gdk_display_get_monitor(display, 0);
    if (monitor) {
        GdkRectangle geo;
        gdk_monitor_get_geometry(monitor, &geo);
        gtk_window_set_default_size(GTK_WINDOW(window), geo.width, geo.height);
        gtk_window_move(GTK_WINDOW(window), geo.x, geo.y);
    } else {
        gtk_window_set_default_size(GTK_WINDOW(window), 1280, 800);
    }

    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(window), overlay);

    app->bg_area = gtk_drawing_area_new();
    add_class(app->bg_area, "acreetion-bg");
    gtk_widget_set_hexpand(app->bg_area, TRUE);
    gtk_widget_set_vexpand(app->bg_area, TRUE);
    g_signal_connect(app->bg_area, "draw", G_CALLBACK(draw_background), app);
    gtk_container_add(GTK_CONTAINER(overlay), app->bg_area);

    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(layout, TRUE);
    gtk_widget_set_vexpand(layout, TRUE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), layout);

    /* --- top bar: dwm panel, brand on the left, clock + power buttons right --- */
    GtkWidget *topbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    add_class(topbar, "topbar");

    GtkWidget *brand = gtk_label_new("◈  AcreetionOS");
    add_class(brand, "brand");
    gtk_widget_set_margin_start(brand, 10);
    gtk_widget_set_margin_end(brand, 4);
    gtk_box_pack_start(GTK_BOX(topbar), brand, FALSE, FALSE, 0);

    GtkWidget *tag = gtk_label_new("login");
    add_class(tag, "tag");
    gtk_box_pack_start(GTK_BOX(topbar), tag, FALSE, FALSE, 0);

    GtkWidget *spacer = gtk_label_new(NULL);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_pack_start(GTK_BOX(topbar), spacer, TRUE, TRUE, 0);

    app->clock_label = gtk_label_new("");
    add_class(app->clock_label, "clock");
    gtk_box_pack_start(GTK_BOX(topbar), app->clock_label, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(topbar),
        make_power_button(app, ACREETION_POWER_SUSPEND, " Suspend",
                          "Suspend this machine"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topbar),
        make_power_button(app, ACREETION_POWER_RESTART, " Restart",
                          "Restart this machine"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topbar),
        make_power_button(app, ACREETION_POWER_SHUTDOWN, " Power off",
                          "Power off this machine"), FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(layout), topbar, FALSE, FALSE, 0);

    /* why: everything interactive lives in this one full-size overlay child.
     * A second overlay child for the card would sit above the top bar's
     * input window and swallow clicks meant for the power buttons. */
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(content, TRUE);
    gtk_widget_set_vexpand(content, TRUE);
    gtk_box_pack_start(GTK_BOX(layout), content, TRUE, TRUE, 0);

    /* --- centered login card --- */
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    add_class(card, "card");
    gtk_widget_set_size_request(card, 420, -1);
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(card, 24);
    gtk_widget_set_margin_bottom(card, 24);
    gtk_box_pack_start(GTK_BOX(content), card, TRUE, TRUE, 0);

    /* logo or wordmark */
    GtkWidget *logo_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    app->logo_label = gtk_label_new("◈  AcreetionOS");
    add_class(app->logo_label, "wordmark");
    gtk_widget_set_halign(app->logo_label, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(logo_box), app->logo_label, FALSE, FALSE, 0);

    if (app->logo_path) {
        GError *error = NULL;
        GdkPixbuf *pix = gdk_pixbuf_new_from_file_at_scale(app->logo_path, 220, 90, TRUE, &error);
        if (pix) {
            /* why: a logo is part of the display too — keep it grayscale */
            GdkPixbuf *gray = acreetion_gray_pixbuf(pix);
            g_object_unref(pix);
            app->logo_image = gtk_image_new_from_pixbuf(gray);
            gtk_widget_set_halign(app->logo_image, GTK_ALIGN_CENTER);
            gtk_box_pack_start(GTK_BOX(logo_box), app->logo_image, FALSE, FALSE, 0);
            gtk_widget_set_no_show_all(app->logo_label, TRUE);
            gtk_widget_hide(app->logo_label);
            g_object_unref(gray);
        } else {
            g_warning("acreetion-login-manager: could not load logo %s: %s",
                      app->logo_path, error ? error->message : "unknown");
            g_clear_error(&error);
        }
    }

    GtkWidget *subtitle = gtk_label_new("Login Manager");
    add_class(subtitle, "subtitle");
    gtk_widget_set_halign(subtitle, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(subtitle, 4);
    gtk_box_pack_start(GTK_BOX(logo_box), subtitle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), logo_box, FALSE, FALSE, 0);

    /* user list (one row per LightDM user) */
    app->user_list = gtk_list_box_new();
    add_class(app->user_list, "users");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(app->user_list), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(app->user_list), TRUE);
    g_signal_connect(app->user_list, "row-selected", G_CALLBACK(on_user_row_selected), app);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 216);
    gtk_container_add(GTK_CONTAINER(scroll), app->user_list);
    gtk_box_pack_start(GTK_BOX(card), scroll, FALSE, FALSE, 0);

    /* why: GTK3 hides the placeholder while the entry is focused, and a login
     * field is always focused — so label the field like Session is labelled. */
    GtkWidget *password_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *password_label = gtk_label_new("Password");
    add_class(password_label, "field-label");
    gtk_label_set_xalign(GTK_LABEL(password_label), 0.0f);
    gtk_box_pack_start(GTK_BOX(password_box), password_label, FALSE, FALSE, 0);

    app->password_entry = gtk_entry_new();
    add_class(app->password_entry, "password");
    gtk_entry_set_visibility(GTK_ENTRY(app->password_entry), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(app->password_entry), GTK_INPUT_PURPOSE_PASSWORD);
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->password_entry), "Password");
    gtk_entry_set_alignment(GTK_ENTRY(app->password_entry), 0.0f);
    g_signal_connect(app->password_entry, "activate", G_CALLBACK(on_password_activate), app);
    g_signal_connect(app->password_entry, "key-press-event",
                     G_CALLBACK(on_password_key_press), app);
    gtk_box_pack_start(GTK_BOX(password_box), app->password_entry, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), password_box, FALSE, FALSE, 0);

    app->caps_label = gtk_label_new("Caps Lock is on");
    add_class(app->caps_label, "caps");
    gtk_label_set_xalign(GTK_LABEL(app->caps_label), 0.0f);
    gtk_widget_set_no_show_all(app->caps_label, TRUE);
    gtk_widget_hide(app->caps_label);
    gtk_box_pack_start(GTK_BOX(card), app->caps_label, FALSE, FALSE, 0);

    app->message_label = gtk_label_new("");
    add_class(app->message_label, "message");
    gtk_label_set_line_wrap(GTK_LABEL(app->message_label), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(app->message_label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(app->message_label), 42);
    gtk_label_set_xalign(GTK_LABEL(app->message_label), 0.0f);
    gtk_widget_set_no_show_all(app->message_label, TRUE);
    gtk_widget_hide(app->message_label);
    gtk_box_pack_start(GTK_BOX(card), app->message_label, FALSE, FALSE, 0);

    GtkWidget *session_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *session_label = gtk_label_new("Session");
    add_class(session_label, "field-label");
    gtk_box_pack_start(GTK_BOX(session_row), session_label, FALSE, FALSE, 0);

    app->session_combo = gtk_combo_box_text_new();
    add_class(app->session_combo, "session");
    gtk_widget_set_hexpand(app->session_combo, TRUE);
    g_signal_connect(app->session_combo, "changed", G_CALLBACK(on_session_changed), app);
    gtk_box_pack_start(GTK_BOX(session_row), app->session_combo, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(card), session_row, FALSE, FALSE, 0);

    app->login_button = gtk_button_new_with_label("Log in");
    add_class(app->login_button, "login");
    gtk_widget_set_can_default(app->login_button, TRUE);
    g_signal_connect(app->login_button, "clicked", G_CALLBACK(on_login_clicked), app);
    gtk_box_pack_start(GTK_BOX(card), app->login_button, FALSE, FALSE, 0);

    GtkWidget *hint = gtk_label_new("Enter  log in   ·   Esc  clear");
    add_class(hint, "hint");
    gtk_widget_set_halign(hint, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(card), hint, FALSE, FALSE, 0);

    g_signal_connect(window, "key-press-event", G_CALLBACK(on_window_key_press), app);

    clock_tick(app);
    app->clock_timer = g_timeout_add_seconds(1, clock_tick, app);
}

void acreetion_ui_sync_users(AcreetionApp *app)
{
    app->syncing_users = TRUE;

    GList *children = gtk_container_get_children(GTK_CONTAINER(app->user_list));
    for (GList *l = children; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);

    if (!app->users || app->users->len == 0) {
        GtkWidget *row = gtk_list_box_row_new();
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
        gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
        GtkWidget *label = gtk_label_new("No users available");
        add_class(label, "user-sub");
        gtk_widget_set_margin_top(label, 8);
        gtk_widget_set_margin_bottom(label, 8);
        gtk_container_add(GTK_CONTAINER(row), label);
        gtk_container_add(GTK_CONTAINER(app->user_list), row);
        gtk_widget_show_all(row);
        app->syncing_users = FALSE;
        return;
    }

    GtkListBoxRow *selected_row = NULL;
    for (guint i = 0; i < app->users->len; i++) {
        AcreetionUser *u = g_ptr_array_index(app->users, i);
        GtkWidget *row = gtk_list_box_row_new();
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
        g_object_set_data_full(G_OBJECT(row), "username", g_strdup(u->username), g_free);

        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

        char initial[2] = { '?', 0 };
        if (u->username && u->username[0]) {
            initial[0] = g_ascii_toupper(u->username[0]);
            initial[1] = 0;
        }
        GtkWidget *avatar = gtk_label_new(initial);
        add_class(avatar, "avatar");
        gtk_widget_set_size_request(avatar, 36, 36);
        gtk_widget_set_valign(avatar, GTK_ALIGN_CENTER);

        GtkWidget *text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(text, TRUE);

        const char *display = (u->display_name && *u->display_name) ? u->display_name : u->username;
        GtkWidget *name = gtk_label_new(display);
        add_class(name, "user-name");
        gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
        gtk_box_pack_start(GTK_BOX(text), name, FALSE, FALSE, 0);

        /* why: skip the @username line when it would just repeat the name */
        if (g_strcmp0(display, u->username) != 0) {
            GtkWidget *sub = gtk_label_new(u->username);
            add_class(sub, "user-sub");
            gtk_label_set_xalign(GTK_LABEL(sub), 0.0f);
            gtk_box_pack_start(GTK_BOX(text), sub, FALSE, FALSE, 0);
        }
        gtk_box_pack_start(GTK_BOX(box), avatar, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box), text, TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(row), box);

        gtk_container_add(GTK_CONTAINER(app->user_list), row);
        gtk_widget_show_all(row);

        if (g_strcmp0(u->username, app->current_user) == 0)
            selected_row = GTK_LIST_BOX_ROW(row);
    }

    if (selected_row)
        gtk_list_box_select_row(GTK_LIST_BOX(app->user_list), selected_row);

    app->syncing_users = FALSE;
}

void acreetion_ui_sync_sessions(AcreetionApp *app)
{
    app->syncing_sessions = TRUE;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(app->session_combo));

    if (app->sessions) {
        for (guint i = 0; i < app->sessions->len; i++) {
            AcreetionSession *s = g_ptr_array_index(app->sessions, i);
            const char *label = (s->name && *s->name) ? s->name : s->key;
            gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app->session_combo), s->key, label);
        }

        /* why: last-used session from LightDM wins; otherwise land on
         * dwm-acreetion because that is the session this theme belongs to */
        const char *chosen = NULL;
        if (app->current_session && session_exists(app, app->current_session))
            chosen = app->current_session;
        else if (session_exists(app, ACREETION_DEFAULT_SESSION))
            chosen = ACREETION_DEFAULT_SESSION;
        else if (app->sessions->len > 0) {
            AcreetionSession *first = g_ptr_array_index(app->sessions, 0);
            chosen = first->key;
        }

        if (chosen) {
            gtk_combo_box_set_active_id(GTK_COMBO_BOX(app->session_combo), chosen);
            if (g_strcmp0(chosen, app->current_session) != 0) {
                g_free(app->current_session);
                app->current_session = g_strdup(chosen);
            }
        }
    }

    app->syncing_sessions = FALSE;
}

void acreetion_ui_update_power(AcreetionApp *app)
{
    for (int i = 0; i < 3; i++) {
        GtkWidget *btn = app->power_button[i];
        if (!btn)
            continue;
        gboolean can = app->backend && app->backend->can_power &&
                       app->backend->can_power(app, (AcreetionPowerAction)i);
        gtk_widget_set_sensitive(btn, can);
        if (can)
            gtk_widget_show(btn);
        else
            gtk_widget_hide(btn);
    }
}

void acreetion_ui_select_user(AcreetionApp *app, const char *username)
{
    if (!username || g_strcmp0(username, app->current_user) == 0)
        return;

    g_free(app->current_user);
    app->current_user = g_strdup(username);
    app->in_auth = FALSE;
    app->authenticated = FALSE;

    acreetion_ui_clear_message(app);
    gtk_widget_hide(app->caps_label);
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");

    if (app->backend->cancel)
        app->backend->cancel(app);
    if (app->backend->authenticate)
        app->backend->authenticate(app, username);
    acreetion_ui_focus_password(app);
}

void acreetion_ui_show_prompt(AcreetionApp *app, const char *text, gboolean secret)
{
    app->in_auth = TRUE;
    app->prompt_secret = secret;
    gtk_entry_set_visibility(GTK_ENTRY(app->password_entry), !secret);
    if (text && *text)
        gtk_entry_set_placeholder_text(GTK_ENTRY(app->password_entry), text);
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
    acreetion_ui_focus_password(app);
}

void acreetion_ui_show_message(AcreetionApp *app, const char *text, gboolean error)
{
    if (!text || !*text) {
        acreetion_ui_clear_message(app);
        return;
    }
    GtkStyleContext *ctx = gtk_widget_get_style_context(app->message_label);
    if (error)
        gtk_style_context_add_class(ctx, "error");
    else
        gtk_style_context_remove_class(ctx, "error");
    gtk_label_set_text(GTK_LABEL(app->message_label), text);
    gtk_widget_show(app->message_label);
}

void acreetion_ui_clear_message(AcreetionApp *app)
{
    gtk_label_set_text(GTK_LABEL(app->message_label), "");
    gtk_style_context_remove_class(gtk_widget_get_style_context(app->message_label), "error");
    gtk_widget_hide(app->message_label);
}

void acreetion_ui_auth_complete(AcreetionApp *app, gboolean ok)
{
    app->in_auth = FALSE;

    if (!ok) {
        app->authenticated = FALSE;
        acreetion_ui_set_busy(app, FALSE);
        if (!gtk_widget_get_visible(app->message_label))
            acreetion_ui_show_message(app, "Invalid password, please try again.", TRUE);
        gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
        if (app->current_user && app->backend->authenticate)
            app->backend->authenticate(app, app->current_user);
        acreetion_ui_focus_password(app);
        return;
    }

    app->authenticated = TRUE;
    const char *session = acreetion_ui_selected_session(app);
    acreetion_ui_clear_message(app);
    acreetion_ui_set_busy(app, TRUE);

    if (app->backend->start_session) {
        GError *error = NULL;
        if (!app->backend->start_session(app, app->current_user, session, &error)) {
            app->authenticated = FALSE;
            acreetion_ui_set_busy(app, FALSE);
            acreetion_ui_show_message(app,
                error ? error->message : "Could not start session.", TRUE);
            g_clear_error(&error);
            if (app->current_user && app->backend->authenticate)
                app->backend->authenticate(app, app->current_user);
            acreetion_ui_focus_password(app);
        }
    }
}

void acreetion_ui_reset(AcreetionApp *app)
{
    app->in_auth = FALSE;
    app->authenticated = FALSE;
    gtk_entry_set_text(GTK_ENTRY(app->password_entry), "");
    acreetion_ui_clear_message(app);
    gtk_widget_hide(app->caps_label);
    acreetion_ui_set_busy(app, FALSE);
    if (app->current_user && app->backend->authenticate)
        app->backend->authenticate(app, app->current_user);
    acreetion_ui_focus_password(app);
}

void acreetion_ui_set_busy(AcreetionApp *app, gboolean busy)
{
    app->busy = busy;
    gtk_widget_set_sensitive(app->password_entry, !busy);
    gtk_widget_set_sensitive(app->user_list, !busy);
    gtk_widget_set_sensitive(app->session_combo, !busy);
    gtk_widget_set_sensitive(app->login_button, !busy);
    gtk_button_set_label(GTK_BUTTON(app->login_button), busy ? "Logging in…" : "Log in");
}

void acreetion_ui_focus_password(AcreetionApp *app)
{
    if (app->password_entry && gtk_widget_get_sensitive(app->password_entry))
        gtk_widget_grab_focus(app->password_entry);
}

const char *acreetion_ui_selected_session(AcreetionApp *app)
{
    const char *id = NULL;
    if (app->session_combo)
        id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app->session_combo));
    if (id && *id)
        return id;
    return app->current_session;
}
