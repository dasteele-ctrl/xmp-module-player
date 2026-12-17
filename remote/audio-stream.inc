
static SoupServerMessage *remote_audio_message;
static guint remote_audio_timer;
static gboolean remote_audio_pending;
static gint64 remote_audio_last_send;

static void remote_audio_finished(SoupServerMessage *msg,
                                  gpointer data)
{
    (void)data;

    if (remote_audio_message != msg)
        return;

    if (remote_audio_timer) {
        g_source_remove(remote_audio_timer);
        remote_audio_timer = 0;
    }

    remote_audio_message = NULL;
    remote_audio_pending = FALSE;

    remote_pcm_stop();
}

static void remote_audio_wrote_chunk(SoupServerMessage *msg,
                                     gpointer data)
{
    (void)data;

    if (remote_audio_message == msg)
        remote_audio_pending = FALSE;
}

static gboolean remote_audio_tick(gpointer data)
{
    (void)data;

    if (!remote_audio_message) {
        remote_audio_timer = 0;
        return G_SOURCE_REMOVE;
    }

    if (remote_audio_pending)
        return G_SOURCE_CONTINUE;

    int16_t samples[REMOTE_PCM_FRAMES * 2 * 4];
    size_t frames = 0;

    for (unsigned i = 0; i < 4; ++i) {
        size_t n = remote_pcm_pop(samples + frames * 2);

        if (!n)
            break;

        frames += n;
    }

    gint64 now = g_get_monotonic_time();

    if (!frames) {
        /* Keep the HTTPS connection alive during pause or stop. */
        if (now - remote_audio_last_send < 100000)
            return G_SOURCE_CONTINUE;

        frames = REMOTE_PCM_FRAMES;
        memset(samples, 0, frames * 2 * sizeof(int16_t));
    }

#if G_BYTE_ORDER == G_BIG_ENDIAN
    for (size_t i = 0; i < frames * 2; ++i)
        samples[i] = GINT16_TO_LE(samples[i]);
#endif

    remote_audio_pending = TRUE;
    remote_audio_last_send = now;

    SoupMessageBody *body =
        soup_server_message_get_response_body(remote_audio_message);

    soup_message_body_append(
        body, SOUP_MEMORY_COPY, (const char *)samples,
        frames * 2 * sizeof(int16_t));

    soup_server_message_unpause(remote_audio_message);

    return G_SOURCE_CONTINUE;
}

static void remote_audio_open(SoupServerMessage *msg)
{
    if (remote_audio_message) {
        soup_server_message_set_status(msg, 409, NULL);
        return;
    }

    SoupMessageHeaders *headers =
        soup_server_message_get_response_headers(msg);

    SoupMessageBody *body =
        soup_server_message_get_response_body(msg);

    soup_message_headers_set_encoding(headers, SOUP_ENCODING_CHUNKED);

    soup_message_headers_set_content_type(
        headers, "application/octet-stream", NULL);

    soup_message_headers_append(headers, "X-Audio-Format", "s16le");
    soup_message_headers_append(headers, "X-Audio-Rate", "44100");
    soup_message_headers_append(headers, "X-Audio-Channels", "2");

    soup_message_body_set_accumulate(body, FALSE);

    soup_server_message_set_status(msg, 200, NULL);

    remote_audio_message = msg;
    remote_audio_pending = FALSE;
    remote_audio_last_send = 0;

    g_signal_connect(msg, "finished",
                     G_CALLBACK(remote_audio_finished), NULL);

    g_signal_connect(msg, "wrote-chunk",
                     G_CALLBACK(remote_audio_wrote_chunk), NULL);

    remote_pcm_start();

    remote_audio_timer = g_timeout_add(10, remote_audio_tick, NULL);
}

static void remote_audio_shutdown(void)
{
    remote_pcm_stop();

    if (remote_audio_timer) {
        g_source_remove(remote_audio_timer);
        remote_audio_timer = 0;
    }

    if (remote_audio_message) {
        SoupServerMessage *msg = remote_audio_message;

        remote_audio_message = NULL;

        soup_message_body_complete(
            soup_server_message_get_response_body(msg));

        soup_server_message_unpause(msg);
    }

    remote_audio_pending = FALSE;
}
