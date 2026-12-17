
/* Local discovery and explicit television pairing approval. */

#define TV_DISCOVERY_PORT 48789

static GSocket *tv_discovery_socket;
static GSource *tv_discovery_source;
static GtkWidget *tv_approval_dialog;
static GtkWidget *tv_pairing_parent;

static char tv_server_pin[65];
static char tv_pending_key[65];
static char tv_server_ip[INET_ADDRSTRLEN];

static guint32 tv_network;
static guint32 tv_netmask;
static gboolean tv_approved;
static guint tv_timeout;
static guint tv_attempts;
static gint64 tv_pending_deadline;

static void tv_clear_pending(void)
{
    if (tv_timeout) {
        g_source_remove(tv_timeout);
        tv_timeout = 0;
    }

    if (tv_approval_dialog) {
        GtkWidget *dialog = tv_approval_dialog;
        tv_approval_dialog = NULL;
        gtk_widget_destroy(dialog);
    }

    tv_pending_key[0] = 0;
    tv_pending_deadline = 0;
    tv_approved = FALSE;
}

static void tv_discovery_stop(void)
{
    if (tv_discovery_source) {
        g_source_destroy(tv_discovery_source);
        g_source_unref(tv_discovery_source);
        tv_discovery_source = NULL;
    }

    g_clear_object(&tv_discovery_socket);
}

static void tv_pairing_reset(void)
{
    tv_clear_pending();
    tv_discovery_stop();
    tv_server_pin[0] = 0;
    tv_attempts = 0;
}

static gboolean tv_discovery_ready(GSocket *socket,
                                   GIOCondition condition,
                                   gpointer data)
{
    (void)data;

    if (!(condition & G_IO_IN))
        return G_SOURCE_CONTINUE;

    char buffer[128];
    GSocketAddress *sender = NULL;

    gssize count = g_socket_receive_from(
        socket, &sender, buffer, sizeof(buffer), NULL, NULL);

    const char request[] = "MODULEZ-TV-DISCOVER-1";

    if (sender &&
        G_IS_INET_SOCKET_ADDRESS(sender) &&
        count == (gssize)(sizeof(request) - 1) &&
        !memcmp(buffer, request, sizeof(request) - 1) &&
        remote_secret[0] &&
        !remote_token[0] &&
        g_get_monotonic_time() < pair_deadline) {

        GInetAddress *address =
            g_inet_socket_address_get_address(
                G_INET_SOCKET_ADDRESS(sender));

        if (g_inet_address_get_family(address) ==
                G_SOCKET_FAMILY_IPV4) {

            guint32 ip;
            memcpy(&ip, g_inet_address_to_bytes(address), 4);

            if ((ip & tv_netmask) == tv_network) {
                g_autofree char *name =
                    g_strndup(g_get_host_name(), 96);

                g_strcanon(name,
                    "abcdefghijklmnopqrstuvwxyz"
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                    "0123456789-_. ", '_');

                g_autofree char *reply = g_strdup_printf(
                    "MODULEZ-TV1|%s|%s|%s",
                    tv_server_ip, tv_server_pin, name);

                g_socket_send_to(socket, sender, reply,
                    strlen(reply), NULL, NULL);
            }
        }
    }

    g_clear_object(&sender);

    return G_SOURCE_CONTINUE;
}

static void tv_discovery_start(const char *ip, const char *pin)
{
    tv_pairing_reset();

    g_strlcpy(tv_server_ip, ip, sizeof(tv_server_ip));
    g_strlcpy(tv_server_pin, pin, sizeof(tv_server_pin));

    struct in_addr selected;
    struct ifaddrs *interfaces = NULL;
    gboolean found = FALSE;

    if (inet_pton(AF_INET, ip, &selected) != 1 ||
        getifaddrs(&interfaces) != 0)
        return;

    for (struct ifaddrs *it = interfaces; it; it = it->ifa_next) {
        if (!it->ifa_addr || !it->ifa_netmask ||
            it->ifa_addr->sa_family != AF_INET)
            continue;

        struct sockaddr_in *addr =
            (struct sockaddr_in *)it->ifa_addr;

        if (addr->sin_addr.s_addr != selected.s_addr)
            continue;

        struct sockaddr_in *mask =
            (struct sockaddr_in *)it->ifa_netmask;

        tv_netmask = mask->sin_addr.s_addr;
        tv_network = selected.s_addr & tv_netmask;
        found = tv_netmask != 0;
        break;
    }

    freeifaddrs(interfaces);

    if (!found)
        return;

    g_autoptr(GError) error = NULL;

    tv_discovery_socket = g_socket_new(
        G_SOCKET_FAMILY_IPV4,
        G_SOCKET_TYPE_DATAGRAM,
        G_SOCKET_PROTOCOL_UDP, &error);

    if (!tv_discovery_socket)
        return;

    g_socket_set_blocking(tv_discovery_socket, FALSE);

    g_autoptr(GInetAddress) any =
        g_inet_address_new_any(G_SOCKET_FAMILY_IPV4);

    g_autoptr(GSocketAddress) bind =
        g_inet_socket_address_new(any, TV_DISCOVERY_PORT);

    if (!g_socket_bind(tv_discovery_socket, bind, FALSE, &error)) {
        g_warning("TV discovery: %s", error->message);
        tv_discovery_stop();
        return;
    }

    tv_discovery_source = g_socket_create_source(
        tv_discovery_socket, G_IO_IN, NULL);

    g_source_set_callback(tv_discovery_source,
        G_SOURCE_FUNC(tv_discovery_ready), NULL, NULL);

    g_source_attach(tv_discovery_source, NULL);
}

static gboolean tv_pairing_expired(gpointer data)
{
    (void)data;
    tv_timeout = 0;
    tv_clear_pending();
    return G_SOURCE_REMOVE;
}

static void tv_approval_destroyed(GtkWidget *dialog, gpointer data)
{
    (void)data;

    if (tv_approval_dialog == dialog)
        tv_approval_dialog = NULL;
}

static void tv_approval_response(GtkDialog *dialog,
                                 gint response,
                                 gpointer data)
{
    (void)data;

    tv_approval_dialog = NULL;

    if (response == GTK_RESPONSE_ACCEPT &&
        tv_pending_key[0] &&
        g_get_monotonic_time() < tv_pending_deadline) {

        tv_approved = TRUE;
        set_status("Television pairing approved");

    } else {
        tv_clear_pending();
    }

    gtk_widget_destroy(GTK_WIDGET(dialog));
}

static void tv_show_approval(const char *key)
{
    g_autofree char *input = g_strdup_printf(
        "MODULEZ-TV1|%s|%s", tv_server_pin, key);

    g_autofree char *hash =
        g_compute_checksum_for_string(
            G_CHECKSUM_SHA256, input, -1);

    g_autofree char *code = g_strdup_printf(
        "%.4s %.4s %.4s", hash, hash + 4, hash + 8);

    GtkWindow *parent = tv_pairing_parent
        ? GTK_WINDOW(tv_pairing_parent)
        : GTK_WINDOW(window);

    tv_approval_dialog = gtk_message_dialog_new(
        parent,
        GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_MODAL,
        GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE,
        "Connect Modulez TV?");

    theme_dialog(tv_approval_dialog);

    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(tv_approval_dialog),
        "Verify that your television displays the same code:\n\n"
        "%s\n\n"
        "Approve only if you initiated this connection and "
        "the complete code matches.", code);

    gtk_dialog_add_buttons(GTK_DIALOG(tv_approval_dialog),
        "Reject", GTK_RESPONSE_REJECT,
        "Approve", GTK_RESPONSE_ACCEPT, NULL);

    gtk_dialog_set_default_response(
        GTK_DIALOG(tv_approval_dialog), GTK_RESPONSE_REJECT);

    g_signal_connect(tv_approval_dialog, "response",
        G_CALLBACK(tv_approval_response), NULL);

    g_signal_connect(tv_approval_dialog, "destroy",
        G_CALLBACK(tv_approval_destroyed), NULL);

    gtk_widget_show_all(tv_approval_dialog);
}

static void tv_reply(SoupServerMessage *msg,
                     gboolean approved,
                     const char *token)
{
    JsonNode *reply = json_node_new(JSON_NODE_OBJECT);
    JsonObject *obj = json_object_new();

    json_object_set_boolean_member(obj, "approved", approved);

    if (token)
        json_object_set_string_member(obj, "token", token);

    json_node_take_object(reply, obj);
    remote_json(msg, reply);
}

static gboolean tv_pair_request(SoupServerMessage *msg,
                                const char *path,
                                const char *method,
                                SoupMessageHeaders *headers)
{
    gboolean begin = !strcmp(path, "/tv/request");
    gboolean claim = !strcmp(path, "/tv/claim");

    if (!begin && !claim)
        return FALSE;

    if (strcmp(method, "POST")) {
        soup_server_message_set_status(msg, 405, NULL);
        return TRUE;
    }

    if (!remote_secret[0] || remote_token[0] ||
        !tv_server_pin[0] ||
        g_get_monotonic_time() > pair_deadline) {

        soup_server_message_set_status(msg, 410, NULL);
        return TRUE;
    }

    const char *key =
        soup_message_headers_get_one(headers, "X-Pair-Code");

    if (!key || strlen(key) != 64 ||
        strspn(key, "0123456789abcdef") != 64) {

        soup_server_message_set_status(msg, 400, NULL);
        return TRUE;
    }

    if (begin) {
        if (tv_pending_key[0]) {
            soup_server_message_set_status(msg, 409, NULL);
            return TRUE;
        }

        if (tv_attempts >= 5) {
            soup_server_message_set_status(msg, 429, NULL);
            return TRUE;
        }

        ++tv_attempts;

        g_strlcpy(tv_pending_key, key, sizeof(tv_pending_key));

        tv_pending_deadline =
            g_get_monotonic_time() + 90 * G_USEC_PER_SEC;

        tv_approved = FALSE;

        tv_timeout = g_timeout_add_seconds(
            90, tv_pairing_expired, NULL);

        tv_show_approval(key);
        tv_reply(msg, FALSE, NULL);

        return TRUE;
    }

    if (!tv_pending_key[0] ||
        strcmp(key, tv_pending_key) ||
        g_get_monotonic_time() > tv_pending_deadline) {

        soup_server_message_set_status(msg, 403, NULL);
        return TRUE;
    }

    if (!tv_approved) {
        tv_reply(msg, FALSE, NULL);
        return TRUE;
    }

    if (!random_hex(remote_token, 32)) {
        soup_server_message_set_status(msg, 500, NULL);
        return TRUE;
    }

    remote_secret[0] = 0;

    tv_clear_pending();
    tv_discovery_stop();

    gtk_button_set_label(GTK_BUTTON(remote_button),
                        "Remote connected");

    tv_reply(msg, TRUE, remote_token);

    if (tv_pairing_parent)
        gtk_dialog_response(GTK_DIALOG(tv_pairing_parent),
                            GTK_RESPONSE_CLOSE);

    return TRUE;
}
