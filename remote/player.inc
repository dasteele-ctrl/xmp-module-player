/* Included after the tray callbacks so local and remote actions share the GTK
 * main loop, audio backends, playlist selection and volume handling. */
#include "qr/qrcodegen.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/random.h>

#define REMOTE_PORT 48788
static SoupServer *remote_server;
static GtkWidget *remote_button;
static char remote_secret[7], remote_token[65];
static gint64 pair_deadline;
static guint pair_attempts;
static guint playlist_revision = 1;

#include "audio-stream.inc"

static void remote_queue_changed(void)
{
    ++playlist_revision;
}

static gboolean random_hex(char *out, size_t bytes)
{
    const char digits[] = "0123456789abcdef";
    unsigned char data[32];
    if (bytes > sizeof(data) || getrandom(data, bytes, 0) != (ssize_t)bytes)
        return FALSE;
    for (size_t i = 0; i < bytes; ++i) {
        out[2*i] = digits[data[i] >> 4];
        out[2*i+1] = digits[data[i] & 15];
    }
    out[2*bytes] = 0;
    return TRUE;
}

static void remote_json(SoupServerMessage *msg, JsonNode *node)
{
    gchar *body = json_to_string(node, FALSE);
    soup_server_message_set_response(msg, "application/json", SOUP_MEMORY_TAKE, body, strlen(body));
    soup_server_message_set_status(msg, 200, NULL);
    json_node_unref(node);
}

#include "tv-pairing.inc"
#include "music.inc"
static GtkNotebook *remote_notebook;
static GtkWidget *remote_vis_page;

/* Generate identifiers on the player. Only an entry currently in its station
 * catalog can be played, even if a saved list changed after the phone read it. */
static gboolean remote_station(JsonArray *rows, const char *wanted, const char *group,
                               const char *key, const char *name)
{
    if (!key || !*key || !name || !*name) return FALSE;
    g_autofree gchar *identity = g_strconcat(group, "/", key, NULL);
    g_autofree gchar *id = g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
    if (rows) {
        JsonObject *row = json_object_new();
        json_object_set_string_member(row, "id", id);
        json_object_set_string_member(row, "name", name);
        json_object_set_string_member(row, "group", group);
        json_array_add_object_element(rows, row);
    }
    return g_strcmp0(wanted, id) == 0;
}

static gboolean remote_station_catalog(JsonArray *rows, const char *wanted)
{
    for (guint i = 0; i < G_N_ELEMENTS(radio_stations); ++i) {
        if (remote_station(rows, wanted, "Retro", radio_stations[i].url, radio_stations[i].name)) {
            start_radio_station(i);
            return TRUE;
        }
    }
    GtkListStore *stores[] = {saved_stores[0], saved_stores[1], world_store};
    const char *groups[] = {"Favorites", "Custom", "World radio"};
    for (guint i = 0; i < G_N_ELEMENTS(stores); i++) {
        if (!stores[i]) continue;
        GtkTreeModel *model = GTK_TREE_MODEL(stores[i]);
        GtkTreeIter iter;
        for (gboolean more = gtk_tree_model_get_iter_first(model, &iter); more;
             more = gtk_tree_model_iter_next(model, &iter)) {
            g_autofree gchar *uuid = NULL, *name = NULL;
            gtk_tree_model_get(model, &iter, WORLD_UUID, &uuid, WORLD_NAME, &name, -1);
            if (remote_station(rows, wanted, groups[i], uuid, name)) {
                saved_play_iter(model, &iter);
                return TRUE;
            }
        }
    }
    return FALSE;
}

static void remote_request(SoupServer *server, SoupServerMessage *msg,
                           const char *path, GHashTable *query, gpointer data)
{
    (void)server; (void)query; (void)data;
    SoupMessageHeaders *headers = soup_server_message_get_request_headers(msg);
    const char *method = soup_server_message_get_method(msg);
    soup_message_headers_append(soup_server_message_get_response_headers(msg), "Cache-Control", "no-store");
    if (tv_pair_request(msg, path, method, headers))
        return;

    if (!strcmp(path, "/pair") && !strcmp(method, "POST")) {
        if (!remote_secret[0] || pair_attempts >= 5 || g_get_monotonic_time() > pair_deadline) {
            soup_server_message_set_status(msg, 410, NULL);
            return;
        }
        if (g_strcmp0(soup_message_headers_get_one(headers, "X-Pair-Code"), remote_secret)) {
            ++pair_attempts;
            soup_server_message_set_status(msg, 403, NULL);
            return;
        }
        if (!random_hex(remote_token, 32)) {
            soup_server_message_set_status(msg, 500, NULL);
            return;
        }
        remote_secret[0] = 0;
        tv_pairing_reset();
        gtk_button_set_label(GTK_BUTTON(remote_button), "Remote connected");
        JsonNode *reply = json_node_new(JSON_NODE_OBJECT);
        JsonObject *obj = json_object_new();
        json_object_set_string_member(obj, "token", remote_token);
        json_node_take_object(reply, obj);
        remote_json(msg, reply);
        return;
    }
    if (!remote_token[0] || g_strcmp0(soup_message_headers_get_one(headers, "X-Remote-Token"), remote_token)) {
        soup_server_message_set_status(msg, 401, NULL);
        return;
    }
    gboolean get=!strcmp(method,"GET"), post=!strcmp(method,"POST");

    if (get && !strcmp(path, "/audio/pcm")) {
        remote_audio_open(msg);
        return;
    }

    if ((get && !strcmp(path,"/music")) || (post && (!strcmp(path,"/music/add") || !strcmp(path,"/music/folder")))) {
        remote_music(msg,query,post,!strcmp(path,"/music/folder"));
        return;
    }
    if (((get || post) && !strcmp(path,"/vis")) || (post && !strcmp(path,"/vis/fullscreen"))) {
        if (!modulez_visualizer_is_fullscreen()) {
            gtk_widget_show(window);
            gtk_notebook_set_current_page(remote_notebook,gtk_notebook_page_num(remote_notebook,remote_vis_page));
        }
        if (!strcmp(path,"/vis/fullscreen")) {
            const char *on=query?g_hash_table_lookup(query,"on"):NULL;
            if (!on || (strcmp(on,"1") && strcmp(on,"0"))) { soup_server_message_set_status(msg,400,NULL); return; }
            gboolean ok=(*on=='1')==modulez_visualizer_is_fullscreen() || modulez_visualizer_toggle_fullscreen();
            soup_server_message_set_status(msg,ok?204:409,NULL); return;
        }
        const char *group=post && query?g_hash_table_lookup(query,"group"):NULL;
        const char *choice=post && query?g_hash_table_lookup(query,"choice"):NULL;
        if (post && (!group || !choice || !g_utf8_validate(choice,-1,NULL) || strlen(choice)>256 ||
                (strcmp(group,"standard") && strcmp(group,"projectm")))) {
            soup_server_message_set_status(msg,400,NULL); return;
        }
        soup_message_headers_append(soup_server_message_get_response_headers(msg),"X-Fullscreen",modulez_visualizer_is_fullscreen()?"1":"0");
        modulez_visualizer_remote(msg,group,choice);
        return;
    }
    if (!strcmp(path, "/world") && (!strcmp(method, "GET") || !strcmp(method, "POST"))) {
        gboolean start = !strcmp(method, "POST");
        const char *number = query ? g_hash_table_lookup(query, start ? "page" : "generation") : NULL;
        guint64 value;
        if (!number || !g_ascii_string_to_unsigned(number, 10, 0,
                start ? G_MAXUINT / WORLD_LIMIT : G_MAXUINT, &value, NULL)) {
            soup_server_message_set_status(msg, 400, NULL);
            return;
        }
        if (start) {
            const char *keys[] = {"name", "country", "tag"};
            GtkWidget *entries[] = {world_name, world_country, world_tag};
            for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
                const char *field = g_hash_table_lookup(query, keys[i]);
                if (field && (!g_utf8_validate(field, -1, NULL) || strlen(field) > 512)) {
                    soup_server_message_set_status(msg, 400, NULL);
                    return;
                }
            }
            for (guint i = 0; i < G_N_ELEMENTS(keys); ++i) {
                const char *field = g_hash_table_lookup(query, keys[i]);
                gtk_entry_set_text(GTK_ENTRY(entries[i]), field ? field : "");
            }
            world_search_page((guint)value * WORLD_LIMIT);
        } else if (value != world_generation) {
            soup_server_message_set_status(msg, 409, NULL);
            return;
        }
        JsonObject *obj = json_object_new();
        json_object_set_int_member(obj, "generation", world_generation);
        json_object_set_boolean_member(obj, "busy", world_cancel != NULL);
        json_object_set_boolean_member(obj, "next", gtk_widget_get_sensitive(world_next));
        json_object_set_string_member(obj, "status", gtk_label_get_text(GTK_LABEL(world_status)));
        if (!world_cancel) {
            JsonArray *rows = json_array_new();
            GtkTreeModel *model = GTK_TREE_MODEL(world_store);
            GtkTreeIter iter;
            for (gboolean more = gtk_tree_model_get_iter_first(model, &iter); more;
                 more = gtk_tree_model_iter_next(model, &iter)) {
                g_autofree gchar *uuid = NULL, *name = NULL, *country = NULL;
                gtk_tree_model_get(model, &iter, WORLD_UUID, &uuid, WORLD_NAME, &name, WORLD_COUNTRY, &country, -1);
                g_autofree gchar *label = country && *country ? g_strdup_printf("%s · %s", name, country) : g_strdup(name);
                remote_station(rows, NULL, "World radio", uuid, label);
            }
            json_object_set_array_member(obj, "stations", rows);
        }
        JsonNode *reply = json_node_new(JSON_NODE_OBJECT);
        json_node_take_object(reply, obj);
        remote_json(msg, reply);
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/stations")) {
        JsonArray *rows = json_array_new();
        remote_station_catalog(rows, NULL);
        JsonObject *obj = json_object_new();
        json_object_set_array_member(obj, "stations", rows);
        JsonNode *reply = json_node_new(JSON_NODE_OBJECT);
        json_node_take_object(reply, obj);
        remote_json(msg, reply);
        return;
    }
    if (!strcmp(method, "POST") && g_str_has_prefix(path, "/station/")) {
        gboolean found = remote_station_catalog(NULL, path + strlen("/station/"));
        soup_server_message_set_status(msg, found ? 204 : 404, NULL);
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/state")) {
        JsonObject *obj = json_object_new();
        json_object_set_boolean_member(obj,"importing",import_source!=0);
        json_object_set_string_member(obj,"importStatus",import_status?import_status:"");
        json_object_set_string_member(obj, "title", gtk_label_get_text(GTK_LABEL(title_label)));
        json_object_set_string_member(obj, "format", gtk_label_get_text(GTK_LABEL(format_label)));
        json_object_set_boolean_member(obj, "playing", playing);
        json_object_set_boolean_member(obj, "radio", playback_mode == PLAYBACK_RADIO);
        json_object_set_int_member(obj, "volume", master_volume);
        json_object_set_int_member(obj, "revision", playlist_revision);
        JsonNode *reply = json_node_new(JSON_NODE_OBJECT);
        json_node_take_object(reply, obj);
        remote_json(msg, reply);
        return;
    }
    if (!strcmp(method, "GET") && !strcmp(path, "/playlist")) {
        GtkTreeModel *model = GTK_TREE_MODEL(playlist_store);
        GtkTreeIter iter;
        const char *start=query ? g_hash_table_lookup(query,"offset") : NULL;
        guint64 offset=0;
        if (start && !g_ascii_string_to_unsigned(start,10,0,G_MAXINT,&offset,NULL)) {
            soup_server_message_set_status(msg,400,NULL); return;
        }
        guint total=gtk_tree_model_iter_n_children(model,NULL);
        if (offset>=total) offset=0;
        JsonArray *rows = json_array_new();
        for (gboolean more=gtk_tree_model_iter_nth_child(model,&iter,NULL,(gint)offset);
             more && (!start || json_array_get_length(rows)<150);
             more=gtk_tree_model_iter_next(model,&iter)) {
            g_autofree gchar *label=NULL;
            gtk_tree_model_get(model,&iter,0,&label,-1);
            g_autofree gchar *valid=g_utf8_make_valid(label ? label : "",-1);
            json_array_add_string_element(rows,valid);
        }
        JsonObject *obj=json_object_new();
        json_object_set_int_member(obj,"offset",offset);
        json_object_set_int_member(obj,"total",total);
        json_object_set_array_member(obj, "tracks", rows);
        json_object_set_int_member(obj, "revision", playlist_revision);
        JsonNode *reply = json_node_new(JSON_NODE_OBJECT);
        json_node_take_object(reply, obj);
        remote_json(msg, reply);
        return;
    }
    if (strcmp(method, "POST")) {
        soup_server_message_set_status(msg, 405, NULL);
        return;
    }
    if (!strcmp(path,"/queue/remove") || !strcmp(path,"/queue/clear")) {
        gchar revision[16];
        g_snprintf(revision,sizeof(revision),"%u",playlist_revision);
        if (import_source || g_strcmp0(revision,soup_message_headers_get_one(headers,"X-Revision"))) {
            soup_server_message_set_status(msg,409,NULL);
            return;
        }
        if (!strcmp(path,"/queue/clear")) {
            on_playlist_clear(NULL,NULL);
        } else {
            const char *value=soup_message_headers_get_one(headers,"X-Value");
            guint64 index;
            GtkTreeIter iter;
            if (!value || !g_ascii_string_to_unsigned(value,10,0,G_MAXINT,&index,NULL)) {
                soup_server_message_set_status(msg,400,NULL);
                return;
            }
            if (!gtk_tree_model_iter_nth_child(GTK_TREE_MODEL(playlist_store),&iter,NULL,(gint)index)) {
                soup_server_message_set_status(msg,409,NULL);
                return;
            }
            gtk_list_store_remove(playlist_store,&iter);
        }
        soup_server_message_set_status(msg,204,NULL);
        return;
    }
    if (!strcmp(path, "/toggle")) on_tray_play_pause(NULL);
    else if (!strcmp(path, "/previous")) on_tray_previous(NULL);
    else if (!strcmp(path, "/next")) on_tray_next(NULL);
    else if (!strcmp(path, "/volume") || !strcmp(path, "/select")) {
        gboolean volume = !strcmp(path, "/volume");
        const char *value = soup_message_headers_get_one(headers, "X-Value");
        guint64 n;
        if (!value || !g_ascii_string_to_unsigned(value, 10, 0, volume ? 100 : G_MAXINT, &n, NULL)) {
            soup_server_message_set_status(msg, 400, NULL);
            return;
        }
        if (volume) gtk_range_set_value(GTK_RANGE(volume_scale), n);
        else {
            gchar revision[16];
            g_snprintf(revision, sizeof(revision), "%u", playlist_revision);
            if (g_strcmp0(revision, soup_message_headers_get_one(headers, "X-Revision")) ||
                !playlist_play_index(n)) {
                soup_server_message_set_status(msg, 409, NULL);
                return;
            }
        }
    } else {
        soup_server_message_set_status(msg, 404, NULL);
        return;
    }
    soup_server_message_set_status(msg, 204, NULL);
}

static void remote_stop(void)
{
    tv_pairing_reset();
    remote_audio_shutdown();
    if (import_source) g_source_remove(import_source);
    g_clear_pointer(&import_status,g_free);
    if (remote_server) soup_server_disconnect(remote_server);
    g_clear_object(&remote_server);
    remote_secret[0] = remote_token[0] = 0;
}

static GTlsCertificate *remote_certificate(GError **error)
{
    gchar *dir = g_dir_make_tmp("modulez-remote-XXXXXX", error);
    if (!dir) return NULL;
    gchar *key = g_build_filename(dir, "key.pem", NULL);
    gchar *crt = g_build_filename(dir, "cert.pem", NULL);
    gchar *argv[] = {"/usr/bin/openssl", "req", "-x509", "-newkey", "ec",
        "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes", "-days", "2",
        "-subj", "/CN=Modulez Remote", "-keyout", key, "-out", crt, NULL};
    gint status;
    GTlsCertificate *cert = NULL;
    /* Run Mint's openssl with Mint's libraries outside the AppImage. */
    gchar *env[] = {"PATH=/usr/bin:/bin", NULL};
    if (g_spawn_sync(NULL, argv, env, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, &status, error) && g_spawn_check_wait_status(status, error))
        cert = g_tls_certificate_new_from_files(crt, key, error);
    g_unlink(key); g_unlink(crt); g_rmdir(dir);
    g_free(key); g_free(crt); g_free(dir);
    return cert;
}

static GdkPixbuf *remote_pairing_qr(const char *ip, const char *fingerprint, const char *secret)
{
    g_autofree char *payload = g_strdup_printf("MODULEZ1|%s|%s|%s", ip, fingerprint, secret);
    uint8_t scratch[qrcodegen_BUFFER_LEN_FOR_VERSION(8)], qr[sizeof(scratch)];
    if (!qrcodegen_encodeText(payload, scratch, qr, qrcodegen_Ecc_MEDIUM,
                              1, 8, qrcodegen_Mask_AUTO, true)) return NULL;
    int size = qrcodegen_getSize(qr);
    const int border = 4, scale = 5;
    int width = (size + 2 * border) * scale;
    GdkPixbuf *image = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, width);
    gdk_pixbuf_fill(image, 0xffffffff);
    int stride = gdk_pixbuf_get_rowstride(image);
    guchar *pixels = gdk_pixbuf_get_pixels(image);
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (!qrcodegen_getModule(qr, x, y)) continue;
            for (int dy = 0; dy < scale; dy++)
                memset(pixels + ((border + y) * scale + dy) * stride +
                       (border + x) * scale * 3, 0, scale * 3);
        }
    }
    return image;
}

#include "network.inc"

static void remote_dialog(GtkButton *button, gpointer data)
{
    (void)data;
    if (remote_server) {
        remote_stop();
        gtk_button_set_label(button, "Pair remote");
        set_status("Remote disconnected");
        return;
    }
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Pair Android remote", GTK_WINDOW(window),
        GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel", GTK_RESPONSE_CANCEL, "Start pairing", GTK_RESPONSE_OK, NULL);
    theme_dialog(dialog);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 14);
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Choose this computer’s home-network address"), FALSE, FALSE, 8);
    GtkWidget *combo = gtk_combo_box_text_new_with_entry();
    remote_address_choices(GTK_COMBO_BOX_TEXT(combo));
    gtk_box_pack_start(GTK_BOX(box), combo, FALSE, FALSE, 4);
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    gtk_entry_set_placeholder_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(combo))), "Computer IPv4 address");
    load_shared_music();
    g_autofree char *label=g_strdup_printf("Shared music folders (%u)…",shared_music_roots?g_strv_length(shared_music_roots):0);
    GtkWidget *folders=gtk_button_new_with_label(label);
    g_signal_connect(folders,"clicked",G_CALLBACK(choose_shared_music),dialog);
    gtk_box_pack_start(GTK_BOX(box),folders,FALSE,FALSE,4);
    gtk_widget_show_all(dialog);
    int answer = gtk_dialog_run(GTK_DIALOG(dialog));
    const char *selected = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
    gchar *ip = selected ? g_strdup(selected) : gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo));
    gtk_widget_destroy(dialog);
    if (answer != GTK_RESPONSE_OK || !ip) { g_free(ip); return; }
    g_strstrip(ip);
    struct in_addr parsed;
    if (inet_pton(AF_INET, ip, &parsed) != 1 || parsed.s_addr == INADDR_ANY) {
        set_status("Enter the IPv4 address of this computer on your home network");
        g_free(ip); return;
    }
    GError *error = NULL;
    GTlsCertificate *cert = remote_certificate(&error);
    if (cert) {
        remote_server = soup_server_new("tls-certificate", cert, NULL);
        GInetAddress *inet = g_inet_address_new_from_string(ip);
        GSocketAddress *address = g_inet_socket_address_new(inet, REMOTE_PORT);
        soup_server_add_handler(remote_server, NULL, remote_request, NULL, NULL);
        soup_server_listen(remote_server, address, SOUP_SERVER_LISTEN_HTTPS, &error);
        g_object_unref(address); g_object_unref(inet);
    }
    if (error || !random_hex(remote_secret, 3)) {
        set_status(error ? error->message : "Could not generate a pairing code");
        g_clear_error(&error);
        remote_stop();
    } else {
        GByteArray *der = NULL;
        g_object_get(cert, "certificate", &der, NULL);
        gchar *hash = g_compute_checksum_for_data(G_CHECKSUM_SHA256, der->data, der->len);
        pair_deadline = g_get_monotonic_time() + 300 * G_USEC_PER_SEC;
        pair_attempts = 0;

        tv_discovery_start(ip, hash);

        gtk_button_set_label(button, "Stop remote");
        dialog = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "Pair Modulez Remote");
        theme_dialog(dialog);
        g_autoptr(GdkPixbuf) qr = remote_pairing_qr(ip, hash, remote_secret);
        if (qr) {
            GtkWidget *image = gtk_image_new_from_pixbuf(qr);
            GtkWidget *area = gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(dialog));
            gtk_box_pack_end(GTK_BOX(area), image, FALSE, FALSE, 4);
            gtk_widget_show(image);
        }
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
            "In Modulez Remote, tap Scan QR code, or enter\n\nPlayer address   %s\nPairing code   %.8s-%s\n\nThe code is valid for five minutes and one phone.\nClick the remote button again to disconnect.", ip, hash, remote_secret);
        tv_pairing_parent = dialog;
        gtk_dialog_run(GTK_DIALOG(dialog));
        tv_pairing_parent = NULL;
        tv_clear_pending();

        gtk_widget_destroy(dialog);
        g_free(hash); g_byte_array_unref(der);
    }
    g_clear_object(&cert); g_free(ip);
}
