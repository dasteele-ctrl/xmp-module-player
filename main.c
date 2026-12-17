#include "player_config.h"
#include "about_tribute.h"
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>
#include <gio/gio.h>
#include <libsoup/soup.h>
#include <json-glib/json-glib.h>
#include <glib/gstdio.h>
#include <SDL.h>
#include <xmp.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <math.h>
#include "ffmpeg_audio.h"
#include "adlib_audio.h"
#include "sid_audio.h"
#include "uade_audio.h"
#include <signal.h>
#include "midi_audio.h"
#include "equalizer.h"
#include "hvsc_download.h"
#include "xmp_irc_widget.h"
#include "tray_icon.h"
#include "visualizer.h"
static gboolean on_visualizer_shortcut(GtkWidget *widget, GdkEventKey *event, gpointer data);
#ifdef ENABLE_WAV_EXPORT
#include "export_wav.h"
#include "batch_export.h"
#endif
#ifdef ENABLE_ZXTUNE_NATIVE
#include "zx_audio.h"
#endif

#define MODULEZ_VERSION "2.4"
#define MODULEZ_RELEASE_REVISION "0"
#define RELEASES_URL "https://github.com/dasteele-ctrl/xmp-module-player/releases"
#define CHECK_LINK "<a href=\"check\">Check for a new version</a>"
#define AUDIO_RATE 44100
#define PATTERN_TAB_SCALE 2
#define SCOPE_ROW_HEIGHT 76
#define SCOPE_MARGIN 8

typedef enum {
    PLAYBACK_NONE,
    PLAYBACK_MODULE,
    PLAYBACK_FFMPEG,
    PLAYBACK_ADLIB,
    PLAYBACK_SID,
    PLAYBACK_MIDI,
    PLAYBACK_ZX,
    PLAYBACK_UADE,
    PLAYBACK_RADIO
} PlaybackMode;

static PlaybackMode playback_mode = PLAYBACK_NONE;

static gboolean file_audio_mode(void)
{
    return playback_mode == PLAYBACK_FFMPEG || playback_mode == PLAYBACK_ADLIB;
}
static xmp_context ctx;
static SDL_AudioDeviceID audio_device;
static int module_loaded = 0;
static int player_started = 0;
static int playing = 0;
static int stopped = 0;
static int audio_ended = 0;
typedef enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE } RepeatMode;
static RepeatMode repeat_mode = REPEAT_OFF;
static int updating_seek = 0;
static int master_volume = 100;
static XmpEqualizer equalizer;

/* ZX tunes are converted by zxtune123 and played through the existing
 * FFmpeg / SDL pipeline. No additional audio device or decoder thread. */
typedef struct {
    GSubprocess *process;
    char *directory;
    char *wav_path;
    char *source_path;
    unsigned generation;
    int autoplay;
} ZxConversion;
static ZxConversion *zx_pending;
static unsigned zx_generation;
static char *zx_active_directory;
static char *zx_active_wav;
static char *zx_active_source;
static int zx_autoplay_request;

static GtkWidget *window;
static GtkWidget *title_label;
static GtkWidget *format_label;
static GtkWidget *status_label;
static GtkWidget *time_label;
static GtkWidget *seek_scale;
static GtkWidget *volume_scale;
static GtkWidget *play_button, *stop_button;
static XmpTrayIcon *tray_icon;
static gboolean minimize_to_tray = TRUE;
static gboolean sidebar_collapsed = FALSE;
static gboolean modern_window = TRUE;
static GtkWidget *channels_label;
static GtkWidget *details_label;
static GtkWidget *scope_area;
static GtkWidget *pattern_area;
static GtkWidget *sample_list;
static GtkWidget *sample_details_label;
static GtkWidget *sample_waveform_area;
static GtkWidget *hvsc_waveform_area;
static GtkWidget *module_comments_view;

static GtkWidget *visualizer_area;
/* The small spectrum in the main player follows the GTK appearance sliders.
 * This deliberately does not affect Wavescope or MilkDrop presets. */
static GdkRGBA mini_viz_background = {0.141, 0.141, 0.141, 1};
static GdkRGBA mini_viz_accent = {0.08, 0.86, 1.0, 1};
static GdkRGBA mini_viz_accent_second = {0.56, 0.34, 1.0, 1};
static GdkRGBA eq_theme_accent = {0.467, 0.467, 0.467, 1};
static GdkRGBA waveform_theme_background = {0.122, 0.122, 0.122, 1};
static GtkWidget *eq_graph_area;
static GtkWidget *eq_band_scales[XMP_EQ_BANDS];
static GtkWidget *eq_preamp_scale;
static GtkWidget *eq_preset_combo;
static GtkWidget *eq_enabled_switch;
static guint eq_save_timer;
static gboolean eq_updating_ui;
static int eq_preset_index;

#define VIZ_BANDS 32
#define VIZ_FFT_SIZE 1024
#define VIZ_RING_SIZE 8192
#define AUDIO_BUFFER_FRAMES (AUDIO_RATE * 2)

static int16_t viz_ring[VIZ_RING_SIZE];

/* Shared PCM buffer: decoder thread produces; SDL callback consumes. */
static int16_t audio_ring[AUDIO_BUFFER_FRAMES * 2];
static unsigned int audio_ring_read_pos;
static unsigned int audio_ring_write_pos;
static SDL_Thread *decoder_thread;
static SDL_atomic_t decoder_stop;
static FfmpegAudio *ffmpeg_audio;
static gchar *file_tag_title, *file_tag_artist;
static AdlibAudio *adlib_audio;
/* Radio worker owns its FFmpeg context. Shared text is protected by a mutex. */
static GMutex radio_mutex;
static char radio_title[1024], radio_error[512];
static SDL_atomic_t radio_ready, radio_retry_delay;
static GtkWidget *radio_status_label, *radio_title_label;
typedef struct {
    const char *name, *genre, *quality, *url, *website;
} RadioStation;
static const RadioStation radio_stations[] = {
    {"ERICADE Radio", "Tracker / demoscene", "MP3 192 kbps", "https://radio.ericade.net/sc/stream/1/", "https://ericade.radio/"},
    {"Nectarine", "Demoscene", "MP3 192 kbps", "https://nectarine.inversi0n.org/necta192.mp3", "https://scenestream.net/"},
    {"SceneSat", "Demoscene / electronic", "MP3 HQ", "https://streams.scenesat.com/main/hq.mp3", "https://scenesat.com/"},
    {"Kohina", "Classic chiptunes", "Ogg Vorbis", "http://kohina.duckdns.org:8000/stream.ogg", "https://www.kohina.com/"},
    {"CVGM", "Game music / demoscene", "MP3 192 kbps", "https://slacker.cvgm.net/cvgm192", "https://radio.cvgm.net/"},
    {"SLAY Radio", "Commodore 64 remixes", "MP3", "http://relay4.slayradio.org:8000/", "https://www.slayradio.org/"},
    {"Rainwave Chiptunes", "Video game chiptunes", "MP3", "https://relay.rainwave.cc/chiptune.mp3", "https://rainwave.cc/chiptune/"},
    {"ModFM", "Tracker music", "Auto", "http://radio.modules.pl:8500/;stream/1", "https://modules.pl/"},
    {"NoLife Radio", "Video game music", "Auto", "https://listen.nolife-radio.com/stream", "https://nolife-radio.com/"},
    {"SceneSat Compo Backgrounds", "Demoscene", "MP3 HQ", "https://streams.scenesat.com/compobg/hq.mp3", "https://scenesat.com/"},
};
/* Only the GTK thread changes this index, after joining the old worker. */
static guint radio_active = 0;
/* Owned by the GTK thread; replaced only after joining the decoder. */
static gchar *radio_dynamic_name, *radio_dynamic_url, *radio_dynamic_uuid;
static RadioStation radio_dynamic_station;
#define radio_name (radio_dynamic_name ? radio_dynamic_name : radio_stations[radio_active].name)
#define radio_url (radio_dynamic_url ? radio_dynamic_url : radio_stations[radio_active].url)
enum { WORLD_NAME, WORLD_COUNTRY, WORLD_TAGS, WORLD_QUALITY, WORLD_STATE,
       WORLD_URL, WORLD_WEBSITE, WORLD_UUID, WORLD_COLS };
static GtkListStore *world_store;
static GtkListStore *saved_stores[2];
static GtkWidget *saved_views[2];
static GtkWidget *world_view, *world_name, *world_country, *world_tag;
static GtkWidget *world_status, *world_play, *world_website, *world_next, *world_prev;
static GCancellable *world_cancel;
static gboolean world_closing;
static guint world_offset, world_generation;
static gchar *world_params;
#define WORLD_LIMIT 100
enum { RADIO_ID, RADIO_NAME, RADIO_GENRE, RADIO_QUALITY, RADIO_STATE, RADIO_COLS };
static GtkListStore *radio_store;
static GtkWidget *radio_view, *radio_website, *radio_play_button;
static GtkTreeModelFilter *radio_filter;
static gchar *radio_query;

static void radio_mark_active(const char *state)
{
    if (!radio_store) return;
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(radio_store), &iter);
    while (valid) {
        guint id;
        gtk_tree_model_get(GTK_TREE_MODEL(radio_store), &iter, RADIO_ID, &id, -1);
        const char *next = !radio_dynamic_name && id == radio_active ? state : "";
        gchar *previous = NULL;
        gtk_tree_model_get(GTK_TREE_MODEL(radio_store), &iter, RADIO_STATE, &previous, -1);
        if (g_strcmp0(previous, next) != 0)
            gtk_list_store_set(radio_store, &iter, RADIO_STATE, next, -1);
        g_free(previous);
        valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(radio_store), &iter);
    }
    if (!world_store) return;
    valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(world_store), &iter);
    while (valid) {
        gchar *uuid = NULL, *previous = NULL;
        gtk_tree_model_get(GTK_TREE_MODEL(world_store), &iter,
                           WORLD_UUID, &uuid, WORLD_STATE, &previous, -1);
        const char *next = radio_dynamic_uuid &&
            g_strcmp0(uuid, radio_dynamic_uuid) == 0 ? state : "";
        if (g_strcmp0(previous, next) != 0)
            gtk_list_store_set(world_store, &iter, WORLD_STATE, next, -1);
        g_free(uuid);
        g_free(previous);
        valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(world_store), &iter);
    }
    for (guint k = 0; k < 2; k++) {
        if (!saved_stores[k]) continue;
        GtkTreeModel *m = GTK_TREE_MODEL(saved_stores[k]);
        valid = gtk_tree_model_get_iter_first(m, &iter);
        while (valid) {
            gchar *uuid = NULL, *previous = NULL;
            gtk_tree_model_get(m, &iter, WORLD_UUID, &uuid, WORLD_STATE, &previous, -1);
            gchar *retro = g_strdup_printf("retro:%u", radio_active);
            const char *active = radio_dynamic_uuid ? radio_dynamic_uuid : retro;
            const char *next = g_strcmp0(uuid, active) == 0 ? state : "";
            if (g_strcmp0(previous, next) != 0)
                gtk_list_store_set(saved_stores[k], &iter, WORLD_STATE, next, -1);
            g_free(retro); g_free(uuid); g_free(previous);
            valid = gtk_tree_model_iter_next(m, &iter);
        }
    }

}
static SidAudio *sid_audio;
static UadeAudio *uade_audio;
static MidiAudio *midi_audio;
static gchar *selected_soundfont;
static GtkWidget *soundfont_label;
static GtkListStore *soundfont_store;
static GtkWidget *soundfont_view;
static gchar *favorite_soundfont;

enum {
    SF_NAME,
    SF_FORMAT,
    SF_PATH,
    SF_STATE,
    SF_COLUMNS
};
#ifdef ENABLE_ZXTUNE_NATIVE
static ZxAudio *zx_audio;
#endif
static SDL_atomic_t ffmpeg_decode_finished;
static SDL_atomic_t ffmpeg_decode_error;
static int64_t ffmpeg_position_frames;
static int64_t ffmpeg_duration_ms;
static SDL_atomic_t ffmpeg_seek_requested;
static int64_t ffmpeg_seek_target_ms;
static SDL_atomic_t ffmpeg_seek_generation;
static unsigned int viz_write_pos;
static double viz_levels[VIZ_BANDS];
static double viz_peaks[VIZ_BANDS];
static double viz_spectrum[VIZ_BANDS];
static int selected_sample = 0;
static GtkWidget *sample_preview_button;
/* Accessed under the SDL device lock, or by the audio callback itself. */
static struct xmp_sample *preview_sample;
static uint64_t preview_phase;
static int preview_index = -1;
static gboolean preview_button_active;
static GtkWidget *pattern_browser, *pattern_choice, *pattern_grid, *pattern_play;
static GtkWidget *pattern_scroll_view, *pattern_prev, *pattern_next;
static gboolean pattern_choices_dirty = TRUE;
static int browser_pattern = -1, browser_order = -1;
static xmp_context pattern_ctx;
static gboolean pattern_active, pattern_loop;
static int preview_order, preview_row, frame_remaining;
static const Uint8 *frame_pcm;

/* Call on the GTK thread. Detach the context before releasing its memory. */
static void close_pattern_preview(void)
{
    SDL_LockAudioDevice(audio_device);
    xmp_context old = pattern_ctx;
    pattern_ctx = NULL;
    pattern_active = FALSE;
    frame_remaining = 0;
    gboolean idle = !playing && !preview_sample;
    SDL_UnlockAudioDevice(audio_device);
    if (old) {
        if (idle) SDL_PauseAudioDevice(audio_device, 1);
        xmp_free_context(old);
    }
}
#ifdef ENABLE_WAV_EXPORT
typedef struct {
    ExportWavRequest request;
    gchar *source;
    gchar *destination;
    GtkWidget *dialog;
    GtkWidget *progress_bar;
    GThread *thread;
    guint progress_timer;
    volatile gint progress;
    volatile gint cancel;
    volatile gint finished;
    int succeeded;
    char error[512];
} WavExportTask;
static WavExportTask *active_wav_export;
#endif
static int decoder_thread_fn(void *unused)
{
    (void)unused;

    int16_t chunk[4096 * 2];

    while (!SDL_AtomicGet(&decoder_stop)) {
        if (SDL_AtomicGet(&ffmpeg_seek_requested)) {
            SDL_LockAudioDevice(audio_device);
            int64_t target_ms = ffmpeg_seek_target_ms;
            int seek_generation = SDL_AtomicGet(&ffmpeg_seek_generation);
            SDL_AtomicSet(&ffmpeg_seek_requested, 0);
            SDL_UnlockAudioDevice(audio_device);

            int seek_result;
#ifdef ENABLE_ZXTUNE_NATIVE
            if (zx_audio)
                seek_result = zx_audio_seek(zx_audio, target_ms);
            else
#endif
            if (uade_audio)
                seek_result = uade_audio_seek(uade_audio, target_ms);
            else if (adlib_audio)
                seek_result = adlib_audio_seek(adlib_audio, target_ms);
            else
                seek_result = ffmpeg_audio_seek(ffmpeg_audio, target_ms);
            if (seek_result < 0) {
                SDL_AtomicSet(&ffmpeg_decode_error, 1);
                SDL_AtomicSet(&ffmpeg_decode_finished, 1);
                break;
            }

            SDL_LockAudioDevice(audio_device);
            if (seek_generation == SDL_AtomicGet(&ffmpeg_seek_generation)) {
                audio_ring_read_pos = 0;
                audio_ring_write_pos = 0;
                ffmpeg_position_frames = target_ms * AUDIO_RATE / 1000;
            }
            SDL_UnlockAudioDevice(audio_device);

            SDL_AtomicSet(&ffmpeg_decode_finished, 0);
            SDL_AtomicSet(&ffmpeg_decode_error, 0);
        }

        /* UADE's worker stays alive at EOF so a paused/finished song can
         * still accept a new seek. Stop joins it via decoder_stop. */
        if ((uade_audio || adlib_audio) && SDL_AtomicGet(&ffmpeg_decode_finished)) {
            SDL_Delay(5);
            continue;
        }
        if (SDL_AtomicGet(&ffmpeg_seek_requested))
            continue;

        SDL_LockAudioDevice(audio_device);
        unsigned int read_pos = audio_ring_read_pos;
        unsigned int write_pos = audio_ring_write_pos;
        unsigned int used =
            (write_pos + AUDIO_BUFFER_FRAMES - read_pos) %
            AUDIO_BUFFER_FRAMES;
        unsigned int free_frames = AUDIO_BUFFER_FRAMES - used - 1;
        SDL_UnlockAudioDevice(audio_device);

        if (free_frames == 0) {
            SDL_Delay(5);
            continue;
        }

        int generation = SDL_AtomicGet(&ffmpeg_seek_generation);
        int request = free_frames > 4096 ? 4096 : (int)free_frames;
        int got;
#ifdef ENABLE_ZXTUNE_NATIVE
        if (zx_audio)
            got = zx_audio_read(zx_audio, chunk, request);
        else
#endif
        if (uade_audio)
            got = uade_audio_read(uade_audio, chunk, request);
        else if (adlib_audio)
            got = adlib_audio_read(adlib_audio, chunk, request);
        else
            got = ffmpeg_audio_read(ffmpeg_audio, chunk, request);

        if (generation != SDL_AtomicGet(&ffmpeg_seek_generation))
            continue;

        if (got < 0) {
            SDL_AtomicSet(&ffmpeg_decode_error, 1);
            SDL_AtomicSet(&ffmpeg_decode_finished, 1);
            break;
        }

        if (got == 0) {
            SDL_AtomicSet(&ffmpeg_decode_finished, 1);
            if (uade_audio || adlib_audio) continue;
            break;
        }

        SDL_LockAudioDevice(audio_device);

        if (generation == SDL_AtomicGet(&ffmpeg_seek_generation) &&
            !SDL_AtomicGet(&ffmpeg_seek_requested)) {
            for (int i = 0; i < got; i++) {
                unsigned int slot = audio_ring_write_pos;
                audio_ring[slot * 2] = chunk[i * 2];
                audio_ring[slot * 2 + 1] = chunk[i * 2 + 1];
                audio_ring_write_pos = (slot + 1) % AUDIO_BUFFER_FRAMES;
            }
        }

        SDL_UnlockAudioDevice(audio_device);
    }

    return 0;
}

static int radio_interrupt(void *opaque)
{
    (void)opaque;
    return SDL_AtomicGet(&decoder_stop);
}

#ifdef ENABLE_WAV_EXPORT
/* Only the radio decoder and GTK thread use this mutex. SDL's audio callback
 * never waits for file I/O. GTK owns the filenames and widgets. */
static GMutex recording_mutex;
static ExportEncoder *radio_encoder;
static GError *recording_error;
static guint64 recorded_frames;
static gchar *recording_destination, *recording_temp;
static GtkWidget *record_button, *record_label;
static guint radio_session;

static void finish_radio_recording(void)
{
    if (!recording_temp) return;
    g_mutex_lock(&recording_mutex);
    if (!recording_error)
        export_encoder_finish(radio_encoder, &recording_error);
    export_encoder_free(radio_encoder);
    radio_encoder = NULL;
    guint64 frames = recorded_frames;
    g_mutex_unlock(&recording_mutex);

    g_autofree gchar *message = NULL;
    if (recording_error) {
        message = g_strdup_printf("Recording failed: %s", recording_error->message);
        g_clear_error(&recording_error);
        g_unlink(recording_temp);
    } else if (!frames) {
        message = g_strdup("Recording stopped before audio arrived.");
        g_unlink(recording_temp);
    } else if (g_rename(recording_temp, recording_destination) < 0) {
        message = g_strdup_printf("Could not save the chosen filename. Recording kept at %s", recording_temp);
    } else {
        g_autofree char *name = g_filename_display_basename(recording_destination);
        message = g_strdup_printf("Saved %s", name);
    }
    g_clear_pointer(&recording_temp, g_free);
    g_clear_pointer(&recording_destination, g_free);
    gtk_button_set_label(GTK_BUTTON(record_button), "Record WAV…");
    gtk_label_set_text(GTK_LABEL(record_label), message);
}
#endif

static int radio_worker(void *unused)
{
    const RadioStation *station = unused;
    unsigned retry = 0;
    while (!SDL_AtomicGet(&decoder_stop)) {
        char error[512] = "", title[1024] = "";
        FfmpegAudio *audio = ffmpeg_audio_open_stream(station->url,
            radio_interrupt, NULL, error, sizeof(error));
        int16_t chunk[4096 * 2];
        int stable_frames = 0;
        if (audio) {
            while (!SDL_AtomicGet(&decoder_stop)) {
                SDL_LockAudioDevice(audio_device);
                unsigned used = (audio_ring_write_pos + AUDIO_BUFFER_FRAMES -
                                 audio_ring_read_pos) % AUDIO_BUFFER_FRAMES;
                unsigned room = AUDIO_BUFFER_FRAMES - used - 1;
                SDL_UnlockAudioDevice(audio_device);
                if (!room) { SDL_Delay(5); continue; }
                int got = ffmpeg_audio_read(audio, chunk, MIN(room, 4096u));
                if (got <= 0) {
                    g_strlcpy(error, got < 0 ? "Radio connection lost" :
                              "Radio stream ended", sizeof(error));
                    break;
                }
                if (SDL_AtomicGet(&decoder_stop)) break;
#ifdef ENABLE_WAV_EXPORT
                g_mutex_lock(&recording_mutex);
                if (radio_encoder && !recording_error &&
                    export_encoder_write(radio_encoder, chunk, got, &recording_error))
                    recorded_frames += got;
                g_mutex_unlock(&recording_mutex);
#endif
                ffmpeg_audio_stream_title(audio, title, sizeof(title));
                if (title[0]) {
                    g_mutex_lock(&radio_mutex);
                    g_strlcpy(radio_title, title, sizeof(radio_title));
                    g_mutex_unlock(&radio_mutex);
                }
                SDL_LockAudioDevice(audio_device);
                for (int i = 0; i < got; ++i) {
                    unsigned slot = audio_ring_write_pos;
                    audio_ring[slot * 2] = chunk[i * 2];
                    audio_ring[slot * 2 + 1] = chunk[i * 2 + 1];
                    audio_ring_write_pos = (slot + 1) % AUDIO_BUFFER_FRAMES;
                }
                SDL_UnlockAudioDevice(audio_device);
                SDL_AtomicSet(&radio_retry_delay, 0);
                SDL_AtomicSet(&radio_ready, 1);
                stable_frames += got;
                if (stable_frames >= AUDIO_RATE * 15) {
                    retry = 0;
                    stable_frames = AUDIO_RATE * 15;
                }
            }
            ffmpeg_audio_close(audio);
        }
        if (SDL_AtomicGet(&decoder_stop)) break;
        /* Keep the SDL consumer alive during reconnects; it drains queued
         * samples and then emits silence. Never signal terminal EOF here. */
        SDL_AtomicSet(&radio_ready, 0);
        unsigned delay = MIN(2u << MIN(retry, 4u), 30u);
        if (retry < 4) ++retry;
        g_mutex_lock(&radio_mutex);
        radio_title[0] = '\0';
        g_strlcpy(radio_error, error[0] ? error : "Radio disconnected",
                  sizeof(radio_error));
        g_mutex_unlock(&radio_mutex);
        SDL_AtomicSet(&radio_retry_delay, (int)delay);
        for (unsigned elapsed = 0; elapsed < delay * 1000u; elapsed += 50u) {
            if (SDL_AtomicGet(&decoder_stop)) break;
            SDL_Delay(50);
        }
        if (SDL_AtomicGet(&decoder_stop)) break;
        /* A negative value means the retry is connecting, not waiting. */
        SDL_AtomicSet(&radio_retry_delay, -1);
    }
    return 0;
}

static void stop_ffmpeg_decoder(void)
{
    if (audio_device) close_pattern_preview();
    pattern_choices_dirty = TRUE;
    /* Stop shared PCM playback before joining and freeing any renderer. */
    if (audio_device) SDL_PauseAudioDevice(audio_device, 1);
    SDL_AtomicSet(&decoder_stop, 1);

    if (decoder_thread) {
        SDL_WaitThread(decoder_thread, NULL);
        decoder_thread = NULL;
    }

#ifdef ENABLE_WAV_EXPORT
    ++radio_session;
    finish_radio_recording();
    if (record_button) gtk_widget_set_sensitive(record_button, FALSE);
#endif

    if (uade_audio) {
        uade_audio_close(uade_audio);
        uade_audio = NULL;
    }
    adlib_audio_close(adlib_audio);
    adlib_audio = NULL;
    if (ffmpeg_audio) {
        ffmpeg_audio_close(ffmpeg_audio);
        ffmpeg_audio = NULL;
    }
#ifdef ENABLE_ZXTUNE_NATIVE
    if (zx_audio) {
        zx_audio_close(zx_audio);
        zx_audio = NULL;
    }
#endif

    if (audio_device) {
        SDL_PauseAudioDevice(audio_device, 1);
        SDL_LockAudioDevice(audio_device);
        preview_sample = NULL;
        audio_ring_read_pos = 0;
        audio_ring_write_pos = 0;
        SDL_UnlockAudioDevice(audio_device);
    }

    SDL_AtomicSet(&ffmpeg_decode_finished, 0);
    SDL_AtomicSet(&ffmpeg_decode_error, 0);
    SDL_AtomicSet(&ffmpeg_seek_requested, 0);
    ffmpeg_position_frames = 0;
    ffmpeg_duration_ms = 0;
    SDL_AtomicSet(&radio_ready, 0);
    SDL_AtomicSet(&radio_retry_delay, 0);
    radio_mark_active("");
    if (radio_status_label) {
        gtk_label_set_text(GTK_LABEL(radio_status_label), "Stopped");
        gtk_label_set_text(GTK_LABEL(radio_title_label), "—");
    }
}

static void zx_free_conversion(ZxConversion *job)
{
    if (!job)
        return;
    if (job->wav_path)
        g_unlink(job->wav_path);
    if (job->directory)
        g_rmdir(job->directory);
    g_clear_object(&job->process);
    g_free(job->directory);
    g_free(job->wav_path);
    g_free(job->source_path);
    g_free(job);
}

static void zx_cancel_pending(void)
{
    ++zx_generation;
    if (zx_pending) {
        /* The async completion callback owns the cancelled job. */
        g_subprocess_force_exit(zx_pending->process);
        if (zx_pending->wav_path)
            g_unlink(zx_pending->wav_path);
        if (zx_pending->directory)
            g_rmdir(zx_pending->directory);
        zx_pending = NULL;
    }
}

static void zx_remove_active(void)
{
    /* Always stop_ffmpeg_decoder() before unlinking its backing WAV. */
    if (zx_active_wav)
        g_unlink(zx_active_wav);
    if (zx_active_directory)
        g_rmdir(zx_active_directory);
    g_clear_pointer(&zx_active_wav, g_free);
    g_clear_pointer(&zx_active_directory, g_free);
    g_clear_pointer(&zx_active_source, g_free);
}

static gboolean rmf_is_path(const char *filename)
{
#ifdef ENABLE_RMF
    const char *ext = filename ? strrchr(filename, '.') : NULL;
    return ext && !g_ascii_strcasecmp(ext, ".rmf");
#else
    (void)filename;
    return FALSE;
#endif
}

static gboolean helper_music_path(const char *filename)
{
    static const char *extensions[] = {
        ".ay", ".ayc", ".asc", ".chi", ".dmm", ".dst", ".ftc",
        ".gtr", ".psc", ".psg", ".pt1", ".pt2", ".pt3",
        ".sqt", ".st1", ".st3", ".stc", ".stp", ".str",
        ".tfc", ".tfd", ".tfe", ".vtx", ".ym",
        ".spc", ".s98", ".sap", ".emul", NULL
    };
    if (rmf_is_path(filename)) return TRUE;
    const char *extension = strrchr(filename, '.');
    if (!extension)
        return FALSE;
    for (int i = 0; extensions[i]; ++i)
        if (g_ascii_strcasecmp(extension, extensions[i]) == 0)
            return TRUE;
    return FALSE;
}

static gboolean uade_is_music_name(const char *name)
{
    for (guint i = 0; uade_name_tags[i]; ++i) {
        gsize n = strlen(uade_name_tags[i]), len = strlen(name);
        if ((len > n && name[n] == '.' &&
             g_ascii_strncasecmp(name, uade_name_tags[i], n) == 0) ||
            (len > n && name[len-n-1] == '.' &&
             g_ascii_strcasecmp(name+len-n, uade_name_tags[i]) == 0))
            return TRUE;
    }
    return FALSE;
}

static void uade_add_file_patterns(GtkFileFilter *filter)
{
    for (guint i = 0; uade_name_tags[i]; ++i) {
        gchar *upper = g_ascii_strup(uade_name_tags[i], -1);
        gchar *patterns[] = {g_strdup_printf("%s.*", uade_name_tags[i]),
            g_strdup_printf("*.%s", uade_name_tags[i]),
            g_strdup_printf("%s.*", upper), g_strdup_printf("*.%s", upper)};
        for (guint j = 0; j < G_N_ELEMENTS(patterns); ++j) {
            gtk_file_filter_add_pattern(filter, patterns[j]);
            g_free(patterns[j]);
        }
        g_free(upper);
    }
}

static char current_file[4096] = "";




static void set_track_details(const gchar *details)
{
    if (!details_label)
        return;

    gchar *full = details && *details
        ? g_utf8_make_valid(details, -1) : NULL;

    gtk_label_set_text(GTK_LABEL(details_label), "");
    gtk_widget_hide(details_label);

    gtk_widget_set_tooltip_text(details_label, full);

    if (title_label)
        gtk_widget_set_tooltip_text(title_label, full);

    g_free(full);
}

static void set_audio_track_details(const gchar *filename,
                                    const gchar *artist,
                                    const gchar *album,
                                    const gchar *date)
{
    set_track_details(filename);

    GString *text = g_string_new(NULL);

    if (artist && *artist)
        g_string_append(text, artist);

    if (album && *album) {
        if (text->len)
            g_string_append(text, "  •  ");

        g_string_append(text, album);
    }

    if (date && strlen(date) >= 4 &&
        g_ascii_isdigit(date[0]) &&
        g_ascii_isdigit(date[1]) &&
        g_ascii_isdigit(date[2]) &&
        g_ascii_isdigit(date[3])) {

        if (text->len)
            g_string_append(text, "  •  ");

        g_string_append_len(text, date, 4);
    }

    if (text->len) {
        gchar *valid = g_utf8_make_valid(text->str, -1);
        gtk_label_set_text(GTK_LABEL(details_label), valid);
        gtk_widget_show(details_label);
        g_free(valid);
    }

    g_string_free(text, TRUE);
}

static GtkWidget *artwork_image;
static GtkWidget *artwork_frame;
static guint artwork_generation;

typedef struct {
    gchar *filename;
    GBytes *embedded;
    gint size;
    guint generation;
} ModulezArtworkJob;

static void artwork_job_free(gpointer data)
{
    ModulezArtworkJob *job = data;

    g_free(job->filename);
    g_clear_pointer(&job->embedded, g_bytes_unref);
    g_free(job);
}

static void artwork_worker(GTask *task, gpointer source,
                           gpointer data, GCancellable *cancel)
{
    (void)source;
    (void)cancel;

    ModulezArtworkJob *job = data;
    GdkPixbuf *pixbuf = NULL;

    if (job->embedded) {
        GInputStream *stream =
            g_memory_input_stream_new_from_bytes(job->embedded);

        pixbuf = gdk_pixbuf_new_from_stream_at_scale(
            stream, job->size, job->size, TRUE, NULL, NULL);

        g_object_unref(stream);
    }

    if (!pixbuf && job->filename &&
        g_file_test(job->filename, G_FILE_TEST_IS_REGULAR)) {

        static const gchar *names[] = {
            "cover.jpg", "folder.jpg",
            "cover.png", "folder.png",
            "Cover.jpg", "Folder.jpg",
            "Cover.png", "Folder.png",
            NULL
        };

        gchar *dir = g_path_get_dirname(job->filename);

        for (guint i = 0; names[i] && !pixbuf; ++i) {
            gchar *candidate =
                g_build_filename(dir, names[i], NULL);

            if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR))
                pixbuf = gdk_pixbuf_new_from_file_at_scale(
                    candidate, job->size, job->size, TRUE, NULL);

            g_free(candidate);
        }

        g_free(dir);
    }

    g_task_return_pointer(task, pixbuf,
                          pixbuf ? g_object_unref : NULL);
}

static void artwork_complete(GObject *source,
                             GAsyncResult *result,
                             gpointer data)
{
    (void)source;
    (void)data;

    GTask *task = G_TASK(result);
    ModulezArtworkJob *job = g_task_get_task_data(task);

    GdkPixbuf *pixbuf = g_task_propagate_pointer(task, NULL);

    if (artwork_image && pixbuf &&
        job->generation == artwork_generation) {

        gtk_image_set_from_pixbuf(GTK_IMAGE(artwork_image), pixbuf);
        gtk_widget_show(artwork_image);
        if (artwork_frame)
            gtk_widget_show(artwork_frame);
    }

    g_clear_object(&pixbuf);
}

static void artwork_request(const gchar *filename, GBytes *embedded)
{
    ++artwork_generation;

    if (!artwork_image)
        return;

    gtk_image_clear(GTK_IMAGE(artwork_image));
    gtk_widget_hide(artwork_image);

    if (artwork_frame)
        gtk_widget_hide(artwork_frame);

    if (!filename || !*filename)
        return;

    ModulezArtworkJob *job = g_new0(ModulezArtworkJob, 1);

    job->filename = g_strdup(filename);
    job->embedded = embedded ? g_bytes_ref(embedded) : NULL;
    job->generation = artwork_generation;

    job->size = GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(artwork_image), "artwork-size"));

    GTask *task = g_task_new(NULL, NULL, artwork_complete, NULL);

    g_task_set_task_data(task, job, artwork_job_free);
    g_task_run_in_thread(task, artwork_worker);
    g_object_unref(task);
}


static GtkListStore *playlist_store;
static GtkWidget *playlist_view;
static GtkTreeModelFilter *playlist_filter;
static gchar *playlist_query;

/* Audition the raw waveform once at tracker reference pitch. The normal
 * playback context stays exactly where it was until the preview ends. */
static void render_sample_preview(int16_t *out, int frames)
{
    const struct xmp_sample *sample = preview_sample;
    int channels = (sample->flg & XMP_SAMPLE_STEREO) ? 2 : 1;
    for (int frame = 0; frame < frames; ++frame) {
        size_t source = (size_t)(preview_phase / AUDIO_RATE) * channels;
        for (int ch = 0; ch < 2; ++ch) {
            size_t index = source + (channels == 2 ? ch : 0);
            out[frame * 2 + ch] = (sample->flg & XMP_SAMPLE_16BIT)
                ? ((const int16_t *)sample->data)[index]
                : ((const int8_t *)sample->data)[index] * 256;
        }
        preview_phase += 8363;
        if (preview_phase / AUDIO_RATE >= (uint64_t)sample->len) {
            preview_sample = NULL;
            break;
        }
    }
}

/* Check every tracker tick before copying its PCM. A jump or pattern
 * break can leave the chosen order in the middle of an SDL buffer. */
static void render_pattern_preview(Uint8 *out, int bytes)
{
    gboolean retried = FALSE;
    while (bytes > 0) {
        if (!frame_remaining) {
            struct xmp_frame_info frame;
            int rc = xmp_play_frame(pattern_ctx);
            xmp_get_frame_info(pattern_ctx, &frame);
            if (rc < 0 || frame.pos != preview_order || frame.loop_count ||
                !frame.buffer || frame.buffer_size <= 0) {
                if (pattern_loop && !retried) {
                    xmp_restart_module(pattern_ctx);
                    xmp_set_position(pattern_ctx, preview_order);
                    retried = TRUE;
                    continue;
                }
                pattern_active = FALSE;
                break;
            }
            frame_pcm = frame.buffer;
            frame_remaining = frame.buffer_size;
            preview_row = frame.row;
            retried = FALSE;
        }
        int n = MIN(bytes, frame_remaining);
        memcpy(out, frame_pcm, n);
        frame_pcm += n;
        frame_remaining -= n;
        out += n;
        bytes -= n;
    }
}

#include "remote/audio-buffer.inc"

static void audio_callback(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    memset(stream, 0, len);

    if (pattern_active) {
        render_pattern_preview(stream, len);
    } else if (preview_sample) {
        render_sample_preview((int16_t *)stream, len / (2 * sizeof(int16_t)));
    } else if (!playing || audio_ended) {
        return;
    } else if (playback_mode == PLAYBACK_MODULE) {
        if (!module_loaded || !player_started)
            return;

        int rc = xmp_play_buffer(ctx, stream, len, 0);

        if (rc == -XMP_END) {
            audio_ended = 1;
            playing = 0;
        }
    } else if (playback_mode == PLAYBACK_RADIO ||
               file_audio_mode() ||
               playback_mode == PLAYBACK_ZX ||
               playback_mode == PLAYBACK_UADE) {
        int16_t *out = (int16_t *)stream;
        int requested_frames = len / (int)(2 * sizeof(int16_t));
        int copied_frames = 0;

        while (copied_frames < requested_frames &&
               audio_ring_read_pos != audio_ring_write_pos) {
            unsigned int slot = audio_ring_read_pos;
            out[copied_frames * 2] = audio_ring[slot * 2];
            out[copied_frames * 2 + 1] = audio_ring[slot * 2 + 1];
            audio_ring_read_pos = (slot + 1) % AUDIO_BUFFER_FRAMES;
            copied_frames++;
        }

        ffmpeg_position_frames += copied_frames;

        if (copied_frames < requested_frames &&
            SDL_AtomicGet(&ffmpeg_decode_finished) &&
            audio_ring_read_pos == audio_ring_write_pos) {
            audio_ended = 1;
            playing = 0;
        }
    } else if (playback_mode == PLAYBACK_SID) {
        int requested_frames = len / (int)(2 * sizeof(int16_t));
        int got = sid_audio ? sid_audio_read(sid_audio,
                                              (int16_t *)stream,
                                              requested_frames) : 0;
        if (got <= 0) {
            audio_ended = 1;
            playing = 0;
        }
    } else if (playback_mode == PLAYBACK_MIDI) {
        int requested_frames = len / (int)(2 * sizeof(int16_t));
        int got = midi_audio ? midi_audio_read(midi_audio,
                                               (int16_t *)stream,
                                               requested_frames) : 0;
        if (got <= 0) {
            audio_ended = 1;
            playing = 0;
        }
    } else {
        return;
    }

    /* One shared post-processing path for every playback engine. */
    xmp_eq_process_s16(&equalizer, (int16_t *)stream,
                       len / (int)(2 * sizeof(int16_t)));

    /* Send a separate PCM copy before desktop volume adjustment. */
    remote_pcm_push((const int16_t *)stream,
                    (size_t)len / (2 * sizeof(int16_t)));

    /* Route audio exclusively to the connected phone. */
    gboolean phone_audio_active = atomic_load_explicit(
        &remote_pcm_enabled, memory_order_acquire);

    /* Apply master volume after the EQ. */
    int16_t *volume_pcm = (int16_t *)stream;
    int pcm_samples = len / (int)sizeof(int16_t);
    if (!phone_audio_active && master_volume < 100) {
        for (int i = 0; i < pcm_samples; i++)
            volume_pcm[i] = (int16_t)(((int32_t)volume_pcm[i] * master_volume) / 100);
    }

    /* The Vis tab consumes a bounded, nonblocking copy of the final PCM. */
    modulez_vis_pcm_push((const int16_t *)stream,
                         (size_t)len / (2 * sizeof(int16_t)));

    /* Capture mono samples for the visualizer; audio is S16 stereo. */
    const int16_t *pcm = (const int16_t *)stream;
    int sample_count = len / (int)(2 * sizeof(int16_t));

    for (int i = 0; i < sample_count; i++) {
        int mono = ((int)pcm[i * 2] + (int)pcm[i * 2 + 1]) / 2;
        viz_ring[viz_write_pos] = (int16_t)mono;
        viz_write_pos = (viz_write_pos + 1) % VIZ_RING_SIZE;
    }

    /* Silence only the desktop output, after visualizer capture. */
    if (phone_audio_active)
        memset(stream, 0, len);
}

static int last_audible_volume = 100;

static void update_mute_button(GtkAdjustment *level, GtkButton *button)
{
    int volume = (int)gtk_adjustment_get_value(level);
    if (volume > 0)
        last_audible_volume = volume;
    const char *label = volume > 0 ? "Mute" : "Unmute";
    if (g_strcmp0(gtk_button_get_label(button), label))
        gtk_button_set_label(button, label);
}

static void toggle_mute(GtkButton *button, GtkAdjustment *level)
{
    (void)button;
    gtk_adjustment_set_value(level, gtk_adjustment_get_value(level) > 0
                                   ? 0 : last_audible_volume);
}

static GtkWidget *player_mute_button_new(GtkRange *volume)
{
    GtkAdjustment *level = gtk_range_get_adjustment(volume);
    GtkWidget *button = gtk_button_new();
    g_signal_connect_object(level, "value-changed", G_CALLBACK(update_mute_button), button, 0);
    g_signal_connect_object(button, "clicked", G_CALLBACK(toggle_mute), level, 0);
    update_mute_button(level, GTK_BUTTON(button));
    return button;
}

static void on_volume_changed(GtkRange *range, gpointer user_data)
{
    (void)user_data;
    int volume = (int)gtk_range_get_value(range);
    if (audio_device) SDL_LockAudioDevice(audio_device);
    master_volume = volume;
    if (audio_device) SDL_UnlockAudioDevice(audio_device);
}

static void update_play_button(void)
{

    if (playlist_view)
        gtk_widget_queue_draw(playlist_view);

    gtk_widget_set_visible(stop_button, playback_mode != PLAYBACK_RADIO);
    gtk_button_set_label(GTK_BUTTON(play_button),
                         playing ? (playback_mode == PLAYBACK_RADIO ? "■  Stop" : "❚❚  Pause") : "▶  Play");
    if (title_label)
        xmp_tray_icon_update(tray_icon, playing,
                             gtk_label_get_text(GTK_LABEL(title_label)));
}

static void set_status(const char *message)
{
    gtk_label_set_text(GTK_LABEL(status_label), message);
    if (title_label)
        xmp_tray_icon_update(tray_icon, playing,
                             gtk_label_get_text(GTK_LABEL(title_label)));
}

static void update_sample_details(int index)
{
    if (!module_loaded || index < 0)
        return;

    struct xmp_module *mod = NULL;
    struct xmp_module_info mi;
    xmp_get_module_info(ctx, &mi);
    mod = mi.mod;

    if (!mod || index >= mod->smp)
        return;

    struct xmp_sample *smp = &mod->xxs[index];
    char text[768];
    char flags[256] = "";

    if (smp->flg & XMP_SAMPLE_LOOP)
        strcat(flags, "Looping, ");
    if (smp->flg & XMP_SAMPLE_LOOP_BIDIR)
        strcat(flags, "Bidirectional loop, ");
    if (smp->flg & XMP_SAMPLE_LOOP_REVERSE)
        strcat(flags, "Reverse, ");
    if (smp->flg & XMP_SAMPLE_16BIT)
        strcat(flags, "16-bit, ");
    if (smp->flg & XMP_SAMPLE_STEREO)
        strcat(flags, "Stereo, ");

    if (flags[0]) {
        flags[strlen(flags) - 2] = '\0';
    } else {
        strcpy(flags, "No special flags");
    }

    snprintf(text, sizeof(text),
             "Sample %d: %s\n"
             "Length: %d bytes\n"
             "Loop start: %d\n"
             "Loop end: %d\n"
             "Flags: %s",
             index + 1,
             smp->name[0] ? smp->name : "(unnamed sample)",
             smp->len, smp->lps, smp->lpe, flags);

    gtk_label_set_text(GTK_LABEL(sample_details_label), text);
}

static gboolean on_sample_waveform_draw(GtkWidget *widget,
                                        cairo_t *cr, gpointer data)
{
    (void)data;

    GtkAllocation allocation;
    gtk_widget_get_allocation(widget, &allocation);
    int width = allocation.width;
    int height = allocation.height;

    if (width <= 1 || height <= 1)
        return FALSE;

    /* Follow the active Modulez appearance settings. */
    gdk_cairo_set_source_rgba(cr, &waveform_theme_background);
    cairo_paint(cr);

    double center = height / 2.0;
    cairo_set_source_rgba(cr,
        eq_theme_accent.red, eq_theme_accent.green,
        eq_theme_accent.blue, 0.35);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, 0, center);
    cairo_line_to(cr, width, center);
    cairo_stroke(cr);

    if (!module_loaded || !ctx)
        return FALSE;

    struct xmp_module_info mi;
    xmp_get_module_info(ctx, &mi);

    if (!mi.mod || selected_sample < 0 ||
        selected_sample >= mi.mod->smp || !mi.mod->xxs)
        return FALSE;

    struct xmp_sample *smp = &mi.mod->xxs[selected_sample];
    if (!smp->data || smp->len <= 0)
        return FALSE;

    int stereo = !!(smp->flg & XMP_SAMPLE_STEREO);
    int stride = stereo ? 2 : 1;
    int count = smp->len;
    double amplitude = height * 0.43;

    /* Shade the loop range when it is valid. */
    if ((smp->flg & XMP_SAMPLE_LOOP) &&
        smp->lps >= 0 && smp->lpe > smp->lps &&
        smp->lpe <= count) {
        double x1 = (double)smp->lps / count * width;
        double x2 = (double)smp->lpe / count * width;
        cairo_set_source_rgba(cr,
            eq_theme_accent.red, eq_theme_accent.green,
            eq_theme_accent.blue, 0.18);
        cairo_rectangle(cr, x1, 0, x2 - x1, height);
        cairo_fill(cr);
    }

    gdk_cairo_set_source_rgba(cr, &eq_theme_accent);
    cairo_set_line_width(cr, 1.0);

    for (int x = 0; x < width; x++) {
        int first = (int)((int64_t)x * count / width);
        int last = (int)((int64_t)(x + 1) * count / width);

        if (first >= count)
            first = count - 1;
        if (last <= first)
            last = first + 1;
        if (last > count)
            last = count;

        double low = 1.0;
        double high = -1.0;

        for (int i = first; i < last; i++) {
            double value;

            if (smp->flg & XMP_SAMPLE_16BIT) {
                const int16_t *pcm = (const int16_t *)smp->data;
                value = pcm[(int64_t)i * stride] / 32768.0;
            } else {
                const int8_t *pcm = (const int8_t *)smp->data;
                value = pcm[(int64_t)i * stride] / 128.0;
            }

            if (value < low)
                low = value;
            if (value > high)
                high = value;
        }

        cairo_move_to(cr, x + 0.5, center - high * amplitude);
        cairo_line_to(cr, x + 0.5, center - low * amplitude);
    }

    cairo_stroke(cr);
    return FALSE;
}

static struct xmp_sample *selected_pcm_sample(void)
{
    if (!module_loaded || playback_mode != PLAYBACK_MODULE)
        return NULL;
    struct xmp_module_info info;
    xmp_get_module_info(ctx, &info);
    if (!info.mod || !info.mod->xxs || selected_sample < 0 ||
        selected_sample >= info.mod->smp)
        return NULL;
    struct xmp_sample *sample = &info.mod->xxs[selected_sample];
    return sample->data && sample->len > 0 && !(sample->flg & XMP_SAMPLE_SYNTH)
        ? sample : NULL;
}

static void refresh_sample_preview_button(void)
{
    SDL_LockAudioDevice(audio_device);
    gboolean active = preview_sample != NULL;
    gboolean stop = active && preview_index == selected_sample;
    SDL_UnlockAudioDevice(audio_device);
    gtk_button_set_label(GTK_BUTTON(sample_preview_button),
                         stop ? "■ Stop Preview" : "▶ Play Sample");
    gtk_widget_set_sensitive(sample_preview_button, selected_pcm_sample() != NULL);
    if (preview_button_active && !active && !playing && !pattern_ctx)
        SDL_PauseAudioDevice(audio_device, 1);
    preview_button_active = active;
}

static void preview_selected_sample(gboolean toggle)
{
    struct xmp_sample *sample = selected_pcm_sample();
    if (!sample)
        return;
    close_pattern_preview();
    SDL_LockAudioDevice(audio_device);
    if (toggle && preview_sample && preview_index == selected_sample) {
        preview_sample = NULL;
    } else {
        preview_sample = sample;
        preview_index = selected_sample;
        preview_phase = 0;
    }
    if (preview_sample)
        preview_button_active = TRUE;
    gboolean audible = preview_sample || playing;
    SDL_UnlockAudioDevice(audio_device);
    SDL_PauseAudioDevice(audio_device, !audible);
    refresh_sample_preview_button();
}

static void on_sample_preview(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    preview_selected_sample(TRUE);
}

static void on_sample_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)data;
    gtk_list_box_select_row(box, row);
    preview_selected_sample(FALSE);
}

static void on_sample_selected(GtkListBox *box, GtkListBoxRow *row,
                               gpointer data)
{
    (void)box;
    (void)data;

    if (!row)
        return;

    selected_sample = gtk_list_box_row_get_index(row);
    update_sample_details(selected_sample);
    refresh_sample_preview_button();

    if (sample_waveform_area)
        gtk_widget_queue_draw(sample_waveform_area);
}

static void populate_sample_browser(void)
{
    if (!sample_list || !sample_details_label || !module_comments_view)
        return;

    GList *children = gtk_container_get_children(GTK_CONTAINER(sample_list));
    for (GList *it = children; it; it = it->next)
        gtk_widget_destroy(GTK_WIDGET(it->data));
    g_list_free(children);

    gtk_label_set_text(GTK_LABEL(sample_details_label),
                       "Load a module to inspect its samples.");

    GtkTextBuffer *buffer =
        gtk_text_view_get_buffer(GTK_TEXT_VIEW(module_comments_view));
    gtk_text_buffer_set_text(buffer, "", -1);

    refresh_sample_preview_button();
    if (!module_loaded)
        return;

    struct xmp_module_info mi;
    xmp_get_module_info(ctx, &mi);

    if (mi.mod) {
        for (int i = 0; i < mi.mod->smp; i++) {
            struct xmp_sample *smp = &mi.mod->xxs[i];
            char name[160];

            snprintf(name, sizeof(name), "%02d  %s",
                     i + 1,
                     smp->name[0] ? smp->name : "(unnamed sample)");

            GtkWidget *label = gtk_label_new(name);
            gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
            gtk_widget_set_margin_start(label, 6);
            gtk_widget_set_margin_end(label, 6);
            gtk_widget_set_margin_top(label, 3);
            gtk_widget_set_margin_bottom(label, 3);
            gtk_list_box_insert(GTK_LIST_BOX(sample_list), label, -1);
        }

        if (mi.mod->smp > 0) {
            selected_sample = 0;
            gtk_widget_show_all(sample_list);
            gtk_list_box_select_row(GTK_LIST_BOX(sample_list),
                                    gtk_list_box_get_row_at_index(
                                        GTK_LIST_BOX(sample_list), 0));
            update_sample_details(0);
        } else {
            gtk_label_set_text(GTK_LABEL(sample_details_label),
                               "This module contains no samples.");
        }
    }

    if (mi.comment && mi.comment[0]) {
        gtk_text_buffer_set_text(buffer, mi.comment, -1);
    } else {
        gtk_text_buffer_set_text(
            buffer, "This module contains no embedded comments.", -1);
    }
}

static int open_file_audio(const char *filename)
{
    artwork_request(NULL, NULL);
    char error_text[512] = "";

    if (!filename || !*filename || !audio_device || !ctx)
        return 0;

    stop_ffmpeg_decoder();
    SDL_PauseAudioDevice(audio_device, 1);
    SDL_LockAudioDevice(audio_device);

    playing = 0;
    audio_ended = 0;
    stopped = 0;
    playback_mode = PLAYBACK_NONE;

    if (player_started) {
        xmp_end_player(ctx);
        player_started = 0;
    }

    if (module_loaded) {
        xmp_release_module(ctx);
        module_loaded = 0;
    }
    if (sid_audio) {
        sid_audio_close(sid_audio);
        sid_audio = NULL;
    }
    if (midi_audio) {
        midi_audio_close(midi_audio);
        midi_audio = NULL;
    }

    SDL_UnlockAudioDevice(audio_device);

    if (adlib_is_path(filename) || adlib_is_fm_s3m(filename))
        adlib_audio = adlib_audio_open(filename);
    if (!adlib_audio)
        ffmpeg_audio = ffmpeg_audio_open(filename, error_text, sizeof(error_text));
    if (!ffmpeg_audio && !adlib_audio) {
        set_status(error_text[0] ? error_text : "Unsupported audio file.");
        gtk_label_set_text(GTK_LABEL(title_label), "Unable to open audio");
        update_play_button();
        return 0;
    }

    ffmpeg_duration_ms = adlib_audio ? adlib_audio_duration_ms(adlib_audio)
                                    : ffmpeg_audio_duration_ms(ffmpeg_audio);
    ffmpeg_position_frames = 0;
    SDL_AtomicSet(&decoder_stop, 0);
    SDL_AtomicSet(&ffmpeg_decode_finished, 0);
    SDL_AtomicSet(&ffmpeg_decode_error, 0);

    /* Copy tags before ownership of the FFmpeg context passes to the decoder. */
    g_free(file_tag_title);
    g_free(file_tag_artist);
    file_tag_title = ffmpeg_audio ? g_strdup(ffmpeg_audio_tag(ffmpeg_audio, "title")) : NULL;
    file_tag_artist = ffmpeg_audio ? g_strdup(ffmpeg_audio_tag(ffmpeg_audio, "artist")) : NULL;
    g_autofree gchar *track_album = ffmpeg_audio
        ? g_strdup(ffmpeg_audio_tag(ffmpeg_audio, "album")) : NULL;

    g_autofree gchar *track_date = ffmpeg_audio
        ? g_strdup(ffmpeg_audio_tag(ffmpeg_audio, "date")) : NULL;

    if ((!track_date || !*track_date) && ffmpeg_audio) {
        g_free(track_date);
        track_date = g_strdup(ffmpeg_audio_tag(ffmpeg_audio, "year"));
    }

    unsigned long cover_bytes = 0;
    const uint8_t *cover_data =
        ffmpeg_audio_cover(ffmpeg_audio, &cover_bytes);

    GBytes *embedded_cover = cover_data && cover_bytes
        ? g_bytes_new(cover_data, cover_bytes) : NULL;

    decoder_thread = SDL_CreateThread(decoder_thread_fn,
                                      "ffmpeg-decoder", NULL);
    if (!decoder_thread) {
        g_clear_pointer(&embedded_cover, g_bytes_unref);
        snprintf(error_text, sizeof(error_text),
                 "Could not start decoder thread: %s", SDL_GetError());
        adlib_audio_close(adlib_audio);
        adlib_audio = NULL;
        if (ffmpeg_audio) ffmpeg_audio_close(ffmpeg_audio);
        ffmpeg_audio = NULL;
        set_status(error_text);
        return 0;
    }

    playback_mode = adlib_audio ? PLAYBACK_ADLIB : PLAYBACK_FFMPEG;
    g_strlcpy(current_file, filename, sizeof(current_file));
    artwork_request(filename, embedded_cover);
    g_clear_pointer(&embedded_cover, g_bytes_unref);

    char *base = g_path_get_basename(filename);
    gtk_label_set_text(GTK_LABEL(title_label), base ? base : "Audio file");
    gtk_label_set_text(GTK_LABEL(format_label), adlib_audio ? "AdLib (AdPlug OPL3)" : "Audio file (FFmpeg)");
    gtk_label_set_text(GTK_LABEL(channels_label), "Stereo    44100 Hz");
    set_audio_track_details(filename,
        file_tag_artist, track_album, track_date);
    gtk_label_set_text(GTK_LABEL(time_label), "00:00");

    gtk_widget_set_sensitive(seek_scale, TRUE);
    updating_seek = 1;
    gtk_range_set_range(GTK_RANGE(seek_scale), 0,
                        ffmpeg_duration_ms > 0 ? ffmpeg_duration_ms : 1);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;

    if (base)
        g_free(base);

    if (scope_area)
        gtk_widget_queue_draw(scope_area);
    if (pattern_area)
        gtk_widget_queue_draw(pattern_area);
    if (visualizer_area)
        gtk_widget_queue_draw(visualizer_area);
    if (eq_graph_area)
        gtk_widget_queue_draw(eq_graph_area);

    update_play_button();
    set_status("Audio file loaded");
    return 1;
}

static void on_play(GtkButton *button, gpointer data);
static void on_stop(GtkButton *button, gpointer data);

static void start_radio_source(guint id, const char *name, const char *url,
                               const char *uuid)
{
    if (!audio_device || !ctx || (!name && id >= G_N_ELEMENTS(radio_stations))) return;
    /* Duplicate before stopping: restart may pass the current owned strings. */
    gchar *new_name = g_strdup(name), *new_url = g_strdup(url), *new_uuid = g_strdup(uuid);
    stop_ffmpeg_decoder();
    g_free(radio_dynamic_name);
    g_free(radio_dynamic_url);
    g_free(radio_dynamic_uuid);
    radio_dynamic_name = new_name;
    radio_dynamic_url = new_url;
    radio_dynamic_uuid = new_uuid;
    radio_active = id;
    radio_dynamic_station.name = new_name;
    radio_dynamic_station.url = new_url;
    zx_cancel_pending();
    zx_remove_active();
    SDL_LockAudioDevice(audio_device);
    playing = stopped = audio_ended = 0;
    playback_mode = PLAYBACK_RADIO;
    if (player_started) { xmp_end_player(ctx); player_started = 0; }
    if (module_loaded) { xmp_release_module(ctx); module_loaded = 0; }
    if (sid_audio) { sid_audio_close(sid_audio); sid_audio = NULL; }
    if (midi_audio) { midi_audio_close(midi_audio); midi_audio = NULL; }
    xmp_eq_reset_history(&equalizer);
    SDL_UnlockAudioDevice(audio_device);
    current_file[0] = '\0';
        artwork_request(NULL, NULL);
    populate_sample_browser();
    if (scope_area) gtk_widget_set_size_request(scope_area, 620, SCOPE_ROW_HEIGHT);
    gtk_label_set_text(GTK_LABEL(title_label), radio_name);
    gtk_label_set_text(GTK_LABEL(format_label), "Live radio (FFmpeg)");
    gtk_label_set_text(GTK_LABEL(channels_label), "Stereo    44100 Hz");
    set_track_details(radio_url);
    gtk_label_set_text(GTK_LABEL(time_label), "LIVE");
    gtk_widget_set_sensitive(seek_scale, FALSE);
    updating_seek = 1;
    gtk_range_set_range(GTK_RANGE(seek_scale), 0, 1);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;
    g_mutex_lock(&radio_mutex);
    radio_title[0] = radio_error[0] = '\0';
    g_mutex_unlock(&radio_mutex);
    SDL_AtomicSet(&decoder_stop, 0);
    decoder_thread = SDL_CreateThread(radio_worker, "radio-decoder", (void *)(radio_dynamic_name ? &radio_dynamic_station : &radio_stations[id]));
    if (!decoder_thread) {
        stopped = 1;
        set_status("Could not start radio decoder");
        gtk_label_set_text(GTK_LABEL(radio_status_label), "Could not start decoder");
        update_play_button();
        return;
    }
#ifdef ENABLE_WAV_EXPORT
    gtk_widget_set_sensitive(record_button, TRUE);
#endif
    SDL_LockAudioDevice(audio_device);
    playing = 1;
    SDL_UnlockAudioDevice(audio_device);
    SDL_PauseAudioDevice(audio_device, 0);
    gtk_label_set_text(GTK_LABEL(radio_status_label), "Connecting…");
    gchar *message = g_strdup_printf("Connecting to %s…", radio_name);
    set_status(message);
    g_free(message);
    radio_mark_active("Connecting");
    update_play_button();
}

static void start_radio_station(guint id)
{
    start_radio_source(id, NULL, NULL, NULL);
}

static void start_radio(void)
{
    start_radio_source(radio_active, radio_dynamic_name, radio_dynamic_url, radio_dynamic_uuid);
}

static gboolean radio_selected(guint *id)
{
    GtkTreeModel *model;
    GtkTreeIter iter;
    if (!radio_view || !gtk_tree_selection_get_selected(
            gtk_tree_view_get_selection(GTK_TREE_VIEW(radio_view)), &model, &iter))
        return FALSE;
    gtk_tree_model_get(model, &iter, RADIO_ID, id, -1);
    return *id < G_N_ELEMENTS(radio_stations);
}

static void on_radio_selection(GtkTreeSelection *selection, gpointer data)
{
    (void)selection; (void)data;
    guint id;
    gboolean selected = radio_selected(&id);
    gtk_widget_set_sensitive(radio_play_button, selected);
    gtk_widget_set_sensitive(radio_website, selected);
    if (selected)
        gtk_link_button_set_uri(GTK_LINK_BUTTON(radio_website), radio_stations[id].website);
}

static void on_radio_play(GtkButton *button, gpointer data)
{
    (void)button; (void)data;
    guint id;
    if (radio_selected(&id)) start_radio_station(id);
}

static void on_radio_activated(GtkTreeView *view, GtkTreePath *path,
                               GtkTreeViewColumn *column, gpointer data)
{
    (void)column; (void)data;
    GtkTreeModel *model = gtk_tree_view_get_model(view);
    GtkTreeIter iter;
    guint id;
    if (gtk_tree_model_get_iter(model, &iter, path)) {
        gtk_tree_model_get(model, &iter, RADIO_ID, &id, -1);
        start_radio_station(id);
    }
}

static gboolean radio_visible(GtkTreeModel *model, GtkTreeIter *iter, gpointer data)
{
    (void)data;
    if (!radio_query || !*radio_query) return TRUE;
    guint id;
    gtk_tree_model_get(model, iter, RADIO_ID, &id, -1);
    const RadioStation *station = &radio_stations[id];
    gchar *text = g_strdup_printf("%s %s %s", station->name, station->genre, station->quality);
    gchar *folded = g_utf8_casefold(text, -1);
    gboolean match = strstr(folded, radio_query) != NULL;
    g_free(folded);
    g_free(text);
    return match;
}

static void on_radio_search(GtkEditable *entry, gpointer data)
{
    (void)data;
    g_free(radio_query);
    radio_query = g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(entry)), -1);
    gtk_tree_model_filter_refilter(radio_filter);
}


/* Radio Browser search runs off the GTK thread, including DNS and HTTP. */
static const char *world_json_string(JsonObject *obj, const char *key)
{
    JsonNode *node = json_object_get_member(obj, key);
    return node && JSON_NODE_HOLDS_VALUE(node) &&
        json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "";
}

static gboolean world_http_url(const char *url)
{
    return url && (g_str_has_prefix(url, "https://") || g_str_has_prefix(url, "http://"));
}

static void world_search_worker(GTask *task, gpointer source, gpointer data,
                                GCancellable *cancel)
{
    (void)source;
    const gchar *query = data;
    GResolver *resolver = g_resolver_get_default();
    GList *targets = g_resolver_lookup_service(resolver, "api", "tcp",
                                               "radio-browser.info", cancel, NULL);
    g_object_unref(resolver);
    GPtrArray *hosts = g_ptr_array_new_with_free_func(g_free);
    for (GList *l = targets; l; l = l->next) {
        const gchar *host = g_srv_target_get_hostname(l->data);
        if (host && *host) g_ptr_array_add(hosts, g_strdup(host));
    }
    g_resolver_free_targets(targets);
    if (!hosts->len) g_ptr_array_add(hosts, g_strdup("de1.api.radio-browser.info"));
    SoupSession *session = soup_session_new_with_options("timeout", 12u,
        "user-agent", "ModulezPlayer/" MODULEZ_VERSION, NULL);
    guint first = g_random_int_range(0, hosts->len);
    for (guint i = 0; i < hosts->len && !g_cancellable_is_cancelled(cancel); ++i) {
        const gchar *host = g_ptr_array_index(hosts, (first + i) % hosts->len);
        gchar *url = g_strdup_printf("https://%s/json/stations/search?%s", host, query);
        SoupMessage *msg = soup_message_new("GET", url);
        g_free(url);
        if (!msg) continue;
        GBytes *bytes = soup_session_send_and_read(session, msg, cancel, NULL);
        if (bytes && SOUP_STATUS_IS_SUCCESSFUL(soup_message_get_status(msg))) {
            gsize len;
            const gchar *body = g_bytes_get_data(bytes, &len);
            JsonParser *parser = json_parser_new();
            if (json_parser_load_from_data(parser, body, len, NULL) &&
                JSON_NODE_HOLDS_ARRAY(json_parser_get_root(parser))) {
                g_object_unref(parser);
                g_object_unref(msg);
                g_object_unref(session);
                g_ptr_array_unref(hosts);
                g_task_return_pointer(task, bytes, (GDestroyNotify)g_bytes_unref);
                return;
            }
            g_object_unref(parser);
        }
        if (bytes) g_bytes_unref(bytes);
        g_object_unref(msg);
    }
    g_object_unref(session);
    g_ptr_array_unref(hosts);
    if (!g_task_return_error_if_cancelled(task))
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED,
                                "Radio Browser unavailable. Try searching again.");
}

static void world_search_complete(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source; (void)data;
    GTask *task = G_TASK(result);
    GError *error = NULL;
    GBytes *bytes = g_task_propagate_pointer(task, &error);
    if (world_closing || g_task_get_cancellable(task) != world_cancel) goto done;
    g_clear_object(&world_cancel);
    if (!bytes) {
        gtk_label_set_text(GTK_LABEL(world_status), error ? error->message : "Search failed");
        gtk_widget_set_sensitive(world_prev, world_offset > 0);
        gtk_widget_set_sensitive(world_next, FALSE);
        goto done;
    }
    gsize len;
    const gchar *body = g_bytes_get_data(bytes, &len);
    JsonParser *parser = json_parser_new();
    if (!json_parser_load_from_data(parser, body, len, NULL)) {
        gtk_label_set_text(GTK_LABEL(world_status), "Invalid directory response");
        g_object_unref(parser);
        goto done;
    }
    JsonArray *array = json_node_get_array(json_parser_get_root(parser));
    guint count = json_array_get_length(array), shown = 0;
    gtk_list_store_clear(world_store);
    for (guint i = 0; i < count; ++i) {
        JsonNode *node = json_array_get_element(array, i);
        if (!JSON_NODE_HOLDS_OBJECT(node)) continue;
        JsonObject *obj = json_node_get_object(node);
        const char *name = world_json_string(obj, "name");
        const char *uuid = world_json_string(obj, "stationuuid");
        const char *url = world_json_string(obj, "url_resolved");
        if (!world_http_url(url)) url = world_json_string(obj, "url");
        if (!*name || !*uuid || !world_http_url(url)) continue;
        const char *codec = world_json_string(obj, "codec");
        JsonNode *bit = json_object_get_member(obj, "bitrate");
        gint64 bitrate = bit && JSON_NODE_HOLDS_VALUE(bit) &&
            json_node_get_value_type(bit) == G_TYPE_INT64 ? json_node_get_int(bit) : 0;
        gchar *quality = bitrate > 0 ? g_strdup_printf("%s %" G_GINT64_FORMAT " kbps", codec, bitrate) : g_strdup(codec);
        GtkTreeIter iter;
        gtk_list_store_append(world_store, &iter);
        gtk_list_store_set(world_store, &iter, WORLD_NAME, name,
            WORLD_COUNTRY, world_json_string(obj, "countrycode"),
            WORLD_TAGS, world_json_string(obj, "tags"), WORLD_QUALITY, quality,
            WORLD_URL, url, WORLD_WEBSITE, world_json_string(obj, "homepage"),
            WORLD_UUID, uuid, WORLD_STATE, "", -1);
        g_free(quality);
        ++shown;
    }
    g_object_unref(parser);
    gchar *message = g_strdup_printf("%u stations • Page %u", shown, world_offset / WORLD_LIMIT + 1);
    gtk_label_set_text(GTK_LABEL(world_status), message);
    g_free(message);
    gtk_widget_set_sensitive(world_next, count >= WORLD_LIMIT);
    gtk_widget_set_sensitive(world_prev, world_offset > 0);
    if (playback_mode == PLAYBACK_RADIO && !stopped)
        radio_mark_active(SDL_AtomicGet(&radio_retry_delay) ? "Reconnecting" :
            SDL_AtomicGet(&radio_ready) ? "Playing" : "Connecting");
done:
    if (bytes) g_bytes_unref(bytes);
    g_clear_error(&error);
}

static void world_request(void)
{
    ++world_generation;
    if (world_cancel) g_cancellable_cancel(world_cancel);
    g_clear_object(&world_cancel);
    world_cancel = g_cancellable_new();
    gchar *query = g_strdup_printf("hidebroken=true&order=votes&reverse=true%s&offset=%u&limit=%u",
                                   world_params, world_offset, WORLD_LIMIT);
    gtk_list_store_clear(world_store);
    gtk_label_set_text(GTK_LABEL(world_status), "Searching Radio Browser…");
    gtk_widget_set_sensitive(world_next, FALSE);
    gtk_widget_set_sensitive(world_prev, FALSE);
    GTask *task = g_task_new(NULL, world_cancel, world_search_complete, NULL);
    g_task_set_task_data(task, query, g_free);
    g_task_run_in_thread(task, world_search_worker);
    g_object_unref(task);
}

static void world_search_page(guint offset)
{
    gchar *name = g_uri_escape_string(gtk_entry_get_text(GTK_ENTRY(world_name)), NULL, FALSE);
    gchar *country = g_ascii_strup(gtk_entry_get_text(GTK_ENTRY(world_country)), -1);
    g_strstrip(country);
    gchar *cc = g_uri_escape_string(country, NULL, FALSE);
    gchar *tag = g_uri_escape_string(gtk_entry_get_text(GTK_ENTRY(world_tag)), NULL, FALSE);
    g_free(world_params);
    world_params = g_strdup_printf("%s%s%s%s%s%s",
        *name ? "&name=" : "", name, *cc ? "&countrycode=" : "", cc,
        *tag ? "&tag=" : "", tag);
    g_free(name); g_free(country); g_free(cc); g_free(tag);
    world_offset = offset;
    world_request();
}

static void on_world_search(GtkWidget *widget, gpointer data)
{
    (void)widget; (void)data;
    world_search_page(0);
}

static void on_world_page(GtkButton *button, gpointer data)
{
    (void)button;
    if (!world_params) return;
    if (GPOINTER_TO_INT(data) > 0) world_offset += WORLD_LIMIT;
    else world_offset = world_offset >= WORLD_LIMIT ? world_offset - WORLD_LIMIT : 0;
    world_request();
}

static void on_world_selection(GtkTreeSelection *selection, gpointer data)
{
    (void)data;
    GtkTreeModel *model; GtkTreeIter iter;
    gboolean selected = gtk_tree_selection_get_selected(selection, &model, &iter);
    gchar *website = NULL;
    if (selected) gtk_tree_model_get(model, &iter, WORLD_WEBSITE, &website, -1);
    gtk_widget_set_sensitive(world_play, selected);
    gtk_widget_set_sensitive(world_website, world_http_url(website));
    if (world_http_url(website)) gtk_link_button_set_uri(GTK_LINK_BUTTON(world_website), website);
    g_free(website);
}

static void world_play_iter(GtkTreeModel *model, GtkTreeIter *iter)
{
    gchar *name = NULL, *url = NULL, *uuid = NULL;
    gtk_tree_model_get(model, iter, WORLD_NAME, &name, WORLD_URL, &url, WORLD_UUID, &uuid, -1);
    if (name && world_http_url(url)) start_radio_source(0, name, url, uuid);
    g_free(name); g_free(url); g_free(uuid);
}

static void on_world_play(GtkButton *button, gpointer data)
{
    (void)button; (void)data;
    GtkTreeModel *model; GtkTreeIter iter;
    if (gtk_tree_selection_get_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(world_view)), &model, &iter))
        world_play_iter(model, &iter);
}

static void on_world_activated(GtkTreeView *view, GtkTreePath *path,
                               GtkTreeViewColumn *column, gpointer data)
{
    (void)column; (void)data;
    GtkTreeModel *model = gtk_tree_view_get_model(view);
    GtkTreeIter iter;
    if (gtk_tree_model_get_iter(model, &iter, path)) world_play_iter(model, &iter);
}

static void on_save_favorite(GtkButton *button, gpointer data);

static GtkWidget *world_radio_page(void)
{
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    world_name = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(world_name), "Station name (optional)");
    gtk_box_pack_start(GTK_BOX(page), world_name, FALSE, FALSE, 0);
    GtkWidget *filters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    world_country = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(world_country), "Country code (US, GB, DE…)");
    gtk_entry_set_width_chars(GTK_ENTRY(world_country), 16);
    gtk_entry_set_max_length(GTK_ENTRY(world_country), 2);
    world_tag = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(world_tag), "Genre (rock, jazz…)");
    GtkWidget *search = gtk_button_new_with_label("Search");
    gtk_box_pack_start(GTK_BOX(filters), world_country, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(filters), world_tag, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(filters), search, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), filters, FALSE, FALSE, 0);
    world_store = gtk_list_store_new(WORLD_COLS, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    world_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(world_store));
    gtk_widget_set_name(world_view, "radio-view");
    const char *columns[] = {"Station", "Country", "Genre", "Quality", "Status"};
    for (guint i = 0; i < G_N_ELEMENTS(columns); ++i) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
        g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(columns[i], renderer, "text", i, NULL);
        gtk_tree_view_column_set_resizable(column, TRUE);
        gtk_tree_view_column_set_min_width(column, 60);
        gtk_tree_view_column_set_expand(column, i == 0 || i == 2);
        gtk_tree_view_append_column(GTK_TREE_VIEW(world_view), column);
    }
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_size_request(scroll, -1, 120);
    gtk_container_add(GTK_CONTAINER(scroll), world_view);
    gtk_box_pack_start(GTK_BOX(page), scroll, TRUE, TRUE, 0);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    world_play = gtk_button_new_with_label("▶ Play Station");
    world_website = gtk_link_button_new_with_label("https://www.radio-browser.info/", "Station website");
    world_prev = gtk_button_new_with_label("Previous");
    world_next = gtk_button_new_with_label("Next");
    gtk_box_pack_start(GTK_BOX(buttons), world_play, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(buttons), world_website, FALSE, FALSE, 0);
    GtkWidget *favorite = gtk_button_new_with_label("★ Favorite");
    gtk_box_pack_start(GTK_BOX(buttons), favorite, FALSE, FALSE, 0);
    g_signal_connect(favorite, "clicked", G_CALLBACK(on_save_favorite), GINT_TO_POINTER(1));
    gtk_box_pack_end(GTK_BOX(buttons), world_next, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(buttons), world_prev, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), buttons, FALSE, FALSE, 0);
    world_status = gtk_label_new("Search or leave filters blank to browse popular stations.");
    gtk_label_set_line_wrap(GTK_LABEL(world_status), TRUE);
    gtk_box_pack_start(GTK_BOX(page), world_status, FALSE, FALSE, 0);
    GtkWidget *link = gtk_link_button_new_with_label("https://www.radio-browser.info/", "Powered by Radio Browser");
    gtk_box_pack_start(GTK_BOX(page), link, FALSE, FALSE, 0);
    gtk_widget_set_sensitive(world_play, FALSE);
    gtk_widget_set_sensitive(world_website, FALSE);
    gtk_widget_set_sensitive(world_prev, FALSE);
    gtk_widget_set_sensitive(world_next, FALSE);
    g_signal_connect(search, "clicked", G_CALLBACK(on_world_search), NULL);
    g_signal_connect(world_name, "activate", G_CALLBACK(on_world_search), NULL);
    g_signal_connect(world_country, "activate", G_CALLBACK(on_world_search), NULL);
    g_signal_connect(world_tag, "activate", G_CALLBACK(on_world_search), NULL);
    g_signal_connect(world_prev, "clicked", G_CALLBACK(on_world_page), GINT_TO_POINTER(-1));
    g_signal_connect(world_next, "clicked", G_CALLBACK(on_world_page), GINT_TO_POINTER(1));
    g_signal_connect(world_play, "clicked", G_CALLBACK(on_world_play), NULL);
    g_signal_connect(world_view, "row-activated", G_CALLBACK(on_world_activated), NULL);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(world_view)), "changed", G_CALLBACK(on_world_selection), NULL);
    return page;
}

/* Saved stations use stable IDs and copies of the stream URL, never result indices. */
static const gint saved_fields[] = {WORLD_NAME, WORLD_COUNTRY, WORLD_TAGS,
    WORLD_QUALITY, WORLD_URL, WORLD_WEBSITE, WORLD_UUID};
static const char *saved_keys[] = {"name", "country", "genre", "quality", "url", "website", "uuid"};

static void theme_dialog(GtkWidget *dialog);

static void saved_message(const char *text)
{
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "%s", text);
    theme_dialog(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static gboolean saved_write(void)
{
    GKeyFile *key = g_key_file_new();
    for (guint k = 0; k < 2; ++k) {
        GtkTreeModel *model = GTK_TREE_MODEL(saved_stores[k]);
        GtkTreeIter iter;
        guint n = 0;
        for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid;
             valid = gtk_tree_model_iter_next(model, &iter)) {
            gchar *group = g_strdup_printf("%s-%u", k ? "custom" : "favorite", n++);
            for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j) {
                gchar *value = NULL;
                gtk_tree_model_get(model, &iter, saved_fields[j], &value, -1);
                g_key_file_set_string(key, group, saved_keys[j], value ? value : "");
                g_free(value);
            }
            g_free(group);
        }
    }
    gchar *path = player_config_path("radio-stations.ini");
    gchar *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    GError *error = NULL;
    gboolean ok = g_key_file_save_to_file(key, path, &error);
    if (!ok) saved_message(error ? error->message : "Could not save radio stations.");
    g_clear_error(&error); g_free(dir); g_free(path); g_key_file_unref(key);
    return ok;
}

static void saved_load(void)
{
    GKeyFile *key = g_key_file_new();
    gchar *path = player_config_path("radio-stations.ini");
    GError *error = NULL;
    if (g_key_file_load_from_file(key, path, G_KEY_FILE_NONE, &error)) {
        gsize count = 0;
        gchar **groups = g_key_file_get_groups(key, &count);
        for (gsize i = 0; i < count; ++i) {
            guint k;
            if (g_str_has_prefix(groups[i], "favorite-")) k = 0;
            else if (g_str_has_prefix(groups[i], "custom-")) k = 1;
            else continue;
            gchar *values[G_N_ELEMENTS(saved_fields)];
            for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j)
                values[j] = g_key_file_get_string(key, groups[i], saved_keys[j], NULL);
            if (values[0] && *values[0] && world_http_url(values[4]) && values[6] && *values[6]) {
                GtkTreeIter iter;
                gtk_list_store_append(saved_stores[k], &iter);
                for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j)
                    gtk_list_store_set(saved_stores[k], &iter, saved_fields[j], values[j], -1);
                gtk_list_store_set(saved_stores[k], &iter, WORLD_STATE, "", -1);
            }
            for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j) g_free(values[j]);
        }
        g_strfreev(groups);
    } else if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
        g_warning("Saved radio stations: %s", error ? error->message : "Cannot read file");
    }
    g_clear_error(&error); g_free(path); g_key_file_unref(key);
}

static gboolean saved_selected(GtkWidget *view, GtkTreeModel **model, GtkTreeIter *iter)
{
    return gtk_tree_selection_get_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), model, iter);
}

static void on_save_favorite(GtkButton *button, gpointer data)
{
    (void)button;
    gchar *v[G_N_ELEMENTS(saved_fields)] = {NULL};
    if (GPOINTER_TO_INT(data) == 0) {
        guint id;
        if (!radio_selected(&id)) return;
        const RadioStation *r = &radio_stations[id];
        v[0] = g_strdup(r->name); v[2] = g_strdup(r->genre); v[3] = g_strdup(r->quality);
        v[4] = g_strdup(r->url); v[5] = g_strdup(r->website); v[6] = g_strdup_printf("retro:%u", id);
    } else {
        GtkTreeModel *model; GtkTreeIter iter;
        GtkWidget *view = GPOINTER_TO_INT(data) == 1 ? world_view : saved_views[1];
        if (!saved_selected(view, &model, &iter)) return;
        for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j)
            gtk_tree_model_get(model, &iter, saved_fields[j], &v[j], -1);
    }
    GtkTreeModel *model = GTK_TREE_MODEL(saved_stores[0]); GtkTreeIter iter;
    gboolean duplicate = FALSE;
    for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid;
         valid = gtk_tree_model_iter_next(model, &iter)) {
        gchar *uuid = NULL;
        gtk_tree_model_get(model, &iter, WORLD_UUID, &uuid, -1);
        duplicate = g_strcmp0(uuid, v[6]) == 0;
        g_free(uuid); if (duplicate) break;
    }
    if (duplicate) saved_message("Station is already in Favorites.");
    else if (v[6] && world_http_url(v[4])) {
        gtk_list_store_append(saved_stores[0], &iter);
        for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j)
            gtk_list_store_set(saved_stores[0], &iter, saved_fields[j], v[j], -1);
        gtk_list_store_set(saved_stores[0], &iter, WORLD_STATE, "", -1);
        if (saved_write()) saved_message("Station added to Favorites.");
    }
    for (guint j = 0; j < G_N_ELEMENTS(saved_fields); ++j) g_free(v[j]);
}

static void saved_play_iter(GtkTreeModel *model, GtkTreeIter *iter)
{
    gchar *uuid = NULL;
    gtk_tree_model_get(model, iter, WORLD_UUID, &uuid, -1);
    if (uuid && g_str_has_prefix(uuid, "retro:")) {
        guint64 id = g_ascii_strtoull(uuid + 6, NULL, 10);
        if (id < G_N_ELEMENTS(radio_stations)) start_radio_station((guint)id);
    } else world_play_iter(model, iter);
    g_free(uuid);
}
static void on_saved_play(GtkButton *button, gpointer data)
{
    (void)button; GtkTreeModel *model; GtkTreeIter iter;
    if (saved_selected(saved_views[GPOINTER_TO_INT(data)], &model, &iter)) saved_play_iter(model, &iter);
}
static void on_saved_activated(GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *column, gpointer data)
{
    (void)column; (void)data; GtkTreeIter iter;
    GtkTreeModel *model = gtk_tree_view_get_model(view);
    if (gtk_tree_model_get_iter(model, &iter, path)) saved_play_iter(model, &iter);
}
static void on_saved_remove(GtkButton *button, gpointer data)
{
    (void)button; guint k = GPOINTER_TO_INT(data); GtkTreeModel *model; GtkTreeIter iter;
    if (!saved_selected(saved_views[k], &model, &iter)) return;
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO, "Remove the selected saved station?");
    theme_dialog(dialog);
    gint response = gtk_dialog_run(GTK_DIALOG(dialog)); gtk_widget_destroy(dialog);
    if (response == GTK_RESPONSE_YES) { gtk_list_store_remove(saved_stores[k], &iter); saved_write(); }
}

static void on_custom_edit(GtkButton *button, gpointer data)
{
    (void)button; gboolean edit = GPOINTER_TO_INT(data); GtkTreeModel *model; GtkTreeIter iter;
    if (edit && !saved_selected(saved_views[1], &model, &iter)) return;
    GtkWidget *dialog = gtk_dialog_new_with_buttons(edit ? "Edit station" : "Add station", GTK_WINDOW(window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "Cancel", GTK_RESPONSE_CANCEL, "Save", GTK_RESPONSE_OK, NULL);
    theme_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *grid = gtk_grid_new(); gtk_grid_set_row_spacing(GTK_GRID(grid), 8); gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_container_add(GTK_CONTAINER(content), grid);
    const char *labels[] = {"Name", "Stream URL", "Genre", "Website"};
    gint fields[] = {WORLD_NAME, WORLD_URL, WORLD_TAGS, WORLD_WEBSITE};
    GtkWidget *entries[4];
    for (guint i = 0; i < 4; ++i) {
        GtkWidget *label = gtk_label_new(labels[i]); gtk_widget_set_halign(label, GTK_ALIGN_START);
        entries[i] = gtk_entry_new(); gtk_entry_set_width_chars(GTK_ENTRY(entries[i]), 38);
        gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1); gtk_grid_attach(GTK_GRID(grid), entries[i], 1, i, 1, 1);
        if (edit) { gchar *value = NULL; gtk_tree_model_get(model, &iter, fields[i], &value, -1);
            gtk_entry_set_text(GTK_ENTRY(entries[i]), value ? value : ""); g_free(value); }
    }
    gtk_widget_show_all(content);
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
        const char *name = gtk_entry_get_text(GTK_ENTRY(entries[0]));
        const char *url = gtk_entry_get_text(GTK_ENTRY(entries[1]));
        const char *website = gtk_entry_get_text(GTK_ENTRY(entries[3]));
        if (!*name || !world_http_url(url) || (*website && !world_http_url(website))) {
            saved_message("Enter a name and an HTTP or HTTPS stream URL. Website is optional."); continue;
        }
        if (!edit) {
            gchar *id = g_uuid_string_random(); gchar *uuid = g_strconcat("custom:", id, NULL);
            gtk_list_store_append(saved_stores[1], &iter);
            gtk_list_store_set(saved_stores[1], &iter, WORLD_UUID, uuid, WORLD_COUNTRY, "", WORLD_QUALITY, "Auto", WORLD_STATE, "", -1);
            g_free(uuid); g_free(id);
        }
        for (guint i = 0; i < 4; ++i)
            gtk_list_store_set(saved_stores[1], &iter, fields[i], gtk_entry_get_text(GTK_ENTRY(entries[i])), -1);
        saved_write(); break;
    }
    gtk_widget_destroy(dialog);
}

static GtkWidget *saved_radio_page(guint k)
{
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    saved_stores[k] = gtk_list_store_new(WORLD_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget *view = saved_views[k] = gtk_tree_view_new_with_model(GTK_TREE_MODEL(saved_stores[k]));
    gtk_widget_set_name(view, "radio-view");
    const char *labels[] = {"Station", "Genre", "Quality", "Status"};
    gint fields[] = {WORLD_NAME, WORLD_TAGS, WORLD_QUALITY, WORLD_STATE};
    for (guint i = 0; i < 4; ++i) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new(); g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes(labels[i], renderer, "text", fields[i], NULL);
        gtk_tree_view_column_set_resizable(col, TRUE); gtk_tree_view_column_set_min_width(col, 60);
        gtk_tree_view_column_set_expand(col, i < 2); gtk_tree_view_append_column(GTK_TREE_VIEW(view), col);
    }
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL); gtk_widget_set_size_request(scroll, -1, 120);
    gtk_container_add(GTK_CONTAINER(scroll), view); gtk_box_pack_start(GTK_BOX(page), scroll, TRUE, TRUE, 0);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *play = gtk_button_new_with_label("▶ Play Station"), *remove = gtk_button_new_with_label("Remove");
    gtk_box_pack_start(GTK_BOX(buttons), play, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(buttons), remove, FALSE, FALSE, 0);
    g_signal_connect(play, "clicked", G_CALLBACK(on_saved_play), GINT_TO_POINTER(k));
    g_signal_connect(remove, "clicked", G_CALLBACK(on_saved_remove), GINT_TO_POINTER(k));
    g_signal_connect(view, "row-activated", G_CALLBACK(on_saved_activated), NULL);
    if (k) {
        GtkWidget *add = gtk_button_new_with_label("Add"), *edit = gtk_button_new_with_label("Edit"), *favorite = gtk_button_new_with_label("★ Favorite");
        gtk_box_pack_start(GTK_BOX(buttons), add, FALSE, FALSE, 0); gtk_box_pack_start(GTK_BOX(buttons), edit, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(buttons), favorite, FALSE, FALSE, 0);
        g_signal_connect(add, "clicked", G_CALLBACK(on_custom_edit), GINT_TO_POINTER(0));
        g_signal_connect(edit, "clicked", G_CALLBACK(on_custom_edit), GINT_TO_POINTER(1));
        g_signal_connect(favorite, "clicked", G_CALLBACK(on_save_favorite), GINT_TO_POINTER(2));
    }
    gtk_box_pack_start(GTK_BOX(page), buttons, FALSE, FALSE, 0);
    return page;
}

/* Category navigation is independent of the active decoder. */
static void on_radio_category_changed(GtkComboBox *combo, gpointer data)
{
    GtkStack *stack = GTK_STACK(data);
    gtk_stack_set_visible_child_name(stack,
        (const char *[]) {"retro", "world", "favorites", "custom"}[
            CLAMP(gtk_combo_box_get_active(combo), 0, 3)]);
}

static void zx_apply_labels(void)
{
    if (!zx_active_source)
        return;

    char *base = g_path_get_basename(zx_active_source);
    g_strlcpy(current_file, zx_active_source, sizeof(current_file));
    artwork_request(zx_active_source, NULL);
    gtk_label_set_text(GTK_LABEL(title_label), base);
    gtk_label_set_text(GTK_LABEL(format_label),
                       rmf_is_path(zx_active_source) ? "Beatnik RMF (NeoBAE)" :
                       playback_mode == PLAYBACK_ZX ?
                       "Chiptune (ZXTune native)" :
                       "Chiptune (ZXTune)");
    gtk_label_set_text(GTK_LABEL(channels_label),
                       "Stereo mixed output    44100 Hz");
    set_track_details(zx_active_source);
    populate_sample_browser();
    if (scope_area) {
        gtk_widget_set_size_request(scope_area, 620, SCOPE_ROW_HEIGHT);
        gtk_widget_queue_draw(scope_area);
    }
    if (pattern_area)
        gtk_widget_queue_draw(pattern_area);
    g_free(base);
}

static void zx_conversion_complete(GObject *object, GAsyncResult *result,
                                   gpointer user_data)
{
    ZxConversion *job = user_data;
    GError *error = NULL;
    gboolean waited = g_subprocess_wait_finish(G_SUBPROCESS(object),
                                                result, &error);
    gboolean current = zx_pending == job &&
                       job->generation == zx_generation;
    if (current)
        zx_pending = NULL;

    if (current && waited && g_subprocess_get_successful(job->process) &&
        g_file_test(job->wav_path, G_FILE_TEST_IS_REGULAR) &&
        open_file_audio(job->wav_path)) {
        /* FFmpeg owns an open handle; preserve the WAV for Stop/Play restart. */
        zx_active_directory = g_steal_pointer(&job->directory);
        zx_active_wav = g_steal_pointer(&job->wav_path);
        zx_active_source = g_strdup(job->source_path);
        zx_apply_labels();
        set_status("Chiptune loaded");
        if (job->autoplay)
            on_play(NULL, NULL);
    } else if (current) {
        gtk_label_set_text(GTK_LABEL(title_label), "Unable to load ZX tune");
        set_status("ZXTune could not render this tune.");
    }

    g_clear_error(&error);
    zx_free_conversion(job);
}

static void zx_start_conversion(const char *filename)
{
    char *executable = g_find_program_in_path("zxtune123");
    if (!executable) {
        char *local = g_build_filename(g_get_home_dir(), "zxtune", "bin",
                                       "linux", "release", "zxtune123", NULL);
        if (g_file_test(local, G_FILE_TEST_IS_EXECUTABLE))
            executable = g_strdup(local);
        g_free(local);
    }
    if (!executable) {
        gtk_label_set_text(GTK_LABEL(title_label), "ZXTune CLI not found");
        set_status("Build/install zxtune123 to play ZX tunes.");
        return;
    }

    GError *error = NULL;
    ZxConversion *job = g_new0(ZxConversion, 1);
    job->directory = g_dir_make_tmp("xmp-zx-XXXXXX", &error);
    if (!job->directory) {
        set_status(error ? error->message : "Cannot create temporary folder.");
        g_clear_error(&error);
        zx_free_conversion(job);
        g_free(executable);
        return;
    }

    job->source_path = g_strdup(filename);
    job->wav_path = g_build_filename(job->directory, "track.wav", NULL);
    job->generation = zx_generation;
    job->autoplay = zx_autoplay_request;
    char *wav_option = g_strdup_printf("filename=%s", job->wav_path);
    const char *argv[] = {executable, "--frequency", "44100", "--wav",
                          wav_option, filename, NULL};
    job->process = g_subprocess_newv(argv,
                                    G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
                                    G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                                    &error);
    g_free(wav_option);
    g_free(executable);

    if (!job->process) {
        set_status(error ? error->message : "Cannot start zxtune123.");
        g_clear_error(&error);
        zx_free_conversion(job);
        return;
    }

    zx_pending = job;
    gtk_label_set_text(GTK_LABEL(title_label), "Rendering chiptune…");
    gtk_label_set_text(GTK_LABEL(format_label), "ZXTune");
    gtk_label_set_text(GTK_LABEL(channels_label), "");
    gtk_label_set_text(GTK_LABEL(time_label), "00:00 / 00:00");
    set_status("Converting ZX tune to audio…");
    g_subprocess_wait_async(job->process, NULL, zx_conversion_complete, job);
}

#ifdef ENABLE_ZXTUNE_NATIVE
static int open_zx_native(const char *filename)
{
    char error_text[512] = "";
    if (!filename || !*filename || !audio_device)
        return 0;

    /* Decoder work must finish before we replace the renderer. */
    stop_ffmpeg_decoder();
    SDL_PauseAudioDevice(audio_device, 1);

    zx_audio = zx_audio_open(filename, error_text, sizeof(error_text));
    if (!zx_audio) {
        set_status(error_text[0] ? error_text :
                   "Could not open native ZXTune renderer.");
        return 0;
    }

    ffmpeg_duration_ms = zx_audio_duration_ms(zx_audio);
    ffmpeg_position_frames = 0;
    SDL_AtomicSet(&decoder_stop, 0);
    SDL_AtomicSet(&ffmpeg_decode_finished, 0);
    SDL_AtomicSet(&ffmpeg_decode_error, 0);
    SDL_AtomicSet(&ffmpeg_seek_requested, 0);

    decoder_thread = SDL_CreateThread(decoder_thread_fn,
                                      "chiptune-renderer", NULL);
    if (!decoder_thread) {
        set_status("Could not start the chiptune audio thread.");
        zx_audio_close(zx_audio);
        zx_audio = NULL;
        return 0;
    }

    playback_mode = PLAYBACK_ZX;
    playing = 0;
    stopped = 0;
    audio_ended = 0;
    g_free(zx_active_source);
    zx_active_source = g_strdup(filename);

    gtk_widget_set_sensitive(seek_scale, TRUE);
    updating_seek = 1;
    gtk_range_set_range(GTK_RANGE(seek_scale), 0,
                        ffmpeg_duration_ms > 0 ? ffmpeg_duration_ms : 1);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;
    gtk_label_set_text(GTK_LABEL(time_label), "00:00");
    zx_apply_labels();
    update_play_button();
    set_status("Chiptune loaded (native audio)");
    return 1;
}
#endif

/* Called after libxmp and SID reject a file. open_module has already
 * released their state. UADE opens the original path for companion loading. */
static int open_uade(const char *filename)
{
    artwork_request(NULL, NULL);
    char error[512] = "";
    stop_ffmpeg_decoder();
    uade_audio = uade_audio_open(filename, error, sizeof(error));
    if (!uade_audio) return 0;
    ffmpeg_position_frames = 0;
    ffmpeg_duration_ms = uade_audio_duration_ms(uade_audio);
    SDL_AtomicSet(&decoder_stop, 0);
    SDL_AtomicSet(&ffmpeg_decode_finished, 0);
    SDL_AtomicSet(&ffmpeg_decode_error, 0);
    SDL_AtomicSet(&ffmpeg_seek_requested, 0);
    decoder_thread = SDL_CreateThread(decoder_thread_fn, "uade-decoder", NULL);
    if (!decoder_thread) {
        uade_audio_close(uade_audio);
        uade_audio = NULL;
        set_status("Could not start UADE decoder thread.");
        return 0;
    }
    playback_mode = PLAYBACK_UADE;
    playing = stopped = audio_ended = 0;
    g_strlcpy(current_file, filename, sizeof(current_file));
    artwork_request(filename, NULL);
    gchar *base = g_path_get_basename(filename);
    gtk_label_set_text(GTK_LABEL(title_label),
        *uade_audio_title(uade_audio) ? uade_audio_title(uade_audio) : base);
    gchar *format = g_strdup_printf("%s (UADE)",
        *uade_audio_format(uade_audio) ? uade_audio_format(uade_audio) : "Amiga music");
    gtk_label_set_text(GTK_LABEL(format_label), format);
    g_free(format);
    g_free(base);
    gtk_label_set_text(GTK_LABEL(channels_label), "Stereo    44100 Hz");
    set_track_details(filename);
    gtk_label_set_text(GTK_LABEL(time_label), "00:00");
    gtk_widget_set_sensitive(seek_scale, TRUE);
    updating_seek = 1;
    /* Unknown song lengths use a growing seek window, not a fake duration. */
    gtk_range_set_range(GTK_RANGE(seek_scale), 0,
        ffmpeg_duration_ms > 0 ? (double)ffmpeg_duration_ms : 300000.0);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;
    xmp_eq_reset_history(&equalizer);
    update_play_button();
    set_status("Amiga tune loaded (UADE)");
    return 1;
}

static void open_module(const char *filename)
{
    artwork_request(NULL, NULL);
    stop_ffmpeg_decoder();
    zx_cancel_pending();
    zx_remove_active();
    SDL_PauseAudioDevice(audio_device, 1);
    SDL_LockAudioDevice(audio_device);

    playing = 0;
    audio_ended = 0;
    stopped = 0;
    playback_mode = PLAYBACK_NONE;

    if (player_started) {
        xmp_end_player(ctx);
        player_started = 0;
    }

    if (module_loaded) {
        xmp_release_module(ctx);
        module_loaded = 0;
    }
    if (sid_audio) {
        sid_audio_close(sid_audio);
        sid_audio = NULL;
    }
    if (midi_audio) {
        midi_audio_close(midi_audio);
        midi_audio = NULL;
    }

    if (helper_music_path(filename)) {
        SDL_UnlockAudioDevice(audio_device);
        current_file[0] = '\0';
        artwork_request(NULL, NULL);
        update_play_button();
#ifdef ENABLE_ZXTUNE_NATIVE
        if (open_zx_native(filename)) {
            if (zx_autoplay_request)
                on_play(NULL, NULL);
            return;
        }
#endif
        if (rmf_is_path(filename)) return;
        zx_start_conversion(filename);
        return;
    }

    int rc = xmp_load_module(ctx, filename);
    if (rc < 0) {
        SDL_UnlockAudioDevice(audio_device);
        update_play_button();
        set_status("Could not load this module.");
        gtk_label_set_text(GTK_LABEL(title_label), "Unable to load module");
        return;
    }

    struct xmp_module_info mi;
    xmp_get_module_info(ctx, &mi);

    if (xmp_start_player(ctx, AUDIO_RATE,
                         0) < 0) {
        xmp_release_module(ctx);
        SDL_UnlockAudioDevice(audio_device);
        set_status("Could not start the playback engine.");
        return;
    }

    module_loaded = 1;
    player_started = 1;
    playback_mode = PLAYBACK_MODULE;
    g_strlcpy(current_file, filename, sizeof(current_file));
    artwork_request(filename, NULL);

    char title[512];
    char format[512];
    snprintf(title, sizeof(title), "%s",
             mi.mod->name[0] ? mi.mod->name : "Untitled module");
    snprintf(format, sizeof(format), "%s",
             mi.mod->type[0] ? mi.mod->type : "Unknown format");

    gtk_label_set_text(GTK_LABEL(title_label), title);
    gtk_label_set_text(GTK_LABEL(format_label), format);

    char details[256];
    snprintf(details, sizeof(details),
             "%d channels    %d instruments    %d patterns",
             mi.mod->chn, mi.mod->ins, mi.mod->pat);
    gtk_label_set_text(GTK_LABEL(channels_label), details);
    if (scope_area) {
        gtk_widget_set_size_request(scope_area, 620,
                                    mi.mod->chn * SCOPE_ROW_HEIGHT);
        gtk_widget_queue_draw(scope_area);
    }

    set_track_details(filename);

    struct xmp_frame_info fi;
    xmp_get_frame_info(ctx, &fi);
    gtk_widget_set_sensitive(seek_scale, TRUE);
    updating_seek = 1;
    gtk_range_set_range(GTK_RANGE(seek_scale), 0,
                        fi.total_time > 0 ? fi.total_time : 1);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;

    char time_text[64];
    snprintf(time_text, sizeof(time_text), "00:00 / %02d:%02d",
             fi.total_time / 60000, (fi.total_time / 1000) % 60);
    gtk_label_set_text(GTK_LABEL(time_label), time_text);

    populate_sample_browser();

    SDL_UnlockAudioDevice(audio_device);
    update_play_button();
    set_status("Module loaded");
}

static int open_sid(const char *filename)
{
    artwork_request(NULL, NULL);
    char error_text[512] = "";

    if (!filename || !*filename || !audio_device)
        return 0;

    stop_ffmpeg_decoder();
    SDL_PauseAudioDevice(audio_device, 1);
    SDL_LockAudioDevice(audio_device);

    playing = 0;
    audio_ended = 0;
    stopped = 0;
    playback_mode = PLAYBACK_NONE;

    if (player_started) {
        xmp_end_player(ctx);
        player_started = 0;
    }
    if (module_loaded) {
        xmp_release_module(ctx);
        module_loaded = 0;
    }
    if (sid_audio) {
        sid_audio_close(sid_audio);
        sid_audio = NULL;
    }
    if (midi_audio) {
        midi_audio_close(midi_audio);
        midi_audio = NULL;
    }
    SDL_UnlockAudioDevice(audio_device);

    sid_audio = sid_audio_open(filename, error_text, sizeof(error_text));
    if (!sid_audio) {
        if (error_text[0])
            set_status(error_text);
        return 0;
    }

    SDL_LockAudioDevice(audio_device);
    playback_mode = PLAYBACK_SID;
    SDL_UnlockAudioDevice(audio_device);

    g_strlcpy(current_file, filename, sizeof(current_file));
    artwork_request(filename, NULL);

    const char *sid_title = sid_audio_title(sid_audio);
    const char *sid_author = sid_audio_author(sid_audio);
    const char *sid_release = sid_audio_release_info(sid_audio);
    char title[512];
    char details[1024];
    snprintf(title, sizeof(title), "%s",
             sid_title && sid_title[0] ? sid_title : "Untitled SID tune");
    snprintf(details, sizeof(details), "%s%s%s%s%s",
             filename,
             sid_author && sid_author[0] ? "\nAuthor: " : "",
             sid_author && sid_author[0] ? sid_author : "",
             sid_release && sid_release[0] ? "\nRelease: " : "",
             sid_release && sid_release[0] ? sid_release : "");

    gtk_label_set_text(GTK_LABEL(title_label), title);
    gtk_label_set_text(GTK_LABEL(format_label), "Commodore 64 SID (sidplayfp)");
    gtk_label_set_text(GTK_LABEL(channels_label), "Stereo    44100 Hz");
    set_track_details(details);
    gtk_label_set_text(GTK_LABEL(time_label), "SID tune");
    gtk_widget_set_sensitive(seek_scale, FALSE);
    updating_seek = 1;
    gtk_range_set_range(GTK_RANGE(seek_scale), 0, 1);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;

    populate_sample_browser();
    if (scope_area)
        gtk_widget_queue_draw(scope_area);
    if (pattern_area)
        gtk_widget_queue_draw(pattern_area);
    if (visualizer_area)
        gtk_widget_queue_draw(visualizer_area);

    update_play_button();
    set_status("SID tune loaded");
    return 1;
}

static gboolean is_midi_path(const char *filename)
{
    const char *dot = filename ? strrchr(filename, '.') : NULL;
    return dot && (g_ascii_strcasecmp(dot, ".mid") == 0 ||
                   g_ascii_strcasecmp(dot, ".midi") == 0 ||
                   g_ascii_strcasecmp(dot, ".kar") == 0);
}

static int open_midi(const char *filename)
{
    artwork_request(NULL, NULL);
    char error[512] = "";
    if (!filename || !*filename || !audio_device)
        return 0;

    stop_ffmpeg_decoder();
    zx_cancel_pending();
    zx_remove_active();
    SDL_PauseAudioDevice(audio_device, 1);
    SDL_LockAudioDevice(audio_device);
    playing = 0;
    audio_ended = 0;
    stopped = 0;
    playback_mode = PLAYBACK_NONE;
    if (player_started) {
        xmp_end_player(ctx);
        player_started = 0;
    }
    if (module_loaded) {
        xmp_release_module(ctx);
        module_loaded = 0;
    }
    if (sid_audio) {
        sid_audio_close(sid_audio);
        sid_audio = NULL;
    }
    if (midi_audio) {
        midi_audio_close(midi_audio);
        midi_audio = NULL;
    }
    SDL_UnlockAudioDevice(audio_device);

    midi_audio = midi_audio_open(filename, selected_soundfont,
                                 error, sizeof(error));
    if (!midi_audio) {
        current_file[0] = '\0';
        artwork_request(NULL, NULL);
        gtk_label_set_text(GTK_LABEL(title_label), "Unable to load MIDI");
        set_status(error[0] ? error : "Could not open MIDI file");
        populate_sample_browser();
        update_play_button();
        return 0;
    }

    SDL_LockAudioDevice(audio_device);
    playback_mode = PLAYBACK_MIDI;
    SDL_UnlockAudioDevice(audio_device);
    g_strlcpy(current_file, filename, sizeof(current_file));
    artwork_request(filename, NULL);

    gchar *base = g_path_get_basename(filename);
    gchar *details = g_strdup_printf("%s\nSoundFont: %s", filename,
                                      midi_audio_soundfont(midi_audio));
    gtk_label_set_text(GTK_LABEL(title_label), base);
    gtk_label_set_text(GTK_LABEL(format_label),
                       "Standard MIDI File (FluidSynth)");
    gtk_label_set_text(GTK_LABEL(channels_label), "Stereo    44100 Hz");
    set_track_details(details);
    g_free(base);
    g_free(details);

    int64_t duration = midi_audio_duration_ms(midi_audio);
    char time_text[80];
    g_snprintf(time_text, sizeof(time_text), "00:00 / %02lld:%02lld",
               (long long)(duration / 60000),
               (long long)((duration / 1000) % 60));
    gtk_label_set_text(GTK_LABEL(time_label), time_text);
    gtk_widget_set_sensitive(seek_scale, TRUE);
    updating_seek = 1;
    gtk_range_set_range(GTK_RANGE(seek_scale), 0, duration > 0 ? duration : 1);
    gtk_range_set_value(GTK_RANGE(seek_scale), 0);
    updating_seek = 0;

    populate_sample_browser();
    if (scope_area) {
        gtk_widget_set_size_request(scope_area, 620, 180);
        gtk_widget_queue_draw(scope_area);
    }
    if (pattern_area)
        gtk_widget_queue_draw(pattern_area);
    if (visualizer_area)
        gtk_widget_queue_draw(visualizer_area);
    update_play_button();
    set_status("MIDI loaded (FluidSynth)");
    return 1;
}

static char *get_last_folder_file(void)
{
    return player_config_path("last-folder");
}

static void restore_last_folder(GtkWidget *dialog)
{
    char *settings_file = get_last_folder_file();
    char *folder = NULL;

    if (g_file_get_contents(settings_file, &folder, NULL, NULL)) {
        g_strstrip(folder);
        if (*folder && g_file_test(folder, G_FILE_TEST_IS_DIR))
            gtk_file_chooser_set_current_folder(
                GTK_FILE_CHOOSER(dialog), folder);
    }

    g_free(folder);
    g_free(settings_file);
}

static void remember_last_folder(GtkWidget *dialog)
{
    char *folder = gtk_file_chooser_get_current_folder(
        GTK_FILE_CHOOSER(dialog));

    if (folder) {
        char *settings_file = get_last_folder_file();
        char *settings_dir = g_path_get_dirname(settings_file);

        g_mkdir_with_parents(settings_dir, 0700);
        g_file_set_contents(settings_file, folder, -1, NULL);

        g_free(settings_dir);
        g_free(settings_file);
        g_free(folder);
    }
}

#ifdef ENABLE_WAV_EXPORT
static gboolean writable_output_folder(const char *path)
{
    return path && g_path_is_absolute(path) && g_file_test(path, G_FILE_TEST_IS_DIR)
        && g_access(path, W_OK | X_OK) == 0;
}

static void restore_output_folder(GtkWidget *chooser)
{
    g_autofree char *settings = player_config_path("last-output-folder");
    g_autofree char *saved = NULL;
    if (g_file_get_contents(settings, &saved, NULL, NULL) && writable_output_folder(saved)) {
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), saved);
        return;
    }
    const char *music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
    g_autofree char *home_music = g_build_filename(g_get_home_dir(), "Music", NULL);
    g_autofree char *folder = g_build_filename(music ? music : home_music, "Modulez Exports", NULL);
    const char *start = g_get_home_dir();
    if (g_mkdir_with_parents(folder, 0700) == 0 && writable_output_folder(folder))
        start = folder;
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), start);
}

static void remember_output_folder(const char *path)
{
    if (!writable_output_folder(path)) return;
    g_autofree char *settings = player_config_path("last-output-folder");
    g_autofree char *dir = g_path_get_dirname(settings);
    if (g_mkdir_with_parents(dir, 0700) == 0)
        g_file_set_contents(settings, path, -1, NULL);
}
#endif

static char *get_soundfont_settings_file(void)
{
    return player_config_path("soundfont");
}

static char *get_soundfont_library_file(void)
{
    return player_config_path("soundfonts.ini");
}

static gboolean soundfont_find(const char *path, GtkTreeIter *result)
{
    if (!soundfont_store || !path)
        return FALSE;
    GtkTreeModel *model = GTK_TREE_MODEL(soundfont_store);
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(model, &iter);
    while (valid) {
        gchar *existing = NULL;
        gtk_tree_model_get(model, &iter, SF_PATH, &existing, -1);
        gboolean found = g_strcmp0(existing, path) == 0;
        g_free(existing);
        if (found) {
            if (result) *result = iter;
            return TRUE;
        }
        valid = gtk_tree_model_iter_next(model, &iter);
    }
    return FALSE;
}

/* Only paths are stored, never copies of the user's SoundFont files. */
static gboolean soundfont_add_to_library(const char *path, gboolean validate)
{
    if (!path || !*path || !soundfont_store)
        return FALSE;
    gchar *canonical = g_canonicalize_filename(path, NULL);
    if (soundfont_find(canonical, NULL) ||
        (validate && !midi_audio_valid_soundfont(canonical))) {
        g_free(canonical);
        return FALSE;
    }

    gchar *name = g_path_get_basename(canonical);
    const char *dot = strrchr(name, '.');
    const char *format = dot && g_ascii_strcasecmp(dot, ".sf3") == 0
                         ? "SF3" : "SF2";
    GtkTreeIter iter;
    gtk_list_store_append(soundfont_store, &iter);
    gtk_list_store_set(soundfont_store, &iter,
                       SF_NAME, name, SF_FORMAT, format,
                       SF_PATH, canonical, SF_STATE, "", -1);
    g_free(name);
    g_free(canonical);
    return TRUE;
}

static void refresh_soundfont_library(void)
{
    if (!soundfont_store)
        return;
    gchar *fallback = NULL;
    const char *active = midi_audio
        ? midi_audio_soundfont(midi_audio) : selected_soundfont;
    if (!active) {
        fallback = midi_audio_find_default_soundfont();
        active = fallback;
    }

    GtkTreeModel *model = GTK_TREE_MODEL(soundfont_store);
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(model, &iter);
    while (valid) {
        gchar *path = NULL;
        gtk_tree_model_get(model, &iter, SF_PATH, &path, -1);
        gboolean current = g_strcmp0(path, active) == 0;
        gboolean favorite = g_strcmp0(path, favorite_soundfont) == 0;
        const char *state = !g_file_test(path, G_FILE_TEST_IS_REGULAR)
            ? "Missing"
            : current && favorite ? "Active · Default"
            : current ? "Active"
            : favorite ? "Default" : "";
        gtk_list_store_set(soundfont_store, &iter, SF_STATE, state, -1);
        g_free(path);
        valid = gtk_tree_model_iter_next(model, &iter);
    }
    g_free(fallback);
}

static void save_soundfont_library(void)
{
    if (!soundfont_store)
        return;
    GKeyFile *keys = g_key_file_new();
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    GtkTreeModel *model = GTK_TREE_MODEL(soundfont_store);
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(model, &iter);
    while (valid) {
        gchar *path = NULL;
        gtk_tree_model_get(model, &iter, SF_PATH, &path, -1);
        if (path) g_ptr_array_add(paths, path);
        valid = gtk_tree_model_iter_next(model, &iter);
    }

    const gchar *empty_list[] = {NULL};
    g_key_file_set_string_list(keys, "Library", "paths",
        paths->len ? (const gchar *const *)paths->pdata : empty_list,
        paths->len);
    if (favorite_soundfont)
        g_key_file_set_string(keys, "Library", "startup-default",
                              favorite_soundfont);
    gsize length = 0;
    gchar *contents = g_key_file_to_data(keys, &length, NULL);
    gchar *path = get_soundfont_library_file();
    gchar *directory = g_path_get_dirname(path);
    GError *error = NULL;
    if (g_mkdir_with_parents(directory, 0700) != 0 ||
        !g_file_set_contents(path, contents, length, &error)) {
        set_status(error ? error->message : "Could not save SoundFont library");
        g_clear_error(&error);
    }
    g_free(directory);
    g_free(path);
    g_free(contents);
    g_ptr_array_free(paths, TRUE);
    g_key_file_free(keys);
}

static void load_soundfont_library(void)
{
    GKeyFile *keys = g_key_file_new();
    gchar *file = get_soundfont_library_file();
    if (g_key_file_load_from_file(keys, file, G_KEY_FILE_NONE, NULL)) {
        gsize count = 0;
        gchar **paths = g_key_file_get_string_list(keys, "Library",
                                                  "paths", &count, NULL);
        for (gsize i = 0; i < count; ++i)
            soundfont_add_to_library(paths[i], FALSE);
        g_strfreev(paths);
        favorite_soundfont = g_key_file_get_string(keys, "Library",
                                                  "startup-default", NULL);
    }
    g_key_file_free(keys);
    g_free(file);

    /* Migration from XMP 1.1's single selected-SoundFont setting. */
    if (selected_soundfont)
        soundfont_add_to_library(selected_soundfont, FALSE);
    if (selected_soundfont && !midi_audio_valid_soundfont(selected_soundfont))
        g_clear_pointer(&selected_soundfont, g_free);
    if (favorite_soundfont && midi_audio_valid_soundfont(favorite_soundfont)) {
        soundfont_add_to_library(favorite_soundfont, FALSE);
        g_free(selected_soundfont);
        selected_soundfont = g_strdup(favorite_soundfont);
    }
    /* Don't persist an AppImage's temporary mount path as a library entry.
     * The current bundled/system bank is always visible in the label below. */
    refresh_soundfont_library();
}

static gchar *get_selected_library_soundfont(void)
{
    if (!soundfont_view)
        return NULL;
    GtkTreeSelection *selection =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(soundfont_view));
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if (!gtk_tree_selection_get_selected(selection, &model, &iter))
        return NULL;
    gchar *path = NULL;
    gtk_tree_model_get(model, &iter, SF_PATH, &path, -1);
    return path;
}

static void update_soundfont_label(void)
{
    if (!soundfont_label)
        return;
    char *fallback = NULL;
    const char *path = selected_soundfont;
    if (!path || !*path) {
        fallback = midi_audio_find_default_soundfont();
        path = fallback;
    }
    gchar *message = path
        ? g_strdup_printf("%s\n%s", selected_soundfont ?
                          "Selected SoundFont:" : "System SoundFont:", path)
        : g_strdup("No SoundFont found. Choose an SF2 or SF3 file to play MIDI.");
    gtk_label_set_text(GTK_LABEL(soundfont_label), message);
    g_free(message);
    g_free(fallback);
    refresh_soundfont_library();
}

static gboolean set_selected_soundfont(const char *path)
{
    char error[512] = "";
    if (!midi_audio_valid_soundfont(path)) {
        set_status("Please choose a valid SF2 or SF3 SoundFont file");
        return FALSE;
    }

    if (midi_audio) {
        SDL_LockAudioDevice(audio_device);
        int ok = midi_audio_set_soundfont(midi_audio, path, error,
                                          sizeof(error));
        SDL_UnlockAudioDevice(audio_device);
        if (!ok) {
            set_status(error[0] ? error : "Could not load the SoundFont");
            return FALSE;
        }
        gchar *details = g_strdup_printf("%s\nSoundFont: %s",
                                          current_file, path);
        set_track_details(details);
        g_free(details);
    }

    g_free(selected_soundfont);
    selected_soundfont = g_strdup(path);
    char *settings_file = get_soundfont_settings_file();
    char *settings_dir = g_path_get_dirname(settings_file);
    g_mkdir_with_parents(settings_dir, 0700);
    g_file_set_contents(settings_file, path, -1, NULL);
    g_free(settings_dir);
    g_free(settings_file);
    soundfont_add_to_library(path, FALSE);
    save_soundfont_library();
    update_soundfont_label();
    set_status("SoundFont selected and saved");
    return TRUE;
}

/* GtkDialog has separate content and button areas. Give both the same
 * Deep Ocean surface, regardless of the host GTK theme. */
static void theme_dialog(GtkWidget *dialog)
{
    gtk_style_context_add_class(gtk_widget_get_style_context(dialog),
                                "xmp-dialog");

    /* Keep GTK responsible for titlebar gestures and delete-event handling.
     * Match the main window's native fallback on non-composited desktops. */
    GdkScreen *screen = gtk_widget_get_screen(dialog);
    if (modern_window && screen && gdk_screen_is_composited(screen) &&
        gdk_screen_get_rgba_visual(screen) && !gtk_widget_get_realized(dialog)) {
        GtkWidget *bar = gtk_window_get_titlebar(GTK_WINDOW(dialog));
        if (!bar) {
            const gchar *title = gtk_window_get_title(GTK_WINDOW(dialog));
            bar = gtk_header_bar_new();
            gtk_header_bar_set_title(GTK_HEADER_BAR(bar),
                title && *title ? title : "Modulez Player");
            gtk_header_bar_set_has_subtitle(GTK_HEADER_BAR(bar), FALSE);
            gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(bar), TRUE);
            gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(bar), ":close");
            gtk_window_set_titlebar(GTK_WINDOW(dialog), bar);
            gtk_widget_show(bar);
        }
        gtk_style_context_add_class(gtk_widget_get_style_context(dialog),
                                    "modulez-modern-dialog");
        gtk_style_context_add_class(gtk_widget_get_style_context(bar),
                                    "modulez-dialog-titlebar");
        gtk_widget_set_name(bar, "modulez-dialog-titlebar");
        gtk_widget_set_name(dialog, "modulez-dialog-window");
    }

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *actions = gtk_dialog_get_action_area(GTK_DIALOG(dialog));
    if (content)
        gtk_style_context_add_class(gtk_widget_get_style_context(content),
                                    "xmp-dialog-surface");
    if (actions)
        gtk_style_context_add_class(gtk_widget_get_style_context(actions),
                                    "xmp-dialog-surface");
}

static void on_choose_soundfont(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Add MIDI SoundFonts", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Add", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    restore_last_folder(dialog);
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);
    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "SoundFont files (SF2, SF3)");
    gtk_file_filter_add_pattern(filter, "*.sf2");
    gtk_file_filter_add_pattern(filter, "*.SF2");
    gtk_file_filter_add_pattern(filter, "*.sf3");
    gtk_file_filter_add_pattern(filter, "*.SF3");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dialog));
        guint count = 0;
        for (GSList *item = files; item; item = item->next)
            if (soundfont_add_to_library(item->data, TRUE)) ++count;
        g_slist_free_full(files, g_free);
        save_soundfont_library();
        refresh_soundfont_library();
        remember_last_folder(dialog);
        gchar *message = g_strdup_printf(
            "%u SoundFont(s) added. Double-click one to activate.", count);
        set_status(message);
        g_free(message);
    }
    gtk_widget_destroy(dialog);
}

static void on_activate_soundfont(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    gchar *path = get_selected_library_soundfont();
    if (path) {
        set_selected_soundfont(path);
        g_free(path);
    } else {
        set_status("Select a SoundFont from the library first");
    }
}

static void on_soundfont_row_activated(GtkTreeView *view, GtkTreePath *path,
                                       GtkTreeViewColumn *column, gpointer data)
{
    (void)view;
    (void)column;
    (void)data;
    GtkTreeIter iter;
    if (gtk_tree_model_get_iter(GTK_TREE_MODEL(soundfont_store), &iter, path)) {
        gchar *filename = NULL;
        gtk_tree_model_get(GTK_TREE_MODEL(soundfont_store), &iter,
                           SF_PATH, &filename, -1);
        set_selected_soundfont(filename);
        g_free(filename);
    }
}

static void on_favorite_soundfont(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    gchar *path = get_selected_library_soundfont();
    if (!path) {
        set_status("Select a SoundFont to set or clear its default status");
        return;
    }
    if (!midi_audio_valid_soundfont(path)) {
        set_status("That SoundFont file is unavailable");
        g_free(path);
        return;
    }
    if (g_strcmp0(path, favorite_soundfont) == 0) {
        g_clear_pointer(&favorite_soundfont, g_free);
        set_status("Startup default cleared");
    } else {
        g_free(favorite_soundfont);
        favorite_soundfont = g_strdup(path);
        set_status("Startup default saved");
    }
    save_soundfont_library();
    refresh_soundfont_library();
    g_free(path);
}

static void on_remove_soundfont(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    gchar *path = get_selected_library_soundfont();
    if (!path)
        return;
    if (midi_audio &&
        g_strcmp0(path, midi_audio_soundfont(midi_audio)) == 0) {
        set_status("Switch MIDI to another SoundFont before removing this one");
        g_free(path);
        return;
    }
    GtkTreeIter iter;
    if (soundfont_find(path, &iter)) {
        gtk_list_store_remove(soundfont_store, &iter);
        if (g_strcmp0(path, favorite_soundfont) == 0)
            g_clear_pointer(&favorite_soundfont, g_free);
        if (g_strcmp0(path, selected_soundfont) == 0) {
            g_clear_pointer(&selected_soundfont, g_free);
            gchar *settings = get_soundfont_settings_file();
            g_file_set_contents(settings, "", 0, NULL);
            g_free(settings);
        }
        save_soundfont_library();
        update_soundfont_label();
        set_status("Removed from library. Original SoundFont file was not deleted.");
    }
    g_free(path);
}

#define MAX_IMPORTED_SOUNDFONTS 500
static void scan_soundfont_folder(const char *folder, int depth, guint *added)
{
    if (depth > 8 || *added >= MAX_IMPORTED_SOUNDFONTS)
        return;
    GDir *dir = g_dir_open(folder, 0, NULL);
    if (!dir)
        return;
    const gchar *name;
    while ((name = g_dir_read_name(dir)) && *added < MAX_IMPORTED_SOUNDFONTS) {
        if (name[0] == '.')
            continue;
        gchar *path = g_build_filename(folder, name, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_DIR) &&
            !g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
            scan_soundfont_folder(path, depth + 1, added);
        } else {
            const char *dot = strrchr(name, '.');
            if (dot && (g_ascii_strcasecmp(dot, ".sf2") == 0 ||
                        g_ascii_strcasecmp(dot, ".sf3") == 0)) {
                if (soundfont_add_to_library(path, TRUE))
                    ++*added;
            }
        }
        g_free(path);
    }
    g_dir_close(dir);
}

static void on_import_soundfont_folder(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Import SoundFonts From Folder", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Scan Folder", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    restore_last_folder(dialog);
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *folder = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (folder) {
            guint added = 0;
            scan_soundfont_folder(folder, 0, &added);
            save_soundfont_library();
            refresh_soundfont_library();
            gchar *message = g_strdup_printf(
                "%u SoundFont(s) imported%s. Files were not moved.",
                added, added >= MAX_IMPORTED_SOUNDFONTS ? " (limit reached)" : "");
            set_status(message);
            g_free(message);
            remember_last_folder(dialog);
            g_free(folder);
        }
    }
    gtk_widget_destroy(dialog);
}

static void on_system_soundfont(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    char *fallback = midi_audio_find_default_soundfont();
    if (!fallback) {
        set_status("No system SoundFont found. Choose an SF2/SF3 file.");
        return;
    }
    char error[512] = "";
    if (midi_audio) {
        SDL_LockAudioDevice(audio_device);
        int ok = midi_audio_set_soundfont(midi_audio, fallback, error,
                                          sizeof(error));
        SDL_UnlockAudioDevice(audio_device);
        if (!ok) {
            set_status(error[0] ? error : "Could not load system SoundFont");
            g_free(fallback);
            return;
        }
        gchar *details = g_strdup_printf("%s\nSoundFont: %s",
                                          current_file, fallback);
        set_track_details(details);
        g_free(details);
    }
    g_clear_pointer(&selected_soundfont, g_free);
    char *settings_file = get_soundfont_settings_file();
    g_file_set_contents(settings_file, "", 0, NULL);
    g_free(settings_file);
    update_soundfont_label();
    set_status("Using system SoundFont");
    g_free(fallback);
}


static char *get_hvsc_folder_file(void)
{
    return player_config_path("hvsc-folder");
}

static void on_hvsc_folder_changed(GtkFileChooserButton *chooser,
                                   gpointer data)
{
    (void)data;
    char *folder = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
    if (!folder) return;

    char *settings_file = get_hvsc_folder_file();
    char *settings_dir = g_path_get_dirname(settings_file);

    g_mkdir_with_parents(settings_dir, 0700);
    g_file_set_contents(settings_file, folder, -1, NULL);

    g_free(settings_dir);
    g_free(settings_file);
    g_free(folder);
}



/* HVSC waveform progress indicator.
   The fraction will later be updated by the download worker. */

static gboolean hvsc_waveform_draw(GtkWidget *widget,
                                  cairo_t *cr,
                                  gpointer data)
{
    (void)data;

    GtkAllocation area;
    gtk_widget_get_allocation(widget, &area);

    double width = area.width;
    double height = area.height;

    double fraction = gtk_progress_bar_get_fraction(
        GTK_PROGRESS_BAR(
            g_object_get_data(G_OBJECT(widget), "progress")));

    fraction = CLAMP(fraction, 0.0, 1.0);

    gdk_cairo_set_source_rgba(cr, &waveform_theme_background);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    double center = height / 2.0;
    double step = 4.0;

    for (int i = 0; i < (int)(width / step); i++) {
        double x = i * step + 1.0;

        double amplitude =
            5.0 +
            fabs(sin(i * 1.71) * cos(i * 0.31)) * 28.0 +
            fabs(sin(i * 0.18)) * 7.0;

        amplitude = MIN(amplitude, height - 8.0);

        if (x < width * fraction)
            gdk_cairo_set_source_rgba(cr, &eq_theme_accent);
        else
            cairo_set_source_rgba(cr,
                eq_theme_accent.red, eq_theme_accent.green,
                eq_theme_accent.blue, 0.28);

        cairo_rectangle(cr, x, center - amplitude / 2.0,
                        2.6, amplitude);
        cairo_fill(cr);
    }

    cairo_set_source_rgba(cr,
        eq_theme_accent.red, eq_theme_accent.green,
        eq_theme_accent.blue, 0.35);
    cairo_set_line_width(cr, 0.5);
    cairo_move_to(cr, 0, center);
    cairo_line_to(cr, width, center);
    cairo_stroke(cr);

    if (fraction > 0.0) {
        cairo_set_source_rgba(cr,
            eq_theme_accent.red, eq_theme_accent.green,
            eq_theme_accent.blue, 0.85);
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, width * fraction, 0);
        cairo_line_to(cr, width * fraction, height);
        cairo_stroke(cr);
    }

    return FALSE;
}


typedef struct {
    GtkWidget *button;
    GtkWidget *progress;
    GtkWidget *waveform;
    GtkWidget *status;
    GtkWidget *collection_folder;
    char *install_parent;
} HvscUI;

static void on_hvsc_progress(double fraction,
                             const char *status,
                             gpointer user_data)
{
    HvscUI *ui = user_data;

    gboolean finished = (fraction == 2.0 || fraction == -2.0);

    if (!finished && !hvsc_download_is_running())
        return;

    gtk_progress_bar_set_fraction(
        GTK_PROGRESS_BAR(ui->progress),
        fraction == 2.0 ? 1.0 :
        fraction < 0.0 ? 0.0 : CLAMP(fraction, 0.0, 1.0));

    gtk_widget_queue_draw(ui->waveform);

    gtk_label_set_text(
        GTK_LABEL(ui->status), status);

    if (fraction == 2.0 &&
        g_str_has_prefix(status, "HVSC installation completed") &&
        ui->install_parent) {
        char *folder = g_build_filename(
            ui->install_parent, "HVSC", "C64Music", NULL);

        if (g_file_test(folder, G_FILE_TEST_IS_DIR)) {
            gtk_file_chooser_set_filename(
                GTK_FILE_CHOOSER(ui->collection_folder), folder);

            on_hvsc_folder_changed(
                GTK_FILE_CHOOSER_BUTTON(ui->collection_folder), NULL);
        }

        g_free(folder);
        g_clear_pointer(&ui->install_parent, g_free);
    }

    if (finished) {
        gtk_button_set_label(
            GTK_BUTTON(ui->button), "Download & Install HVSC");
        gtk_widget_set_sensitive(ui->button, TRUE);
    }
}

static void on_hvsc_download_clicked(GtkButton *button,
                                     gpointer user_data)
{
    GtkWidget **widgets = user_data;

    if (hvsc_download_is_running()) {
        hvsc_download_cancel();
        gtk_widget_set_sensitive(GTK_WIDGET(button), FALSE);
        return;
    }

    GtkWidget *chooser = widgets[0];
    HvscUI *ui = (HvscUI *)widgets[1];

    char *parent = gtk_file_chooser_get_filename(
        GTK_FILE_CHOOSER(chooser));

    if (!parent)
        return;

    char *destination = g_build_filename(parent, "HVSC", NULL);

    if (g_file_test(destination, G_FILE_TEST_EXISTS) ||
        g_file_test(destination, G_FILE_TEST_IS_SYMLINK)) {
        gtk_label_set_text(
            GTK_LABEL(ui->status),
            "Installation refused: HVSC already exists.");
        g_free(destination);
        g_free(parent);
        return;
    }

    gtk_button_set_label(GTK_BUTTON(button), "Cancel Download");
    gtk_widget_set_sensitive(GTK_WIDGET(button), TRUE);

    gtk_progress_bar_set_fraction(
        GTK_PROGRESS_BAR(ui->progress), 0.0);
    gtk_widget_queue_draw(ui->waveform);

    gtk_label_set_text(
        GTK_LABEL(ui->status),
        "Starting HVSC download...");

    g_free(ui->install_parent);
    ui->install_parent = g_strdup(parent);

    hvsc_download_async(parent, on_hvsc_progress, ui);

    g_free(destination);
    g_free(parent);
}

static void on_hvsc_check_destination(GtkButton *button, gpointer data)
{
    (void)button;

    GtkFileChooser *chooser = GTK_FILE_CHOOSER(data);
    char *parent = gtk_file_chooser_get_filename(chooser);

    if (!parent) {
        GtkWidget *dialog = gtk_message_dialog_new(
            GTK_WINDOW(window), GTK_DIALOG_MODAL,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_CLOSE,
            "Please select an installation directory.");
        theme_dialog(dialog);
        gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
        return;
    }

    char *destination = g_build_filename(parent, "HVSC", NULL);
    char *message = NULL;
    GtkMessageType type;

    if (!g_file_test(parent, G_FILE_TEST_IS_DIR)) {
        message = g_strdup("The selected parent directory does not exist.");
        type = GTK_MESSAGE_ERROR;
    } else if (g_file_test(destination, G_FILE_TEST_EXISTS) ||
               g_file_test(destination, G_FILE_TEST_IS_SYMLINK)) {
        message = g_strdup_printf(
            "Installation refused.\n\n%s already exists.\n"
            "No files have been changed.", destination);
        type = GTK_MESSAGE_WARNING;
    } else {
        message = g_strdup_printf(
            "Destination is available:\n\n%s\n\n"
            "No files have been changed.\n"
            "Downloading will be enabled in the next stage.",
            destination);
        type = GTK_MESSAGE_INFO;
    }

    GtkWidget *dialog = gtk_message_dialog_new(
        GTK_WINDOW(window), GTK_DIALOG_MODAL,
        type, GTK_BUTTONS_CLOSE, "%s", message);

    theme_dialog(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);

    g_free(message);
    g_free(destination);
    g_free(parent);
}

static void on_hvsc_open_folder(GtkButton *button, gpointer data)
{
    (void)button;

    GtkFileChooser *chooser = GTK_FILE_CHOOSER(data);
    char *folder = gtk_file_chooser_get_filename(chooser);
    if (!folder) return;

    GError *error = NULL;
    char *argv[] = { "xdg-open", folder, NULL };

    if (!g_spawn_async(NULL, argv, NULL,
                       G_SPAWN_SEARCH_PATH,
                       NULL, NULL, NULL, &error)) {
        g_warning("Cannot open HVSC folder: %s", error->message);
        g_clear_error(&error);
    }

    g_free(folder);
}

static void open_playlist_file(const char *filename);

/* Download into a persistent per-file directory so saved M3U playlists
 * continue to work after restarting the player. No shell commands are used. */
#define URL_DOWNLOAD_LIMIT (64u * 1024u * 1024u)

typedef struct {
    gchar *url;
    gboolean enqueue;
    gchar *browser_dir;
    gchar *browser_file;
    gchar *browser_name;
    GError *browser_error;
    GtkWidget *dialog;
    GCancellable *cancel;
} UrlDownload;

static const char *const soundtrack_extensions[] = {
    "mp4", "m4v", "mkv", "avi", "mov", "webm", "mpeg", "mpg", "ogv",
    "wmv", "asf", "flv", "vob", "ts", "mts", "m2ts", "3gp"
};

static gboolean soundtrack_filename(const char *path)
{
    const char *dot = strrchr(path, '.');
    for (guint i = 0; dot && i < G_N_ELEMENTS(soundtrack_extensions); ++i)
        if (!g_ascii_strcasecmp(dot + 1, soundtrack_extensions[i])) return TRUE;
    return FALSE;
}

static void add_soundtrack_patterns(GtkFileFilter *filter)
{
    for (guint i = 0; i < G_N_ELEMENTS(soundtrack_extensions); ++i) {
        GString *pattern = g_string_new("*.");
        for (const char *p = soundtrack_extensions[i]; *p; ++p)
            g_string_append_printf(pattern, "[%c%c]", *p, g_ascii_toupper(*p));
        gtk_file_filter_add_pattern(filter, pattern->str);
        g_string_free(pattern, TRUE);
    }
}

static gboolean playlist_is_audio_filename(const gchar *filename);

static void url_download_free(gpointer data)
{
    UrlDownload *job = data;
    if (job->browser_file) g_unlink(job->browser_file);
    if (job->browser_dir) g_rmdir(job->browser_dir);
    g_free(job->browser_dir);
    g_free(job->browser_file);
    g_free(job->browser_name);
    g_clear_error(&job->browser_error);
    g_free(job->url);
    g_object_unref(job->cancel);
    g_free(job);
}

static gchar *url_audio_name(const gchar *candidate, gboolean require_extension)
{
    if (!candidate || !*candidate || !g_utf8_validate(candidate, -1, NULL))
        return NULL;
    gchar *name = g_path_get_basename(candidate);
    /* AMP supplies tunes such as MOD.Title.gz and XM.Title.gz. */
    gsize len = strlen(name);
    if (len > 3 && !g_ascii_strcasecmp(name + len - 3, ".gz"))
        name[len - 3] = '\0';
    if (strlen(name) > 240 || name[0] == '.' ||
        strpbrk(name, "\\\r\n\t") || (require_extension && !playlist_is_audio_filename(name) &&
         g_ascii_strncasecmp(name, "XM.", 3) && g_ascii_strncasecmp(name, "S3M.", 4) &&
         g_ascii_strncasecmp(name, "IT.", 3))) {
        g_free(name);
        return NULL;
    }
    for (const gchar *p = name; *p; ++p) {
        if ((guchar)*p < 32 || *p == 127) {
            g_free(name);
            return NULL;
        }
    }
    return name;
}

/* URI paths may be encoded by libsoup. Decode only the final segment,
 * rejecting escaped path separators and embedded NULs. */
static gchar *url_audio_uri_name(GUri *uri, gboolean fragment, gboolean require_extension)
{
    const gchar *value = fragment ? g_uri_get_fragment(uri) : g_uri_get_path(uri);
    if (!value || !*value) return NULL;
    const gchar *base = strrchr(value, '/');
    base = base ? base + 1 : value;
    GUriFlags flags = g_uri_get_flags(uri);
    gboolean encoded = (flags & G_URI_FLAGS_ENCODED) ||
        (flags & (fragment ? G_URI_FLAGS_ENCODED_FRAGMENT : G_URI_FLAGS_ENCODED_PATH));
    gchar *decoded = encoded ? g_uri_unescape_string(base, "/\\") : g_strdup(base);
    gchar *name = decoded ? url_audio_name(decoded, require_extension) : NULL;
    g_free(decoded);
    return name;
}

static gboolean modland_file_uri(GUri *uri)
{
    if (!uri) return FALSE;
    const gchar *host = g_uri_get_host(uri);
    const gchar *path = g_uri_get_path(uri);
    return host && !g_ascii_strcasecmp(host, "ftp.modland.com") &&
           path && g_str_has_prefix(path, "/pub/modules/") && !g_str_has_suffix(path, "/");
}

static void url_download_worker(GTask *task, gpointer source,
                                gpointer task_data, GCancellable *cancel)
{
    (void)source;
    UrlDownload *job = task_data;
    GError *error = NULL;
    SoupSession *session = NULL;
    SoupMessage *message = NULL;
    GInputStream *input = NULL;
    GFileOutputStream *output = NULL;
    GFile *file = NULL;
    gchar *name = NULL, *path = NULL, *directory = NULL, *root = NULL;
    GUri *original = NULL;
    GHashTable *params = NULL;
    gboolean success = FALSE;
    gsize total = 0;

    gboolean probe_module = FALSE;
    if (job->browser_file) {
        g_autoptr(GFile) staged = g_file_new_for_path(job->browser_file);
        input = G_INPUT_STREAM(g_file_read(staged, cancel, &error));
        if (!input) goto done;
        name = url_audio_name(job->browser_name, TRUE);
        if (!name) {
            name = url_audio_name(job->browser_name, FALSE);
            probe_module = TRUE;
        }
    } else {
        session = soup_session_new_with_options("timeout", 30u, NULL);
        message = soup_message_new("GET", job->url);
        if (!message) {
            g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                "Invalid HTTP or HTTPS URL.");
            goto done;
        }
        original = g_uri_parse(job->url, G_URI_FLAGS_ENCODED_PATH |
                               G_URI_FLAGS_ENCODED_FRAGMENT, &error);
        if (!original) goto done;
        input = soup_session_send(session, message, cancel, &error);
        if (!input) goto done;
        guint status = soup_message_get_status(message);
        if (status < 200 || status >= 300) {
            g_set_error(&error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "Server returned HTTP %u.", status);
            goto done;
        }
        SoupMessageHeaders *headers = soup_message_get_response_headers(message);
        const gchar *type = soup_message_headers_get_content_type(headers, NULL);
        if (type && (g_ascii_strcasecmp(type, "text/html") == 0 ||
                     g_ascii_strcasecmp(type, "application/xhtml+xml") == 0)) {
            g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                "This URL returned a web page. Copy the actual download link.");
            goto done;
        }
        if (soup_message_headers_get_content_length(headers) > URL_DOWNLOAD_LIMIT) {
            g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                "Download exceeds the 64 MiB limit.");
            goto done;
        }
        /* Prefer the explicit URL filename when present; Content-Disposition
         * remains a fallback for opaque download endpoints. */
        name = url_audio_uri_name(original, TRUE, TRUE);
        if (!name) name = url_audio_uri_name(soup_message_get_uri(message), FALSE, TRUE);
        if (!name) name = url_audio_uri_name(original, FALSE, TRUE);
        if (!name && soup_message_headers_get_content_disposition(headers, NULL, &params) && params)
            name = url_audio_name(g_hash_table_lookup(params, "filename"), TRUE);
        if (!name && modland_file_uri(original)) {
            name = url_audio_uri_name(original, FALSE, FALSE);
            probe_module = TRUE;
        }
    }
    if (!name) {
        g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "No supported audio filename was found in the download link or response.");
        goto done;
    }
    GInputStream *buffered = g_buffered_input_stream_new(input);
    g_object_unref(input);
    input = buffered;
    if (g_buffered_input_stream_fill(G_BUFFERED_INPUT_STREAM(input), 2, cancel, &error) < 0)
        goto done;
    gsize available;
    const guint8 *bytes = g_buffered_input_stream_peek_buffer(G_BUFFERED_INPUT_STREAM(input),
                                                              &available);
    if (available >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b) {
        GZlibDecompressor *gzip = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP);
        input = g_converter_input_stream_new(buffered, G_CONVERTER(gzip));
        g_object_unref(gzip);
        g_object_unref(buffered);
    }
    root = g_build_filename(g_get_user_data_dir(), "modulez-player", "downloads", NULL);
    if (g_mkdir_with_parents(root, 0700) != 0) {
        g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Could not create the download directory.");
        goto done;
    }
    directory = g_build_filename(root, "url-XXXXXX", NULL);
    if (!g_mkdtemp(directory)) {
        g_clear_pointer(&directory, g_free);
        g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Could not create a private download folder.");
        goto done;
    }
    path = g_build_filename(directory, name, NULL);
    file = g_file_new_for_path(path);
    output = g_file_create(file, G_FILE_CREATE_PRIVATE, cancel, &error);
    if (!output) goto done;
    guint8 buffer[32768];
    for (;;) {
        gssize count = g_input_stream_read(input, buffer, sizeof buffer, cancel, &error);
        if (count < 0) goto done;
        if (count == 0) break;
        if ((gsize)count > URL_DOWNLOAD_LIMIT - total) {
            g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED,
                                "Download exceeds the 64 MiB limit.");
            goto done;
        }
        if (!g_output_stream_write_all(G_OUTPUT_STREAM(output), buffer,
                                       (gsize)count, NULL, cancel, &error)) goto done;
        total += (gsize)count;
    }
    if (!total) {
        g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "The downloaded file was empty.");
        goto done;
    }
    if (!g_output_stream_close(G_OUTPUT_STREAM(output), cancel, &error)) goto done;
    if (g_cancellable_set_error_if_cancelled(cancel, &error)) goto done;
    if (probe_module && xmp_test_module(path, NULL) != 0) {
        g_set_error(&error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "Downloaded %s, but the tracker decoder did not recognize its format.", name);
        goto done;
    }
    success = TRUE;

done:
    if (output) {
        g_output_stream_close(G_OUTPUT_STREAM(output), NULL, NULL);
        g_object_unref(output);
    }
    if (input) {
        g_input_stream_close(input, NULL, NULL);
        g_object_unref(input);
    }
    g_clear_object(&file);
    g_clear_pointer(&params, g_hash_table_unref);
    g_clear_pointer(&original, g_uri_unref);
    g_clear_object(&message);
    g_clear_object(&session);
    if (!success) {
        if (path) g_unlink(path);
        if (directory) g_rmdir(directory);
    }
    g_free(directory);
    g_free(root);
    g_free(name);
    if (success) g_task_return_pointer(task, path, g_free);
    else {
        g_free(path);
        g_task_return_error(task, error);
    }
}

static void url_download_dialog_destroy(GtkWidget *widget, gpointer data)
{
    (void)widget;
    UrlDownload *job = data;
    job->dialog = NULL;
    g_cancellable_cancel(job->cancel);
}

static void url_download_response(GtkDialog *dialog, gint response, gpointer data)
{
    (void)response;
    UrlDownload *job = data;
    g_cancellable_cancel(job->cancel);
    gtk_dialog_set_response_sensitive(dialog, GTK_RESPONSE_CANCEL, FALSE);
}

static void append_playlist_path(const gchar *path)
{
    gchar *base = g_path_get_basename(path);
    GtkTreeIter iter;
    gtk_list_store_insert_with_values(playlist_store, &iter, -1,
                                      0, base, 1, path, -1);
    g_free(base);
}

static void url_download_complete(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)source;
    (void)data;
    GTask *task = G_TASK(result);
    UrlDownload *job = g_task_get_task_data(task);
    GError *error = NULL;
    gchar *path = g_task_propagate_pointer(task, &error);
    gboolean cancelled = g_cancellable_is_cancelled(job->cancel);
    if (job->dialog) {
        /* Disconnect destroy cancellation before normal completion. */
        g_signal_handlers_disconnect_by_func(job->dialog, url_download_dialog_destroy, job);
        gtk_widget_destroy(job->dialog);
        job->dialog = NULL;
        if (path && !cancelled) {
            if (job->enqueue) {
                append_playlist_path(path);
                set_status("Track added to playlist");
            } else {
                open_playlist_file(path);
            }
        } else if (!cancelled && error) {
            GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(window),
                GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", error->message);
            theme_dialog(message);
            gtk_dialog_run(GTK_DIALOG(message));
            gtk_widget_destroy(message);
        }
    }
    g_free(path);
    g_clear_error(&error);
}

static GTask *new_download_task(gchar *url, gboolean enqueue)
{
    UrlDownload *job = g_new0(UrlDownload, 1);
    job->url = url;
    job->enqueue = enqueue;
    job->cancel = g_cancellable_new();
    job->dialog = gtk_dialog_new_with_buttons("Downloading audio", GTK_WINDOW(window),
        GTK_DIALOG_DESTROY_WITH_PARENT | (enqueue ? 0 : GTK_DIALOG_MODAL),
        "_Cancel", GTK_RESPONSE_CANCEL, NULL);
    theme_dialog(job->dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(job->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 16);
    GtkWidget *spinner = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(spinner));
    gtk_box_pack_start(GTK_BOX(content), spinner, FALSE, FALSE, 8);
    gtk_box_pack_start(GTK_BOX(content), gtk_label_new("Downloading audio file…"), FALSE, FALSE, 8);
    g_signal_connect(job->dialog, "response", G_CALLBACK(url_download_response), job);
    g_signal_connect(job->dialog, "destroy", G_CALLBACK(url_download_dialog_destroy), job);
    gtk_widget_show_all(job->dialog);
    GTask *task = g_task_new(NULL, job->cancel, url_download_complete, NULL);
    g_task_set_task_data(task, job, url_download_free);
    /* Worker handles cancellation explicitly, including partial-file cleanup. */
    g_task_set_check_cancellable(task, FALSE);
    return task;
}

static gboolean start_url_download(gchar *url, gboolean enqueue)
{
    g_strstrip(url);
    GUri *uri = g_uri_parse(url, G_URI_FLAGS_NONE, NULL);
    if (!uri || !g_uri_get_scheme(uri) || !g_uri_get_host(uri) || !*g_uri_get_host(uri) ||
        g_uri_get_userinfo(uri) ||
        (g_ascii_strcasecmp(g_uri_get_scheme(uri), "https") &&
         g_ascii_strcasecmp(g_uri_get_scheme(uri), "http"))) {
        if (uri) g_uri_unref(uri);
        g_free(url);
        GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(window),
            GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
            "Enter a valid HTTP or HTTPS download URL without credentials.");
        theme_dialog(message);
        gtk_dialog_run(GTK_DIALOG(message));
        gtk_widget_destroy(message);
        return FALSE;
    }
    g_uri_unref(uri);
    GTask *task = new_download_task(url, enqueue);
    g_task_run_in_thread(task, url_download_worker);
    g_object_unref(task);
    return TRUE;
}

static void on_open_url(GtkButton *button, gpointer data)
{
    (void)button;
    gboolean enqueue = GPOINTER_TO_INT(data);
    GtkWidget *dialog = gtk_dialog_new_with_buttons(enqueue ? "Add URL to playlist" : "Open URL", GTK_WINDOW(window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL, enqueue ? "_Add" : "_Open", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    GtkWidget *label = gtk_label_new("Paste a direct HTTP or HTTPS audio download link:");
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_width_chars(GTK_ENTRY(entry), 55);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 6);
    gtk_box_pack_start(GTK_BOX(content), entry, FALSE, FALSE, 6);
    gtk_widget_show_all(dialog);
    gchar *url = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT)
        url = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
    gtk_widget_destroy(dialog);
    if (!url) return;
    start_url_download(url, enqueue);
}

static void adlib_add_file_patterns(GtkFileFilter *filter)
{
    for (const char *const *ext = adlib_extensions; *ext; ++ext) {
        g_autofree char *lower = g_strconcat("*", *ext, NULL);
        g_autofree char *upper = g_ascii_strup(lower, -1);
        gtk_file_filter_add_pattern(filter, lower);
        gtk_file_filter_add_pattern(filter, upper);
    }
}

static void on_open(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Open module", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Open", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    restore_last_folder(dialog);

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Music and soundtracks");

    const char *patterns[] = {
        "*.mod", "*.MOD", "*.xm", "*.XM", "*.it", "*.IT",
        "*.mid", "*.MID", "*.midi", "*.MIDI", "*.kar", "*.KAR",
        "*.s3m", "*.S3M", "*.mptm", "*.MPTM", "*.mtm", "*.MTM",
        "*.669", "*.amf", "*.med", "*.okt", "*.ult", "*.sid", "*.SID",
        "*.rsid", "*.RSID", "*.psid", "*.PSID",
        "*.mp3", "*.MP3", "*.wav", "*.WAV", "*.m4a", "*.M4A",
        "*.aac", "*.AAC", "*.ogg", "*.OGG", "*.oga", "*.OGA", "*.opus", "*.OPUS",
        "*.flac", "*.FLAC", "*.weba", "*.WEBA", "*.mka", "*.MKA",
        "*.aiff", "*.aif", "*.wma",
        "*.pt3", "*.PT3", "*.pt2", "*.PT2", "*.ay", "*.AY",
        "*.vtx", "*.VTX", "*.ym", "*.YM", "*.stc", "*.STC",
        "*.spc", "*.SPC", "*.s98", "*.S98", "*.sap", "*.SAP", "*.emul", "*.EMUL",
        "*.sqt", "*.SQT", "*.psg", "*.PSG", "*.asc", "*.ASC"
    };

    for (size_t i = 0; i < sizeof(patterns) / sizeof(patterns[0]); i++)
        gtk_file_filter_add_pattern(filter, patterns[i]);
    add_soundtrack_patterns(filter);

#ifdef ENABLE_RMF
    gtk_file_filter_add_pattern(filter, "*.rmf");
    gtk_file_filter_add_pattern(filter, "*.RMF");
#endif
    adlib_add_file_patterns(filter);
    uade_add_file_patterns(filter);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);

    GtkFileFilter *all_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(all_filter, "All files");
    gtk_file_filter_add_pattern(all_filter, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all_filter);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        remember_last_folder(dialog);
        char *filename =
            gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (filename) {
            open_playlist_file(filename);
            g_free(filename);
        }
    }

    gtk_widget_destroy(dialog);
}

#ifdef ENABLE_WAV_EXPORT
static void free_wav_export_task(WavExportTask *task)
{
    if (!task) return;
    g_free(task->source);
    if (task->request.format == EXPORT_WAV_MIDI)
        g_free((gpointer)task->request.soundfont);
    g_free(task->destination);
    g_free(task);
}

static gpointer wav_export_worker(gpointer data)
{
    WavExportTask *task = data;
    task->succeeded = export_wav_render(&task->request, &task->progress,
                                       &task->cancel,
                                       task->error, sizeof(task->error));
    g_atomic_int_set(&task->finished, 1);
    return NULL;
}

static void on_wav_export_response(GtkDialog *dialog, gint response,
                                   gpointer data)
{
    WavExportTask *task = data;
    if (response != GTK_RESPONSE_CANCEL &&
        response != GTK_RESPONSE_DELETE_EVENT)
        return;

    g_atomic_int_set(&task->cancel, 1);
    gtk_dialog_set_response_sensitive(dialog, GTK_RESPONSE_CANCEL, FALSE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(task->progress_bar),
                              "Cancelling export…");
}

static gboolean on_wav_export_delete(GtkWidget *dialog, GdkEvent *event,
                                     gpointer data)
{
    (void)dialog;
    (void)event;
    WavExportTask *task = data;
    g_atomic_int_set(&task->cancel, 1);
    return TRUE; /* Keep the dialog alive until the worker has exited. */
}

static void export_folder_opened(GObject *source, GAsyncResult *result, gpointer data)
{
    GtkWidget *dialog = GTK_WIDGET(data);
    g_autoptr(GError) error = NULL;
    gboolean opened = g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, &error);
    if (gtk_widget_get_visible(dialog)) {
        if (opened) {
            gtk_widget_destroy(dialog);
        } else {
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
                "Could not open %s: %s",
                (const char *)g_object_get_data(G_OBJECT(dialog), "output-folder"), error->message);
            gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog), GTK_RESPONSE_APPLY, TRUE);
        }
    }
    g_object_unref(dialog);
}

static void on_export_result_response(GtkDialog *dialog, gint response, gpointer data)
{
    (void)data;
    if (response != GTK_RESPONSE_APPLY) {
        gtk_widget_destroy(GTK_WIDGET(dialog));
        return;
    }
    const char *folder = g_object_get_data(G_OBJECT(dialog), "output-folder");
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_SEARCH_PATH_FROM_ENVP);
    const char *vars = g_getenv("MODULEZ_HOST_VARS");
    if (vars) {
        g_auto(GStrv) names = g_strsplit(vars, " ", -1);
        for (char **name = names; *name; ++name) {
            g_autofree char *key = g_strconcat("MODULEZ_HOST_", *name, NULL);
            const char *value = g_getenv(key);
            if (value)
                g_subprocess_launcher_setenv(launcher, *name, value, TRUE);
            else
                g_subprocess_launcher_unsetenv(launcher, *name);
        }
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) process = g_subprocess_launcher_spawn(
        launcher, &error, "xdg-open", folder, NULL);
    if (!process) {
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
            "Could not open %s: %s", folder, error->message);
        return;
    }
    gtk_dialog_set_response_sensitive(dialog, GTK_RESPONSE_APPLY, FALSE);
    g_subprocess_wait_check_async(process, NULL, export_folder_opened, g_object_ref(dialog));
}

static void show_export_result(GtkWidget *message, const char *folder)
{
    if (folder) {
        g_object_set_data_full(G_OBJECT(message), "output-folder", g_strdup(folder), g_free);
        gtk_dialog_add_button(GTK_DIALOG(message), "_Open Folder", GTK_RESPONSE_APPLY);
    }
    gtk_dialog_set_default_response(GTK_DIALOG(message), GTK_RESPONSE_CLOSE);
    theme_dialog(message);
    g_signal_connect(message, "response", G_CALLBACK(on_export_result_response), NULL);
    gtk_widget_show(message);
}

static gboolean update_wav_export_dialog(gpointer data)
{
    WavExportTask *task = data;

    if (g_atomic_int_get(&task->finished)) {
        g_thread_join(task->thread);
        task->progress_timer = 0;
        active_wav_export = NULL;
        gtk_widget_destroy(task->dialog);

        if (task->succeeded) {
            set_status("WAV export completed successfully");
            GtkWidget *message = gtk_message_dialog_new(
                GTK_WINDOW(window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE,
                "WAV exported successfully:\n%s", task->destination);
            g_autofree char *folder = g_path_get_dirname(task->destination);
            show_export_result(message, folder);
        } else if (!g_atomic_int_get(&task->cancel)) {
            set_status(task->error[0] ? task->error : "WAV export failed");
            GtkWidget *message = gtk_message_dialog_new(
                GTK_WINDOW(window), GTK_DIALOG_MODAL,
                GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
                "WAV export failed:\n%s", task->error);
            theme_dialog(message);
            gtk_dialog_run(GTK_DIALOG(message));
            gtk_widget_destroy(message);
        } else {
            set_status("WAV export cancelled");
        }

        free_wav_export_task(task);
        return G_SOURCE_REMOVE;
    }

    int progress = g_atomic_int_get(&task->progress);
    if (progress < 0) {
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(task->progress_bar));
    } else {
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(task->progress_bar),
                                      progress / 100.0);
        if (!g_atomic_int_get(&task->cancel)) {
            char message[64];
            g_snprintf(message, sizeof(message), "Rendering… %d%%", progress);
            gtk_progress_bar_set_text(GTK_PROGRESS_BAR(task->progress_bar),
                                      message);
        }
    }
    return G_SOURCE_CONTINUE;
}

static void on_record_radio(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    if (recording_temp) {
        finish_radio_recording();
        return;
    }
    if (playback_mode != PLAYBACK_RADIO || !decoder_thread || stopped) {
        set_status("Play a radio station before recording");
        return;
    }
    guint session = radio_session;
    GtkWidget *chooser = gtk_file_chooser_dialog_new("Record radio to WAV", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL, "_Record", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(chooser);
    restore_output_folder(chooser);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(chooser), TRUE);
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autofree char *name = g_date_time_format(now, "Radio %Y-%m-%d %H-%M-%S.wav");
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), name);
    g_autofree char *dest = NULL;
    if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT)
        dest = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
    gtk_widget_destroy(chooser);
    if (!dest || session != radio_session) return;
    g_autofree char *directory = g_path_get_dirname(dest);
    g_autofree char *temp = g_build_filename(directory, ".modulez-radio-XXXXXX", NULL);
    int fd = g_mkstemp(temp);
    g_autoptr(GError) error = NULL;
    ExportEncoder *encoder = NULL;
    if (fd < 0) {
        g_set_error_literal(&error, G_FILE_ERROR, g_file_error_from_errno(errno), g_strerror(errno));
    } else {
        close(fd);
        const BatchFormat wav = {"WAV", "wav", "pcm_s16le", "wav", AUDIO_RATE, 0};
        encoder = export_encoder_open(temp, &wav, radio_name, NULL, &error);
        if (!encoder) g_unlink(temp);
    }
    if (!encoder) {
        GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(window), GTK_DIALOG_MODAL,
            GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "Could not start recording: %s", error->message);
        theme_dialog(message);
        gtk_dialog_run(GTK_DIALOG(message));
        gtk_widget_destroy(message);
        return;
    }
    remember_output_folder(directory);
    recording_temp = g_steal_pointer(&temp);
    recording_destination = g_steal_pointer(&dest);
    g_mutex_lock(&recording_mutex);
    recorded_frames = 0;
    radio_encoder = encoder;
    g_mutex_unlock(&recording_mutex);
    gtk_button_set_label(GTK_BUTTON(record_button), "Stop Recording");
    gtk_label_set_text(GTK_LABEL(record_label), "Recording WAV…");
}

static void on_export_wav(GtkMenuItem *item, gpointer data)
{
    (void)item;
    (void)data;

    if (active_wav_export) {
        set_status("A WAV export is already running");
        return;
    }
    if (playback_mode == PLAYBACK_RADIO || playback_mode == PLAYBACK_NONE || !current_file[0]) {
        set_status("Open a music file before exporting it");
        return;
    }

    ExportWavFormat format = playback_mode == PLAYBACK_ADLIB ? EXPORT_WAV_ADLIB : EXPORT_WAV_FFMPEG;
    unsigned int sid_subtune = 0;
    const char *source = current_file;
    if (playback_mode == PLAYBACK_MODULE) {
        format = EXPORT_WAV_XMP;
    } else if (playback_mode == PLAYBACK_SID) {
        format = EXPORT_WAV_SID;
        SDL_LockAudioDevice(audio_device);
        if (sid_audio) sid_subtune = sid_audio_current_song(sid_audio);
        SDL_UnlockAudioDevice(audio_device);
    } else if (playback_mode == PLAYBACK_UADE) {
        format = EXPORT_WAV_UADE;
    } else if (playback_mode == PLAYBACK_MIDI) {
        format = EXPORT_WAV_MIDI;
    } else if (playback_mode == PLAYBACK_ZX ||
               (file_audio_mode() && zx_active_wav)) {
        format = EXPORT_WAV_ZXTUNE;
        if (zx_active_source) source = zx_active_source;
    }

    /* Modal dialogs still run timers: playlist advancement must not change
     * the source selected for this export or free its backing path. */
    g_autofree gchar *source_snapshot = g_strdup(source);
    source = source_snapshot;

    GtkWidget *chooser = gtk_file_chooser_dialog_new(
        "Export audio to WAV", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_SAVE,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Export", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(chooser);
    restore_output_folder(chooser);

    GtkWidget *uade_limit_toggle = NULL;
    GtkWidget *uade_limit_seconds = NULL;
    if (format == EXPORT_WAV_UADE) {
        GtkWidget *options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        GtkWidget *description = gtk_label_new(
            "Export until song ends. For looping tunes, enable a time limit.");
        gtk_label_set_xalign(GTK_LABEL(description), 0.0f);
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        uade_limit_toggle = gtk_check_button_new_with_label("Limit to");
        uade_limit_seconds = gtk_spin_button_new_with_range(1, 3600, 5);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(uade_limit_seconds), 180);
        g_object_bind_property(uade_limit_toggle, "active",
                               uade_limit_seconds, "sensitive",
                               G_BINDING_SYNC_CREATE);
        gtk_box_pack_start(GTK_BOX(row), uade_limit_toggle, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), uade_limit_seconds, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(row), gtk_label_new("seconds"), FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(options), description, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(options), row, FALSE, FALSE, 0);
        gtk_widget_show_all(options);
        gtk_file_chooser_set_extra_widget(GTK_FILE_CHOOSER(chooser), options);
    }

    gchar *base = g_path_get_basename(source);
    char *extension = strrchr(base, '.');
    if (extension) *extension = '\0';
    gchar *suggested = g_strconcat(base, ".wav", NULL);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), suggested);
    g_free(suggested);
    g_free(base);

    gchar *destination = NULL;
    unsigned int uade_seconds = 0;
    if (gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT) {
        destination = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
        if (uade_limit_toggle &&
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(uade_limit_toggle)))
            uade_seconds = gtk_spin_button_get_value_as_int(
                GTK_SPIN_BUTTON(uade_limit_seconds));
    }
    gtk_widget_destroy(chooser);
    if (!destination) return;

    const char *dot = strrchr(destination, '.');
    if (!dot || g_ascii_strcasecmp(dot, ".wav") != 0) {
        gchar *with_extension = g_strconcat(destination, ".wav", NULL);
        g_free(destination);
        destination = with_extension;
    }

    /* Confirm the final path, including any appended .wav extension. The
     * file chooser may only have checked the name without that extension. */
    if (g_file_test(destination, G_FILE_TEST_EXISTS) ||
        g_file_test(destination, G_FILE_TEST_IS_SYMLINK)) {
        GtkWidget *replace_dialog = gtk_message_dialog_new(
            GTK_WINDOW(window), GTK_DIALOG_MODAL,
            GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
            "This file already exists:\n%s\n\nReplace it with the exported WAV?",
            destination);
        theme_dialog(replace_dialog);
        gtk_dialog_add_buttons(GTK_DIALOG(replace_dialog),
                               "_Cancel", GTK_RESPONSE_CANCEL,
                               "_Replace", GTK_RESPONSE_ACCEPT, NULL);
        gboolean replace = gtk_dialog_run(GTK_DIALOG(replace_dialog)) ==
                           GTK_RESPONSE_ACCEPT;
        gtk_widget_destroy(replace_dialog);
        if (!replace) {
            g_free(destination);
            return;
        }
    }

    unsigned int sid_seconds = 180;
    if (format == EXPORT_WAV_SID) {
        GtkWidget *duration_dialog = gtk_dialog_new_with_buttons(
            "SID export duration",
            GTK_WINDOW(window), GTK_DIALOG_MODAL,
            "_Cancel", GTK_RESPONSE_CANCEL,
            "_Continue", GTK_RESPONSE_ACCEPT, NULL);
        theme_dialog(duration_dialog);
        GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(duration_dialog));
        GtkWidget *description = gtk_label_new(
            "SID files do not contain a fixed duration.\n"
            "How many seconds should be exported?");
        GtkWidget *seconds = gtk_spin_button_new_with_range(1, 3600, 5);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(seconds), 180);
        gtk_box_pack_start(GTK_BOX(area), description, FALSE, FALSE, 8);
        gtk_box_pack_start(GTK_BOX(area), seconds, FALSE, FALSE, 8);
        gtk_widget_show_all(duration_dialog);
        gboolean accepted = gtk_dialog_run(GTK_DIALOG(duration_dialog)) ==
                            GTK_RESPONSE_ACCEPT;
        if (accepted)
            sid_seconds = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(seconds));
        gtk_widget_destroy(duration_dialog);
        if (!accepted) {
            g_free(destination);
            return;
        }
    }

    g_autofree char *output_dir = g_path_get_dirname(destination);
    remember_output_folder(output_dir);
    WavExportTask *task = g_new0(WavExportTask, 1);
    task->source = g_strdup(source);
    task->destination = destination;
    task->request.source = task->source;
    task->request.destination = task->destination;
    task->request.format = format;
    task->request.sid_seconds = sid_seconds;
    task->request.uade_seconds = uade_seconds;
    task->request.sid_subtune = sid_subtune;
    task->request.soundfont = NULL;
    if (format == EXPORT_WAV_MIDI) {
        /* Keep a private copy: the SoundFonts tab may change while exporting. */
        task->request.soundfont = g_strdup(midi_audio_soundfont(midi_audio));
    }
    task->dialog = gtk_dialog_new_with_buttons(
        "Exporting WAV", GTK_WINDOW(window), GTK_DIALOG_MODAL,
        "_Cancel Export", GTK_RESPONSE_CANCEL, NULL);
    theme_dialog(task->dialog);
    gtk_window_set_default_size(GTK_WINDOW(task->dialog), 420, -1);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(task->dialog));
    task->progress_bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(task->progress_bar), TRUE);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(task->progress_bar), "Starting…");
    gtk_box_pack_start(GTK_BOX(area), task->progress_bar, FALSE, FALSE, 8);
    g_signal_connect(task->dialog, "response",
                     G_CALLBACK(on_wav_export_response), task);
    g_signal_connect(task->dialog, "delete-event",
                     G_CALLBACK(on_wav_export_delete), task);

    active_wav_export = task;
    task->thread = g_thread_new("wav-export", wav_export_worker, task);
    task->progress_timer = g_timeout_add(100, update_wav_export_dialog, task);
    gtk_widget_show_all(task->dialog);
    set_status("Exporting audio to WAV in the background");
}
#endif

static gboolean playlist_play_index(gint index);

static void on_play(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    if (playback_mode == PLAYBACK_RADIO) {
        if (playing) on_stop(NULL, NULL);
        else start_radio();
        return;
    }
    close_pattern_preview();
    SDL_LockAudioDevice(audio_device);
    preview_sample = NULL;
    SDL_UnlockAudioDevice(audio_device);


    if (playback_mode == PLAYBACK_NONE && zx_pending) {
        zx_pending->autoplay = 1;
        set_status("Will play after ZX rendering finishes");
        return;
    }
    if (playback_mode == PLAYBACK_NONE) {
        if (!playlist_play_index(0))
            set_status("Add songs to the playlist to start playback");
        return;
    }

    if (file_audio_mode() &&
        (stopped || audio_ended || (!ffmpeg_audio && !adlib_audio))) {
        char filename[sizeof(current_file)];
        g_strlcpy(filename, zx_active_wav ? zx_active_wav : current_file,
                  sizeof(filename));
        if (!filename[0] || !open_file_audio(filename))
            return;
        if (zx_active_wav)
            zx_apply_labels();
    }
#ifdef ENABLE_ZXTUNE_NATIVE
    if (playback_mode == PLAYBACK_ZX &&
        (stopped || audio_ended || !zx_audio)) {
        char filename[sizeof(current_file)];
        g_strlcpy(filename, current_file, sizeof(filename));
        if (!filename[0] || !open_zx_native(filename))
            return;
    }
#endif

    if (playback_mode == PLAYBACK_UADE &&
        (stopped || audio_ended || !uade_audio)) {
        char filename[sizeof(current_file)];
        g_strlcpy(filename, current_file, sizeof(filename));
        if (!open_uade(filename)) {
            playback_mode = PLAYBACK_NONE;
            set_status("Could not restart UADE tune.");
            update_play_button();
            return;
        }
    }

    if (playing) {
        SDL_PauseAudioDevice(audio_device, 1);
        playing = 0;
        set_status("Paused");
    } else if (playback_mode == PLAYBACK_MODULE) {
        SDL_LockAudioDevice(audio_device);
        if (stopped || audio_ended) {
            xmp_restart_module(ctx);
            stopped = 0;
            audio_ended = 0;
        }
        playing = 1;
        SDL_UnlockAudioDevice(audio_device);
        SDL_PauseAudioDevice(audio_device, 0);
        set_status("Playing");
    } else if (playback_mode == PLAYBACK_SID) {
        SDL_LockAudioDevice(audio_device);
        if (stopped || audio_ended) {
            unsigned int song = sid_audio_current_song(sid_audio);
            if (!sid_audio || sid_audio_select_song(sid_audio, song) < 0) {
                SDL_UnlockAudioDevice(audio_device);
                set_status("Could not restart SID tune.");
                return;
            }
            stopped = 0;
            audio_ended = 0;
        }
        playing = 1;
        SDL_UnlockAudioDevice(audio_device);
        SDL_PauseAudioDevice(audio_device, 0);
        set_status("Playing SID tune");
    } else if (playback_mode == PLAYBACK_MIDI) {
        SDL_LockAudioDevice(audio_device);
        if (stopped || audio_ended) {
            if (!midi_audio || !midi_audio_restart(midi_audio)) {
                SDL_UnlockAudioDevice(audio_device);
                set_status("Could not restart MIDI file");
                return;
            }
        }
        stopped = 0;
        audio_ended = 0;
        playing = 1;
        SDL_UnlockAudioDevice(audio_device);
        SDL_PauseAudioDevice(audio_device, 0);
        set_status("Playing MIDI file");
    } else if (file_audio_mode()) {
        stopped = 0;
        audio_ended = 0;
        playing = 1;
        SDL_PauseAudioDevice(audio_device, 0);
        set_status("Playing");
    } else if (playback_mode == PLAYBACK_ZX ||
               playback_mode == PLAYBACK_UADE) {
        stopped = 0;
        audio_ended = 0;
        playing = 1;
        SDL_PauseAudioDevice(audio_device, 0);
        set_status(playback_mode == PLAYBACK_UADE ?
                   "Playing Amiga tune (UADE)" : "Playing chiptune");
    }

    update_play_button();
}

static void on_stop(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    close_pattern_preview();
    SDL_LockAudioDevice(audio_device);
    preview_sample = NULL;
    SDL_UnlockAudioDevice(audio_device);


    if (playback_mode == PLAYBACK_NONE && zx_pending) {
        zx_cancel_pending();
        gtk_label_set_text(GTK_LABEL(title_label), "No module loaded");
        set_status("ZX rendering cancelled");
        return;
    }
    if (playback_mode == PLAYBACK_NONE)
        return;

    SDL_PauseAudioDevice(audio_device, 1);

    if (playback_mode == PLAYBACK_MODULE) {
        SDL_LockAudioDevice(audio_device);
        xmp_stop_module(ctx);
        SDL_UnlockAudioDevice(audio_device);
    } else if (playback_mode == PLAYBACK_RADIO ||
               file_audio_mode() ||
               playback_mode == PLAYBACK_ZX ||
               playback_mode == PLAYBACK_UADE) {
        stop_ffmpeg_decoder();
    } else if (playback_mode == PLAYBACK_SID && sid_audio) {
        SDL_LockAudioDevice(audio_device);
        sid_audio_select_song(sid_audio, sid_audio_current_song(sid_audio));
        SDL_UnlockAudioDevice(audio_device);
    } else if (playback_mode == PLAYBACK_MIDI && midi_audio) {
        SDL_LockAudioDevice(audio_device);
        midi_audio_restart(midi_audio);
        SDL_UnlockAudioDevice(audio_device);
    }

    SDL_LockAudioDevice(audio_device);
    xmp_eq_reset_history(&equalizer);
    SDL_UnlockAudioDevice(audio_device);

    playing = 0;
    stopped = 1;
    audio_ended = 0;

    update_play_button();
    set_status("Stopped");
}

static gboolean playlist_skip_track(gint direction);

static void on_previous(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    playlist_skip_track(-1);
}

static void on_next(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    playlist_skip_track(1);
}

static void on_seek(GtkRange *range, gpointer data)
{
    (void)data;

    if (updating_seek || playback_mode == PLAYBACK_RADIO)
        return;

    close_pattern_preview();
    int ms = (int)gtk_range_get_value(range);
    if (playback_mode == PLAYBACK_UADE) {
        /* Stop destroys the state. Reopen it before queueing a seek. */
        if (!uade_audio || SDL_AtomicGet(&ffmpeg_decode_error)) {
            char filename[sizeof(current_file)];
            g_strlcpy(filename, current_file, sizeof(filename));
            if (!open_uade(filename)) {
                playback_mode = PLAYBACK_NONE;
                set_status("Could not reopen UADE tune for seeking.");
                update_play_button();
                return;
            }
        }
        SDL_LockAudioDevice(audio_device);
        ffmpeg_seek_target_ms = ms;
        SDL_AtomicAdd(&ffmpeg_seek_generation, 1);
        /* Discard buffered pre-seek PCM immediately. libuade is only called
         * by the worker, even when seeking while paused. */
        audio_ring_read_pos = audio_ring_write_pos = 0;
        ffmpeg_position_frames = (int64_t)ms * AUDIO_RATE / 1000;
        SDL_AtomicSet(&ffmpeg_decode_finished, 0);
        SDL_AtomicSet(&ffmpeg_decode_error, 0);
        SDL_AtomicSet(&ffmpeg_seek_requested, 1);
        audio_ended = stopped = 0;
        xmp_eq_reset_history(&equalizer);
        SDL_UnlockAudioDevice(audio_device);
        set_status("Seeking Amiga tune…");
        update_play_button();
        return;
    }

    if (playback_mode == PLAYBACK_MODULE && module_loaded) {
        SDL_LockAudioDevice(audio_device);
        xmp_seek_time(ctx, ms);
        audio_ended = 0;
        stopped = 0;
        SDL_UnlockAudioDevice(audio_device);
    } else if (playback_mode == PLAYBACK_MIDI && midi_audio) {
        SDL_LockAudioDevice(audio_device);
        if (audio_ended)
            midi_audio_restart(midi_audio);
        if (midi_audio_seek(midi_audio, ms)) {
            audio_ended = 0;
            stopped = 0;
        }
        SDL_UnlockAudioDevice(audio_device);
    } else if ((file_audio_mode() && (ffmpeg_audio || adlib_audio))
#ifdef ENABLE_ZXTUNE_NATIVE
               || (playback_mode == PLAYBACK_ZX && zx_audio)
#endif
               ) {
        SDL_LockAudioDevice(audio_device);
        ffmpeg_seek_target_ms = ms;
        SDL_AtomicAdd(&ffmpeg_seek_generation, 1);
        SDL_AtomicSet(&ffmpeg_seek_requested, 1);
        audio_ended = 0;
        stopped = 0;
        SDL_UnlockAudioDevice(audio_device);
    }
}




static gboolean draw_visualizer(GtkWidget *widget, cairo_t *cr,
                                gpointer data)
{
    (void)data;
    GtkAllocation a;
    gtk_widget_get_allocation(widget, &a);
    double w = a.width, h = a.height;
    if (w < 2 || h < 2) return FALSE;
    double baseline = h - 5.0;
    double max_height = MAX(1.0, h - 10.0);
    double radius = MIN(10.0, MIN(w, h) / 2.0);
    cairo_save(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, w-radius, radius, radius, -G_PI/2, 0);
    cairo_arc(cr, w-radius, h-radius, radius, 0, G_PI/2);
    cairo_arc(cr, radius, h-radius, radius, G_PI/2, G_PI);
    cairo_arc(cr, radius, radius, radius, G_PI, 3*G_PI/2);
    cairo_close_path(cr);
    cairo_clip(cr);

    cairo_set_source_rgb(cr, mini_viz_background.red,
                         mini_viz_background.green, mini_viz_background.blue);
    cairo_paint(cr);

    /* Subtle horizontal guides for the rising spectrum. */
    cairo_set_line_width(cr, 1.0);
    for (int i = 1; i <= 4; i++) {
        double y = baseline - max_height * i / 4.0;
        cairo_set_source_rgba(cr, mini_viz_accent.red, mini_viz_accent.green,
                              mini_viz_accent.blue, 0.14);
        cairo_move_to(cr, 7, y);
        cairo_line_to(cr, w - 7, y);
        cairo_stroke(cr);
    }

    double slot_width = MAX(1.0, (w - 20.0) / VIZ_BANDS);
    double bar_width = MAX(1.0, slot_width * 0.62);

    for (int i = 0; i < VIZ_BANDS; i++) {
        double level = viz_levels[i];
        double peak = viz_peaks[i];
        if (level < 0.0) level = 0.0;
        if (level > 1.0) level = 1.0;
        if (peak < level) peak = level;
        if (peak > 1.0) peak = 1.0;

        double x = 10.0 + i * slot_width + (slot_width - bar_width) / 2.0;
        double bh = level * max_height;
        double ph = peak * max_height;
        double t = (double)i / (VIZ_BANDS - 1);

        /* Preserve the original two-hue look, shifted with the accent slider. */
        double r = mini_viz_accent.red * (1.0 - t) + mini_viz_accent_second.red * t;
        double g = mini_viz_accent.green * (1.0 - t) + mini_viz_accent_second.green * t;
        double b = mini_viz_accent.blue * (1.0 - t) + mini_viz_accent_second.blue * t;

        /* Diffuse glow behind each bar. */
        cairo_set_source_rgba(cr, r, g, b, 0.12);
        cairo_rectangle(cr, x - 1.0, baseline - bh - 2.0,
                        bar_width + 2.0, bh + 4.0);
        cairo_fill(cr);

        /* Bright vertical gradient, rising from the baseline. */
        cairo_pattern_t *grad = cairo_pattern_create_linear(
            x, baseline - max_height, x, baseline);
        cairo_pattern_add_color_stop_rgba(grad, 0.0, r, g, b, 0.68);
        cairo_pattern_add_color_stop_rgba(grad, 1.0, r, g, b, 1.0);
        cairo_set_source(cr, grad);
        cairo_rectangle(cr, x, baseline - bh, bar_width, bh);
        cairo_fill(cr);
        cairo_pattern_destroy(grad);

        /* Bright peak-hold marker above each bar. */
        cairo_set_source_rgba(cr,
            0.35 + r * 0.65,
            0.35 + g * 0.65,
            0.35 + b * 0.65, 0.96);
        cairo_rectangle(cr, x, baseline - ph - 1.0,
                        bar_width, 2.0);
        cairo_fill(cr);
    }

    /* Crisp baseline. */
    cairo_set_source_rgba(cr, mini_viz_accent.red, mini_viz_accent.green,
                          mini_viz_accent.blue, 0.75);
    cairo_set_line_width(cr, 1.2);
    cairo_move_to(cr, 8, baseline);
    cairo_line_to(cr, w - 8, baseline);
    cairo_stroke(cr);
    cairo_restore(cr);

    return FALSE;
}

static void update_visualizer_spectrum(void)
{
    /* Let the bars and peak markers settle while playback is stopped. */
    if ((playback_mode != PLAYBACK_ZX &&
         playback_mode != PLAYBACK_MODULE &&
         !file_audio_mode() &&
         playback_mode != PLAYBACK_RADIO &&
         playback_mode != PLAYBACK_MIDI &&
         playback_mode != PLAYBACK_SID &&
         playback_mode != PLAYBACK_UADE) ||
        !playing || audio_ended) {
        for (int i = 0; i < VIZ_BANDS; i++) {
            viz_levels[i] *= 0.82;
            viz_peaks[i] *= 0.96;
        }
        return;
    }

    double re[VIZ_FFT_SIZE] = {0};
    double im[VIZ_FFT_SIZE] = {0};
    int16_t samples[VIZ_FFT_SIZE];

    /* Copy the ring while the audio callback is paused briefly. */
    SDL_LockAudioDevice(audio_device);
    unsigned int end = viz_write_pos;
    for (int i = 0; i < VIZ_FFT_SIZE; i++) {
        unsigned int pos = (end + VIZ_RING_SIZE - VIZ_FFT_SIZE + i)
                           % VIZ_RING_SIZE;
        samples[i] = viz_ring[pos];
    }
    SDL_UnlockAudioDevice(audio_device);

    /* Hann window. */
    for (int i = 0; i < VIZ_FFT_SIZE; i++) {
        double window = 0.5 - 0.5 * cos(
            2.0 * G_PI * i / (VIZ_FFT_SIZE - 1));
        re[i] = (samples[i] / 32768.0) * window;
    }

    /* Iterative radix-2 Cooley-Tukey FFT. */
    for (unsigned int i = 1, j = 0; i < VIZ_FFT_SIZE; i++) {
        unsigned int bit = VIZ_FFT_SIZE >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            double tmp = re[i]; re[i] = re[j]; re[j] = tmp;
            tmp = im[i]; im[i] = im[j]; im[j] = tmp;
        }
    }

    for (unsigned int len = 2; len <= VIZ_FFT_SIZE; len <<= 1) {
        double angle = -2.0 * G_PI / len;
        double wr0 = cos(angle), wi0 = sin(angle);
        for (unsigned int i = 0; i < VIZ_FFT_SIZE; i += len) {
            double wr = 1.0, wi = 0.0;
            for (unsigned int j = 0; j < len / 2; j++) {
                unsigned int u = i + j, v = u + len / 2;
                double vr = re[v] * wr - im[v] * wi;
                double vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
                double next_wr = wr * wr0 - wi * wi0;
                wi = wr * wi0 + wi * wr0;
                wr = next_wr;
            }
        }
    }

    /* Log-ish frequency bands, with smooth attack and decay. */
    for (int band = 0; band < VIZ_BANDS; band++) {
        int low = 2 + (int)(pow((VIZ_FFT_SIZE / 2.0) / 2.0,
                                (double)band / VIZ_BANDS));
        int high = 2 + (int)(pow((VIZ_FFT_SIZE / 2.0) / 2.0,
                                 (double)(band + 1) / VIZ_BANDS));
        if (high <= low) high = low + 1;
        if (high > VIZ_FFT_SIZE / 2) high = VIZ_FFT_SIZE / 2;

        double sum = 0.0;
        int count = 0;
        for (int k = low; k < high; k++) {
            sum += hypot(re[k], im[k]);
            count++;
        }
        double magnitude = count ? sum / count : 0.0;
        double raw_level = magnitude * 0.25;
        /* Soft compression: loud signals rise more gradually. */
        double target = raw_level / (1.0 + raw_level);

        if (target > viz_levels[band])
            viz_levels[band] += (target - viz_levels[band]) * 0.65;
        else
            viz_levels[band] *= 0.82;

        if (viz_levels[band] > viz_peaks[band])
            viz_peaks[band] = viz_levels[band];
        else
            viz_peaks[band] *= 0.96;
    }
}

static gboolean draw_scopes(GtkWidget *widget, cairo_t *cr,
                            gpointer data)
{
    (void)data;

    GtkAllocation allocation;
    gtk_widget_get_allocation(widget, &allocation);
    const int width = allocation.width;
    const int height = allocation.height;

    cairo_set_source_rgb(cr, 0.028, 0.060, 0.075);
    cairo_paint(cr);

    if ((playback_mode == PLAYBACK_RADIO ||
         playback_mode == PLAYBACK_ADLIB ||
         (zx_active_wav && file_audio_mode()) ||
         playback_mode == PLAYBACK_ZX || playback_mode == PLAYBACK_MIDI ||
         playback_mode == PLAYBACK_UADE) &&
        width >= 80 && height >= 20) {
        /* Both ZX backends expose mixed output. Do not represent this
         * waveform as separate AY chip channels. */
        int16_t waveform[2048];
        SDL_LockAudioDevice(audio_device);
        unsigned int start = (viz_write_pos + VIZ_RING_SIZE - 2048) %
                             VIZ_RING_SIZE;
        for (unsigned i = 0; i < 2048; ++i)
            waveform[i] = viz_ring[(start + i) % VIZ_RING_SIZE];
        SDL_UnlockAudioDevice(audio_device);

        cairo_set_source_rgb(cr, 0.73, 0.78, 0.84);
        cairo_move_to(cr, 12, 17);
        cairo_show_text(cr, playback_mode == PLAYBACK_MIDI
                              ? "MIDI - mixed audio waveform"
                              : playback_mode == PLAYBACK_ADLIB
                              ? "AdLib - mixed audio waveform"
                              : playback_mode == PLAYBACK_UADE
                              ? "Amiga (UADE) - mixed audio waveform"
                              : playback_mode == PLAYBACK_RADIO
                              ? "Radio - mixed audio waveform"
                              : rmf_is_path(zx_active_source) ? "Beatnik RMF - mixed audio waveform"
                              : "ZXTune - mixed audio waveform");
        cairo_set_source_rgb(cr, 0.35, 0.90, 0.65);
        cairo_set_line_width(cr, 1.0);
        for (int x = 0; x < width; ++x) {
            int idx = (int)((int64_t)x * 2048 / width);
            double y = height * 0.56 - waveform[idx] / 32768.0 *
                       (height * 0.35);
            if (x == 0)
                cairo_move_to(cr, x, y);
            else
                cairo_line_to(cr, x, y);
        }
        cairo_stroke(cr);
        return FALSE;
    }

    if (!module_loaded || !player_started || width < 80 || height < 20)
        return FALSE;

    /* Bounded waveform snapshots: sample data can change during playback.
     * Copy under the audio lock, then perform all Cairo work after unlocking. */
    float waveform[XMP_MAX_CHANNELS][512] = {{0}};
    SDL_LockAudioDevice(audio_device);

    struct xmp_module_info mi;
    struct xmp_frame_info fi;
    xmp_get_module_info(ctx, &mi);
    xmp_get_frame_info(ctx, &fi);

    struct xmp_module *mod = mi.mod;
    if (!mod) {
        SDL_UnlockAudioDevice(audio_device);
        return FALSE;
    }

    const int channels = MIN(mod->chn, XMP_MAX_CHANNELS);
    const int row_height = SCOPE_ROW_HEIGHT;
    const int plot_left = 42;
    const int plot_right = width - 12;
    const int plot_width = plot_right - plot_left;

    const int points = MIN(512, plot_width);
    for (int ch = 0; ch < channels; ++ch) {
        if (ch * row_height >= height) break;
        const struct xmp_channel_info *ci = &fi.channel_info[ch];
        /*
         * ci->sample is documented as the current sample number.
         * Treat positive values as one-based, and validate before access.
         */
        int sample_index = ci->sample > 0
                         ? (int)ci->sample - 1 : -1;

        if (sample_index >= 0 && sample_index < mod->smp &&
            mod->xxs && plot_width > 1) {
            struct xmp_sample *sp = &mod->xxs[sample_index];

            if (sp->data && sp->len > 0) {
                int sample_count = sp->len;
                int stereo = !!(sp->flg & XMP_SAMPLE_STEREO);
                int stride = stereo ? 2 : 1;
                unsigned int position = ci->position;
                int looping = !!(sp->flg & XMP_SAMPLE_LOOP);
                int loop_start = sp->lps;
                int loop_end = sp->lpe;

                if (position >= (unsigned int)sample_count)
                    position = (unsigned int)(sample_count - 1);

                /*
                 * Display a short moving section of the current sample.
                 * The loop bounds are used only when they are valid.
                 */
                int valid_loop = looping &&
                                 loop_start >= 0 &&
                                 loop_end > loop_start &&
                                 loop_end <= sample_count;

                int window_samples = 512;
                int step = window_samples / points;
                if (step < 1)
                    step = 1;

                for (int x = 0; x < points; ++x) {
                    long sample_pos = (long)position + (long)x * step;

                    if (sample_pos >= sample_count) {
                        if (valid_loop) {
                            long loop_len = loop_end - loop_start;
                            sample_pos = loop_start +
                                (sample_pos - loop_start) % loop_len;
                        } else {
                            sample_pos = sample_count - 1;
                        }
                    }

                    if (valid_loop && sample_pos >= loop_end) {
                        long loop_len = loop_end - loop_start;
                        sample_pos = loop_start +
                            (sample_pos - loop_start) % loop_len;
                    }

                    if (sample_pos < 0 || sample_pos >= sample_count)
                        continue;

                    long data_index = sample_pos * stride;
                    double amplitude;

                    if (sp->flg & XMP_SAMPLE_16BIT) {
                        const int16_t *pcm = (const int16_t *)sp->data;
                        amplitude = pcm[data_index] / 32768.0;
                    } else {
                        const int8_t *pcm = (const int8_t *)sp->data;
                        amplitude = pcm[data_index] / 128.0;
                    }

                    waveform[ch][x] = (float)amplitude;
                }
            }
        }

    }
    SDL_UnlockAudioDevice(audio_device);

    for (int ch = 0; ch < channels; ++ch) {
        int y = ch * row_height;
        if (y >= height)
            break;

        struct xmp_channel_info *ci = &fi.channel_info[ch];

        /* Channel panel */
        cairo_set_source_rgb(cr, 0.105, 0.120, 0.145);
        cairo_rectangle(cr, 4, y + 3, width - 8, row_height - 6);
        cairo_fill(cr);

        /* Channel number */
        char label[64];
        snprintf(label, sizeof(label), "%02d", ch + 1);
        cairo_select_font_face(cr, "Monospace",
                               CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 12);
        cairo_set_source_rgb(cr, 0.88, 0.91, 0.95);
        cairo_move_to(cr, 12, y + 22);
        cairo_show_text(cr, label);

        /* Waveform background */
        const double top = y + 9;
        const double bottom = y + 49;
        const double mid = (top + bottom) / 2.0;

        cairo_set_source_rgb(cr, 0.022, 0.050, 0.065);
        cairo_rectangle(cr, plot_left, top, plot_width, bottom - top);
        cairo_fill(cr);

        cairo_set_source_rgb(cr, 0.18, 0.23, 0.22);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, plot_left, mid);
        cairo_line_to(cr, plot_right, mid);
        cairo_stroke(cr);

        cairo_set_source_rgb(cr, 0.20, 0.96, 0.48);
        cairo_set_line_width(cr, 1.15);
        for (int x = 0; x < points; ++x) {
            double px = plot_left + (double)x * (plot_width - 1) / (points - 1);
            double py = mid - waveform[ch][x] * 17.0;
            if (x == 0) cairo_move_to(cr, px, py);
            else cairo_line_to(cr, px, py);
        }
        cairo_stroke(cr);

        /* Volume meter and channel metadata */
        int volume = ci->volume;
        if (volume < 0) volume = 0;
        if (volume > 64) volume = 64;

        char info[96];
        snprintf(info, sizeof(info), "VOL %02d   PAN %03d",
                 volume, ci->pan);

        cairo_set_font_size(cr, 10);
        cairo_set_source_rgb(cr, 0.68, 0.72, 0.78);
        cairo_move_to(cr, plot_left, y + 64);
        cairo_show_text(cr, info);

        cairo_set_source_rgb(cr, 0.12, 0.16, 0.18);
        cairo_rectangle(cr, plot_right - 100, y + 55, 100, 8);
        cairo_fill(cr);

        cairo_set_source_rgb(cr, 0.20, 0.55, 0.95);
        cairo_rectangle(cr, plot_right - 100, y + 55,
                        100.0 * volume / 64.0, 8);
        cairo_fill(cr);
    }

    return FALSE;
}

static void play_playlist_file(const char *filename);

static void on_file_drop(GtkWidget *widget,
                         GdkDragContext *context,
                         gint x, gint y,
                         GtkSelectionData *selection_data,
                         guint info, guint time,
                         gpointer data)
{
    (void)x;
    (void)y;
    (void)info;
    (void)data;

    if (gtk_selection_data_get_target(selection_data) !=
        gdk_atom_intern_static_string("text/uri-list")) return;
    g_signal_stop_emission_by_name(widget, "drag-data-received");
    gboolean success = FALSE;
    gchar **uris = gtk_selection_data_get_uris(selection_data);
    for (guint i = 0; uris && uris[i]; ++i) {
        const gchar *scheme = g_uri_peek_scheme(uris[i]);
        if (scheme && (!g_ascii_strcasecmp(scheme, "https") ||
                       !g_ascii_strcasecmp(scheme, "http"))) {
            if (start_url_download(g_strdup(uris[i]), TRUE))
                success = TRUE;
            continue;
        }
        gchar *path = g_filename_from_uri(uris[i], NULL, NULL);
        if (!path) continue;
        append_playlist_path(path);
        set_status("Files added to playlist");
        g_free(path);
        success = TRUE;
    }
    g_strfreev(uris);
    gtk_drag_finish(context, success, FALSE, time);
}

static void enable_playlist_drops(GtkWidget *target)
{
    GtkTargetEntry drop_targets[] = {
        { "text/uri-list", 0, 0 }
    };
    gtk_drag_dest_set(target, GTK_DEST_DEFAULT_ALL,
                      drop_targets, G_N_ELEMENTS(drop_targets),
                      GDK_ACTION_COPY);
    g_signal_connect(target, "drag-data-received",
                     G_CALLBACK(on_file_drop), NULL);
}

/* Web views consume drops internally. Let the window receive those drops.
 * For text widgets, prefer URI lists while retaining ordinary text targets. */
static void route_child_drops(GtkWidget *child, gpointer data)
{
    (void)data;
    if (WEBKIT_IS_WEB_VIEW(child)) {
        gtk_drag_dest_unset(child);
        return;
    }
    GtkTargetList *existing = gtk_drag_dest_get_target_list(child);
    if (existing) {
        GtkTargetEntry uri = { "text/uri-list", 0, 0 };
        GtkTargetList *targets = gtk_target_list_new(&uri, 1);
        gint count = 0;
        GtkTargetEntry *entries = gtk_target_table_new_from_list(existing, &count);
        gtk_target_list_add_table(targets, entries, count);
        gtk_target_table_free(entries, count);
        gtk_drag_dest_set_target_list(child, targets);
        gtk_target_list_unref(targets);
        g_signal_connect(child, "drag-data-received", G_CALLBACK(on_file_drop), NULL);
    }
    if (GTK_IS_CONTAINER(child))
        gtk_container_foreach(GTK_CONTAINER(child), route_child_drops, NULL);
}

static void play_playlist_file(const char *filename)
{
    if (!filename || !*filename)
        return;

    if (soundtrack_filename(filename)) {
        zx_cancel_pending();
        zx_remove_active();
        if (open_file_audio(filename)) on_play(NULL, NULL);
        return;
    }

    if (is_midi_path(filename)) {
        if (open_midi(filename))
            on_play(NULL, NULL);
        return;
    }

    if (adlib_is_fm_s3m(filename)) {
        zx_cancel_pending();
        stop_ffmpeg_decoder();
        zx_remove_active();
        if (open_file_audio(filename)) {
            on_play(NULL, NULL);
            return;
        }
    }

    zx_autoplay_request = 1;
    open_module(filename);
    zx_autoplay_request = 0;

    if (helper_music_path(filename))
        return;

    if (module_loaded) {
        on_play(NULL, NULL);
        return;
    }

    if (open_sid(filename)) {
        on_play(NULL, NULL);
        return;
    }

    if (open_uade(filename) || open_file_audio(filename))
        on_play(NULL, NULL);
}


static void on_playlist_load_m3u(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Load M3U Playlist", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Open", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    restore_last_folder(dialog);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) != GTK_RESPONSE_ACCEPT) {
        gtk_widget_destroy(dialog);
        return;
    }
    remember_last_folder(dialog);
    char *filename = gtk_file_chooser_get_filename(
        GTK_FILE_CHOOSER(dialog));
    gtk_widget_destroy(dialog);

    gchar *contents = NULL;
    gsize length = 0;
    GError *error = NULL;

    if (!g_file_get_contents(filename, &contents, &length, &error)) {
        GtkWidget *message = gtk_message_dialog_new(
            GTK_WINDOW(window), GTK_DIALOG_MODAL,
            GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
            "Could not load playlist: %s", error->message);
        theme_dialog(message);
        gtk_dialog_run(GTK_DIALOG(message));
        gtk_widget_destroy(message);
        g_error_free(error);
        g_free(filename);
        return;
    }

    char *directory = g_path_get_dirname(filename);
    gchar **lines = g_strsplit(contents, "\n", -1);

    gtk_list_store_clear(playlist_store);

    for (guint i = 0; lines[i] != NULL; i++) {
        char *line = g_strstrip(lines[i]);

        if (!*line || line[0] == '#')
            continue;

        char *path = NULL;

        if (g_str_has_prefix(line, "file://"))
            path = g_filename_from_uri(line, NULL, NULL);

        if (!path) {
            path = g_path_is_absolute(line)
                ? g_strdup(line)
                : g_build_filename(directory, line, NULL);
        }

        append_playlist_path(path);
        g_free(path);
    }

    g_strfreev(lines);
    g_free(directory);
    g_free(contents);
    g_free(filename);
}

static void on_playlist_save_m3u(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Save M3U Playlist", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_SAVE,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Save", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);

    gtk_file_chooser_set_do_overwrite_confirmation(
        GTK_FILE_CHOOSER(dialog), TRUE);
    gtk_file_chooser_set_current_name(
        GTK_FILE_CHOOSER(dialog), "playlist.m3u");
    restore_last_folder(dialog);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) != GTK_RESPONSE_ACCEPT) {
        gtk_widget_destroy(dialog);
        return;
    }
    remember_last_folder(dialog);
    char *filename = gtk_file_chooser_get_filename(
        GTK_FILE_CHOOSER(dialog));
    gtk_widget_destroy(dialog);

    GString *contents = g_string_new("#EXTM3U\n");
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(
        GTK_TREE_MODEL(playlist_store), &iter);

    while (valid) {
        char *path = NULL;
        gtk_tree_model_get(GTK_TREE_MODEL(playlist_store), &iter,
                           1, &path, -1);
        if (path) {
            g_string_append(contents, path);
            g_string_append_c(contents, '\n');
            g_free(path);
        }
        valid = gtk_tree_model_iter_next(
            GTK_TREE_MODEL(playlist_store), &iter);
    }

    GError *error = NULL;
    if (!g_file_set_contents(filename, contents->str,
                             contents->len, &error)) {
        GtkWidget *message = gtk_message_dialog_new(
            GTK_WINDOW(window), GTK_DIALOG_MODAL,
            GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
            "Could not save playlist: %s", error->message);
        theme_dialog(message);
        gtk_dialog_run(GTK_DIALOG(message));
        gtk_widget_destroy(message);
        g_error_free(error);
    }

    g_string_free(contents, TRUE);
    g_free(filename);
}

static void on_playlist_add(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Add modules to playlist", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Add", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    restore_last_folder(dialog);

    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "Music and soundtracks");

    const char *patterns[] = {
        "*.mod", "*.MOD", "*.xm", "*.XM", "*.it", "*.IT",
        "*.mid", "*.MID", "*.midi", "*.MIDI", "*.kar", "*.KAR",
        "*.s3m", "*.S3M", "*.mptm", "*.MPTM", "*.mtm", "*.MTM",
        "*.669", "*.amf", "*.med", "*.okt", "*.ult", "*.sid", "*.SID",
        "*.rsid", "*.RSID", "*.psid", "*.PSID",
        "*.mp3", "*.MP3", "*.wav", "*.WAV", "*.m4a", "*.M4A",
        "*.aac", "*.AAC", "*.ogg", "*.OGG", "*.oga", "*.OGA", "*.opus", "*.OPUS",
        "*.flac", "*.FLAC", "*.weba", "*.WEBA", "*.mka", "*.MKA",
        "*.aiff", "*.aif", "*.wma",
        "*.pt3", "*.PT3", "*.pt2", "*.PT2", "*.ay", "*.AY",
        "*.vtx", "*.VTX", "*.ym", "*.YM", "*.stc", "*.STC",
        "*.spc", "*.SPC", "*.s98", "*.S98", "*.sap", "*.SAP", "*.emul", "*.EMUL",
        "*.sqt", "*.SQT", "*.psg", "*.PSG", "*.asc", "*.ASC"
    };

    for (size_t i = 0; i < sizeof(patterns) / sizeof(patterns[0]); i++)
        gtk_file_filter_add_pattern(filter, patterns[i]);
    add_soundtrack_patterns(filter);

#ifdef ENABLE_RMF
    gtk_file_filter_add_pattern(filter, "*.rmf");
    gtk_file_filter_add_pattern(filter, "*.RMF");
#endif
    adlib_add_file_patterns(filter);
    uade_add_file_patterns(filter);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);

    GtkFileFilter *all_filter = gtk_file_filter_new();
    gtk_file_filter_set_name(all_filter, "All files");
    gtk_file_filter_add_pattern(all_filter, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), all_filter);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        remember_last_folder(dialog);
        GSList *files =
            gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dialog));

        for (GSList *item = files; item; item = item->next) {
            append_playlist_path(item->data);
        }

        g_slist_free_full(files, g_free);
    }

    gtk_widget_destroy(dialog);
}

/* Match the formats offered by the playlist's Add Files dialog. */
static gboolean playlist_is_audio_filename(const gchar *filename)
{
    static const gchar *extensions[] = {
        ".mod", ".musx", ".xm", ".it", ".mid", ".midi", ".kar",
        ".s3m", ".mptm", ".mtm", ".669", ".amf", ".med",
        ".okt", ".ult", ".sid", ".rsid", ".psid", ".mp3", ".wav", ".m4a",
        ".aac", ".ogg", ".oga", ".opus", ".flac", ".weba",
        ".mka", ".aiff", ".aif", ".wma", ".pt3",
        ".pt2", ".ay", ".vtx", ".ym", ".stc", ".sqt",
        ".psg", ".asc"
    };

    if (soundtrack_filename(filename)) return TRUE;
    if (helper_music_path(filename) || adlib_is_path(filename) || uade_is_music_name(filename))
        return TRUE;
    const gchar *dot = strrchr(filename, '.');
    if (!dot)
        return FALSE;

    for (guint i = 0; i < G_N_ELEMENTS(extensions); ++i) {
        if (g_ascii_strcasecmp(dot, extensions[i]) == 0)
            return TRUE;
    }
    return FALSE;
}

static void playlist_collect_folder(const gchar *folder, GPtrArray *files,
                                    guint *unreadable)
{
    GError *error = NULL;
    GDir *dir = g_dir_open(folder, 0, &error);
    if (!dir) {
        ++*unreadable;
        g_clear_error(&error);
        return;
    }

    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        gchar *path = g_build_filename(folder, name, NULL);

        /* Do not follow symlinks: a linked parent could cause a scan loop. */
        if (g_file_test(path, G_FILE_TEST_IS_SYMLINK)) {
            g_free(path);
            continue;
        }
        if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
            playlist_collect_folder(path, files, unreadable);
            g_free(path);
        } else if (g_file_test(path, G_FILE_TEST_IS_REGULAR) &&
                   playlist_is_audio_filename(name)) {
            g_ptr_array_add(files, path);
        } else {
            g_free(path);
        }
    }

    g_dir_close(dir);
}

static gint playlist_compare_paths(gconstpointer a, gconstpointer b)
{
    return g_strcmp0(*(const gchar *const *)a,
                     *(const gchar *const *)b);
}

static void on_playlist_add_folder(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        "Add Folder to Playlist", GTK_WINDOW(window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Add Folder", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    restore_last_folder(dialog);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *folder = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (folder) {
            remember_last_folder(dialog);
            GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
            guint unreadable = 0;
            playlist_collect_folder(folder, files, &unreadable);
            g_ptr_array_sort(files, playlist_compare_paths);

            for (guint i = 0; i < files->len; ++i) {
                const gchar *filename = g_ptr_array_index(files, i);
                gchar *basename = g_path_get_basename(filename);
                GtkTreeIter iter;
                gtk_list_store_append(playlist_store, &iter);
                gtk_list_store_set(playlist_store, &iter,
                                   0, basename, 1, filename, -1);
                g_free(basename);
            }

            gchar *message = g_strdup_printf(
                "Added %u audio files from folder%s",
                files->len, unreadable ? " (some subfolders unreadable)" : "");
            set_status(message);
            g_free(message);
            g_ptr_array_free(files, TRUE);
            g_free(folder);
        }
    }

    gtk_widget_destroy(dialog);
}

static gboolean playlist_row_matches(GtkTreeModel *model, GtkTreeIter *iter,
                                     gpointer data)
{
    (void)data;
    if (!playlist_query || !*playlist_query)
        return TRUE;

    gchar *name = NULL;
    gtk_tree_model_get(model, iter, 0, &name, -1);
    gchar *display_name = g_utf8_make_valid(name ? name : "", -1);
    gchar *folded = g_utf8_casefold(display_name, -1);
    gboolean matches = strstr(folded, playlist_query) != NULL;
    g_free(folded);
    g_free(display_name);
    g_free(name);
    return matches;
}

static void on_playlist_search_changed(GtkSearchEntry *entry, gpointer data)
{
    (void)data;
    g_free(playlist_query);
    playlist_query = g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(entry)), -1);
    gtk_tree_model_filter_refilter(playlist_filter);
}

#ifdef ENABLE_WAV_EXPORT
typedef struct {
    GPtrArray *files;
    char *folder, *soundfont;
    const BatchFormat *format;
    unsigned int seconds;
    guint exported, failed;
    GString *errors;
    gint index, progress, cancel, done;
    GThread *thread;
    GtkWidget *dialog, *bar;
    guint timer;
} BatchJob;

static BatchJob *active_batch;

static gpointer batch_worker(gpointer data)
{
    BatchJob *job = data;
    for (guint i = 0; i < job->files->len && !g_atomic_int_get(&job->cancel); ++i) {
        g_atomic_int_set(&job->progress, 0);
        g_atomic_int_set(&job->index, i);
        const char *path = g_ptr_array_index(job->files, i);
        ExportWavRequest request = {
            .source = path, .format = EXPORT_WAV_AUTO,
            .sid_seconds = job->seconds, .uade_seconds = job->seconds,
            .soundfont = job->soundfont
        };
        if (is_midi_path(path)) request.format = EXPORT_WAV_MIDI;
        else if (helper_music_path(path)) request.format = EXPORT_WAV_ZXTUNE;
        g_autoptr(GError) error = NULL;
        if (batch_export_track(request, job->format, job->folder, &job->progress,
                               &job->cancel, &error)) {
            ++job->exported;
        } else if (!g_atomic_int_get(&job->cancel)) {
            if (++job->failed <= 5) {
                g_autofree char *name = g_filename_display_basename(path);
                g_autofree char *detail = g_utf8_make_valid(error->message, -1);
                g_string_append_printf(job->errors, "\n%s: %s", name, detail);
            }
        }
    }
    g_atomic_int_set(&job->done, 1);
    return NULL;
}

static void cancel_batch(BatchJob *job)
{
    g_atomic_int_set(&job->cancel, 1);
}

static void batch_response(GtkDialog *dialog, gint response, gpointer data)
{
    (void)response;
    cancel_batch(data);
    gtk_dialog_set_response_sensitive(dialog, GTK_RESPONSE_CANCEL, FALSE);
}

static gboolean batch_delete(GtkWidget *widget, GdkEvent *event, gpointer data)
{
    (void)event;
    batch_response(GTK_DIALOG(widget), GTK_RESPONSE_CANCEL, data);
    return TRUE;
}

static void free_batch(BatchJob *job)
{
    g_thread_join(job->thread);
    gtk_widget_destroy(job->dialog);
    g_ptr_array_unref(job->files);
    g_string_free(job->errors, TRUE);
    g_free(job->folder);
    g_free(job->soundfont);
    g_free(job);
    active_batch = NULL;
}

static gboolean update_batch(gpointer data)
{
    BatchJob *job = data;
    if (g_atomic_int_get(&job->done)) {
        g_autofree char *summary = g_strdup_printf("%s — %u exported, %u failed, %u remaining",
            g_atomic_int_get(&job->cancel) ? "Export stopped" : "Export finished",
            job->exported, job->failed, job->files->len - job->exported - job->failed);
        GtkWidget *message = gtk_message_dialog_new(GTK_WINDOW(window),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            job->failed ? GTK_MESSAGE_WARNING : GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", summary);
        if (job->errors->len)
            gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(message), "%s", job->errors->str);
        set_status(summary);
        show_export_result(message, job->exported ? job->folder : NULL);
        free_batch(job);
        return G_SOURCE_REMOVE;
    }
    guint index = g_atomic_int_get(&job->index);
    g_autofree char *name = g_filename_display_basename(g_ptr_array_index(job->files, index));
    g_autofree char *text = g_strdup_printf("%u of %u — %s", index + 1, job->files->len, name);
    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(job->bar), text);
    double track_fraction = MAX(0, g_atomic_int_get(&job->progress)) / 100.0;
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(job->bar), (index + track_fraction) / job->files->len);
    return G_SOURCE_CONTINUE;
}

static void on_batch_export(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;
    if (active_batch) return;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(playlist_view));
    GtkTreeModel *model;
    GList *rows = gtk_tree_selection_get_selected_rows(selection, &model);
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    for (GList *row = rows; row; row = row->next) {
        GtkTreeIter iter;
        if (gtk_tree_model_get_iter(model, &iter, row->data)) {
            char *path = NULL;
            gtk_tree_model_get(model, &iter, 1, &path, -1);
            if (path) g_ptr_array_add(files, path);
        }
    }
    g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
    if (!files->len) {
        set_status("Select playlist tracks to export (Ctrl+A selects all visible tracks)");
        return;
    }
    GtkWidget *chooser = gtk_file_chooser_dialog_new("Export selected tracks to folder",
        GTK_WINDOW(window), GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Export", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(chooser);
    restore_output_folder(chooser);
    GtkWidget *options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *combo = gtk_combo_box_text_new();
    g_autofree char *settings = player_config_path("batch-export-format");
    g_autofree char *saved = NULL;
    g_file_get_contents(settings, &saved, NULL, NULL);
    for (guint i = 0; i < batch_format_count; ++i)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), batch_formats[i].extension,
                                  batch_formats[i].label);
    if (!saved || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), saved))
        gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    gtk_box_pack_start(GTK_BOX(options), gtk_label_new("Format"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(options), combo, FALSE, FALSE, 0);
    GtkWidget *seconds = gtk_spin_button_new_with_range(1, 3600, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(seconds), 180);
    gtk_box_pack_start(GTK_BOX(options), gtk_label_new("SID / UADE limit (seconds)"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(options), seconds, FALSE, FALSE, 0);
    gtk_widget_show_all(options);
    gtk_file_chooser_set_extra_widget(GTK_FILE_CHOOSER(chooser), options);
    if (gtk_dialog_run(GTK_DIALOG(chooser)) != GTK_RESPONSE_ACCEPT) {
        gtk_widget_destroy(chooser);
        return;
    }
    BatchJob *job = g_new0(BatchJob, 1);
    job->folder = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
    remember_output_folder(job->folder);
    job->format = &batch_formats[gtk_combo_box_get_active(GTK_COMBO_BOX(combo))];
    job->seconds = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(seconds));
    job->soundfont = g_strdup(selected_soundfont);
    job->files = g_steal_pointer(&files);
    g_autofree char *dir = g_path_get_dirname(settings);
    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(settings, job->format->extension, -1, NULL);
    gtk_widget_destroy(chooser);
    job->errors = g_string_new(NULL);
    job->dialog = gtk_dialog_new_with_buttons("Exporting selected tracks", GTK_WINDOW(window),
        GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL, NULL);
    theme_dialog(job->dialog);
    job->bar = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(job->bar), TRUE);
    gtk_progress_bar_set_ellipsize(GTK_PROGRESS_BAR(job->bar), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_size_request(job->bar, 320, -1);
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(job->dialog))),
                       job->bar, TRUE, TRUE, 12);
    g_signal_connect(job->dialog, "response", G_CALLBACK(batch_response), job);
    g_signal_connect(job->dialog, "delete-event", G_CALLBACK(batch_delete), job);
    active_batch = job;
    job->thread = g_thread_new("batch-export", batch_worker, job);
    job->timer = g_timeout_add(100, update_batch, job);
    gtk_widget_show_all(job->dialog);
}
#endif

static void move_playlist_selection(GtkButton *button, gpointer data)
{
    (void)button;
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(playlist_view));
    GList *rows = gtk_tree_selection_get_selected_rows(selection, NULL);
    if (!rows) return;

    GtkTreeModel *visible = GTK_TREE_MODEL(playlist_filter);
    int count = gtk_tree_model_iter_n_children(visible, NULL);
    int total = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(playlist_store), NULL);
    g_autofree int *order = g_new(int, total);
    g_autofree int *slots = g_new(int, count);
    g_autofree gboolean *selected = g_new0(gboolean, count);
    for (int i = 0; i < total; i++) order[i] = i;
    for (GList *item = rows; item; item = item->next)
        selected[gtk_tree_path_get_indices(item->data)[0]] = TRUE;
    g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);

    /* Leave hidden rows in their original slots while a search is active. */
    for (int i = 0; i < count; i++) {
        GtkTreePath *path = gtk_tree_path_new_from_indices(i, -1);
        GtkTreePath *child = gtk_tree_model_filter_convert_path_to_child_path(playlist_filter, path);
        slots[i] = gtk_tree_path_get_indices(child)[0];
        gtk_tree_path_free(child);
        gtk_tree_path_free(path);
    }

    int direction = GPOINTER_TO_INT(data);
    int start = direction < 0 ? 1 : count - 2;
    gboolean moved = FALSE;
    for (int i = start; i >= 0 && i < count; i -= direction) {
        int neighbor = i + direction;
        if (!selected[i] || selected[neighbor]) continue;
        int old = order[slots[i]];
        order[slots[i]] = order[slots[neighbor]];
        order[slots[neighbor]] = old;
        selected[i] = FALSE;
        selected[neighbor] = TRUE;
        moved = TRUE;
    }
    if (moved) gtk_list_store_reorder(playlist_store, order);
}

static void on_playlist_remove(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkTreeSelection *selection =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(playlist_view));
    GtkTreeModel *model;
    GList *rows = gtk_tree_selection_get_selected_rows(selection, &model);
    rows = g_list_reverse(rows);
    for (GList *row = rows; row; row = row->next) {
        GtkTreeIter iter, child;
        if (gtk_tree_model_get_iter(model, &iter, row->data)) {
            gtk_tree_model_filter_convert_iter_to_child_iter(playlist_filter, &child, &iter);
            gtk_list_store_remove(playlist_store, &child);
        }
    }
    g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
}

static void on_playlist_clear(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;
    gtk_list_store_clear(playlist_store);
}

static void on_playlist_activate(GtkTreeView *view, GtkTreePath *path,
                                 GtkTreeViewColumn *column, gpointer data)
{
    (void)column;
    (void)data;

    GtkTreeModel *model = gtk_tree_view_get_model(view);
    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter(model, &iter, path))
        return;

    char *filename = NULL;
    gtk_tree_model_get(model, &iter, 1, &filename, -1);

    if (filename) {
        play_playlist_file(filename);
        g_free(filename);
    }
}

static gboolean playlist_advance(void)
{
    if (!playlist_store || !current_file[0])
        return FALSE;

    if (repeat_mode == REPEAT_ONE) {
        /* Restart the selected subsong when the engine supports it. */
        if (playback_mode == PLAYBACK_MODULE ||
            playback_mode == PLAYBACK_SID ||
            playback_mode == PLAYBACK_MIDI)
            on_play(NULL, NULL);
        else {
            char filename[sizeof(current_file)];
            g_strlcpy(filename, current_file, sizeof(filename));
            play_playlist_file(filename);
        }
        return playing || zx_pending != NULL;
    }

    GtkTreeModel *model = GTK_TREE_MODEL(playlist_store);
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first(model, &iter);

    while (valid) {
        char *filename = NULL;
        gtk_tree_model_get(model, &iter, 1, &filename, -1);

        gboolean matches = filename &&
                           g_strcmp0(filename, current_file) == 0;
        g_free(filename);

        if (matches) {
            if (!gtk_tree_model_iter_next(model, &iter)) {
                if (repeat_mode != REPEAT_ALL ||
                    !gtk_tree_model_get_iter_first(model, &iter))
                    return FALSE;
            }

            char *next_file = NULL;
            gtk_tree_model_get(model, &iter, 1, &next_file, -1);

            if (next_file) {
                play_playlist_file(next_file);
                g_free(next_file);
                return (playback_mode != PLAYBACK_NONE && playing) ||
                       zx_pending != NULL;
            }
            return FALSE;
        }

        valid = gtk_tree_model_iter_next(model, &iter);
    }

    return FALSE;
}

/* Start a file from the playlist and keep its selection in sync even when
 * the main window is hidden. */
static gboolean playlist_play_index(gint index)
{
    if (!playlist_store || !playlist_view)
        return FALSE;

    GtkTreeModel *model = GTK_TREE_MODEL(playlist_store);
    GtkTreeIter iter;
    if (index < 0 || !gtk_tree_model_iter_nth_child(model, &iter, NULL, index))
        return FALSE;

    gchar *filename = NULL;
    gtk_tree_model_get(model, &iter, 1, &filename, -1);
    if (!filename || !*filename) {
        g_free(filename);
        return FALSE;
    }

    GtkTreeSelection *selection = gtk_tree_view_get_selection(
        GTK_TREE_VIEW(playlist_view));
    GtkTreeIter visible;
    if (gtk_tree_model_filter_convert_child_iter_to_iter(playlist_filter, &visible, &iter)) {
        GtkTreePath *target_path = gtk_tree_model_get_path(GTK_TREE_MODEL(playlist_filter), &visible);
        gtk_tree_selection_unselect_all(selection);
        gtk_tree_selection_select_iter(selection, &visible);
        gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(playlist_view),
                                     target_path, NULL, TRUE, 0.5, 0.0);
        gtk_tree_path_free(target_path);
    } else {
        gtk_tree_selection_unselect_all(selection);
    }

    play_playlist_file(filename);
    g_free(filename);
    return TRUE;
}



static void playlist_track_cell_data(GtkTreeViewColumn *column,
                                     GtkCellRenderer *cell,
                                     GtkTreeModel *model,
                                     GtkTreeIter *iter,
                                     gpointer data)
{
    (void)column;

    gchar *name = NULL;
    gchar *filename = NULL;

    gtk_tree_model_get(model, iter,
                       0, &name, 1, &filename, -1);

    gboolean active =
        current_file[0] &&
        playback_mode != PLAYBACK_NONE &&
        playback_mode != PLAYBACK_RADIO &&
        g_strcmp0(current_file, filename) == 0;

    if (GPOINTER_TO_INT(data)) {
        const gchar *marker = "";

        if (active) {
            if (playing && !audio_ended)
                marker = "▶";
            else if (stopped || audio_ended)
                marker = "■";
            else
                marker = "Ⅱ";
        }

        g_object_set(cell,
            "text", marker,
            "weight", PANGO_WEIGHT_BOLD,
            NULL);
    } else {
        g_object_set(cell,
            "text", name ? name : "",
            "weight", active ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL,
            NULL);
    }

    g_free(name);
    g_free(filename);
}

static gint playlist_find_file(const char *filename)
{
    GtkTreeModel *model = GTK_TREE_MODEL(playlist_store);
    GtkTreeIter iter;
    gint index = 0;
    for (gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid;
         valid = gtk_tree_model_iter_next(model, &iter), ++index) {
        gchar *entry = NULL;
        gtk_tree_model_get(model, &iter, 1, &entry, -1);
        gboolean matches = g_strcmp0(entry, filename) == 0;
        g_free(entry);
        if (matches)
            return index;
    }
    return -1;
}

static void open_playlist_file(const char *filename)
{
    gint index = playlist_find_file(filename);
    if (index < 0) {
        GtkTreeIter iter;
        gchar *base = g_path_get_basename(filename);
        index = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(playlist_store), NULL);
        gtk_list_store_insert_with_values(playlist_store, &iter, index,
                                          0, base, 1, filename, -1);
        g_free(base);
    }
    playlist_play_index(index);
}

/* Both the main and tray Previous/Next controls navigate playlist files,
 * not positions or subtunes within an individual file. */
static gboolean playlist_skip_track(gint direction)
{
    if (!playlist_store || !playlist_view)
        return FALSE;

    GtkTreeModel *model = GTK_TREE_MODEL(playlist_store);
    gint count = gtk_tree_model_iter_n_children(model, NULL);
    if (count == 0)
        return FALSE;

    gint current_index = playlist_find_file(current_file);
    GtkTreeIter iter;

    GtkTreeSelection *selection = gtk_tree_view_get_selection(
        GTK_TREE_VIEW(playlist_view));
    GtkTreeModel *visible_model;
    GList *rows = gtk_tree_selection_get_selected_rows(selection, &visible_model);
    if (current_index < 0 && rows && gtk_tree_model_get_iter(visible_model, &iter, rows->data)) {
        GtkTreeIter child;
        gtk_tree_model_filter_convert_iter_to_child_iter(playlist_filter, &child, &iter);
        GtkTreePath *selected_path = gtk_tree_model_get_path(model, &child);
        if (selected_path) {
            gint *indices = gtk_tree_path_get_indices(selected_path);
            if (indices && gtk_tree_path_get_depth(selected_path) == 1)
                current_index = indices[0];
            gtk_tree_path_free(selected_path);
        }
    }

    g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
    gint target_index = current_index < 0
        ? (direction > 0 ? 0 : count - 1)
        : (current_index + (direction > 0 ? 1 : count - 1)) % count;
    return playlist_play_index(target_index);
}



static gboolean draw_pattern(GtkWidget *widget, cairo_t *cr,
                             gpointer data)
{
    (void)data;

    GtkAllocation allocation;
    gtk_widget_get_allocation(widget, &allocation);
    gboolean browser = widget == pattern_grid;
    int scale = browser ? PATTERN_TAB_SCALE : 1;
    cairo_scale(cr, scale, scale);
    int width = allocation.width / scale;

    cairo_set_source_rgb(cr, 0.028, 0.060, 0.075);
    cairo_paint(cr);

    cairo_select_font_face(cr, "Monospace",
                           CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 11);

    if (!module_loaded) {
        cairo_set_source_rgb(cr, 0.70, 0.73, 0.78);
        cairo_move_to(cr, 12, 24);
        cairo_show_text(cr, rmf_is_path(zx_active_source) ? "Beatnik RMF has no tracker pattern." : zx_active_source ?
                        "ZXTune tracks do not expose XMP pattern data." :
                        "Load a module to view its pattern.");
        return FALSE;
    }

    struct xmp_module_info mi;
    struct xmp_frame_info fi;
    SDL_LockAudioDevice(audio_device);
    xmp_get_module_info(ctx, &mi);
    xmp_get_frame_info(ctx, &fi);
    int display_pattern = browser ? browser_pattern : fi.pattern;
    int display_row = browser ? (pattern_active ? preview_row : 0) : fi.row;
    SDL_UnlockAudioDevice(audio_device);

    /* Pattern events are immutable during playback. Module replacement and
     * GTK drawing both run on the main thread. */
    struct xmp_module *mod = mi.mod;
    if (!mod || !mod->xxp || !mod->xxt || display_pattern < 0 ||
        display_pattern >= mod->pat || !mod->xxp[display_pattern])
        return FALSE;
    struct xmp_pattern *pat = mod->xxp[display_pattern];
    int channels = MIN(mod->chn, XMP_MAX_CHANNELS);
    const int left = 42, top = 36, row_height = 18, channel_width = 110;
    int total_rows = pat->rows;
    int first_row = CLAMP(display_row - 6, 0, MAX(0, total_rows - 13));
    int visible_rows = 13;
    if (browser) {
        double x1, y1, x2, y2;
        cairo_clip_extents(cr, &x1, &y1, &x2, &y2);
        first_row = MAX(0, (int)(y1 - top) / row_height - 1);
        visible_rows = MAX(0, MIN(total_rows, (int)y2 / row_height + 2) - first_row);
    }

    char heading[96];
    snprintf(heading, sizeof(heading),
             "PATTERN %02d     ROW %03d / %03d",
             display_pattern, display_row,
             total_rows > 0 ? total_rows - 1 : 0);
    cairo_set_source_rgb(cr, 0.88, 0.91, 0.96);
    cairo_select_font_face(cr, "Monospace",
                           CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_BOLD);
    cairo_move_to(cr, 10, 20);
    cairo_show_text(cr, heading);

    cairo_set_font_size(cr, 10);
    for (int ch = 0; ch < channels; ++ch) {
        int x = left + ch * channel_width;
        if (x >= width)
            break;

        cairo_set_source_rgb(cr, 0.14, 0.17, 0.21);
        cairo_rectangle(cr, x, 23, channel_width - 2, 18);
        cairo_fill(cr);

        char label[32];
        snprintf(label, sizeof(label), "CH%02d NOTE INS VOL FX", ch + 1);
        cairo_set_source_rgb(cr, 0.66, 0.78, 0.91);
        cairo_move_to(cr, x + 3, 35);
        cairo_show_text(cr, label);
    }

    static const char *notes[] = {
        "C-", "C#", "D-", "D#", "E-", "F-",
        "F#", "G-", "G#", "A-", "A#", "B-"
    };

    for (int visible = 0; visible < visible_rows; ++visible) {
        int row = first_row + visible;
        if (row >= total_rows)
            break;

        int y = top + (browser ? row + 1 : visible) * row_height;

        if (row == display_row) {
            cairo_set_source_rgb(cr, 0.13, 0.27, 0.36);
            cairo_rectangle(cr, 2, y - 13, width - 4, row_height);
            cairo_fill(cr);
        } else if ((row & 1) == 0) {
            cairo_set_source_rgb(cr, 0.037, 0.080, 0.095);
            cairo_rectangle(cr, 2, y - 13, width - 4, row_height);
            cairo_fill(cr);
        }

        char row_label[16];
        snprintf(row_label, sizeof(row_label), "%02X", row);
        cairo_set_source_rgb(cr, row == display_row ? 1.0 : 0.60,
                             row == display_row ? 0.88 : 0.65,
                             row == display_row ? 0.48 : 0.72);
        cairo_move_to(cr, 8, y);
        cairo_show_text(cr, row_label);

        for (int ch = 0; ch < channels; ++ch) {
            int x = left + ch * channel_width;
            if (x + channel_width > width)
                break;

            int track = pat->index[ch];
            if (track < 0 || track >= mod->trk || !mod->xxt[track] ||
                row >= mod->xxt[track]->rows)
                continue;
            const struct xmp_event *ev = &mod->xxt[track]->event[row];

            char note[8] = "...";
            if (ev->note == XMP_KEY_OFF)
                snprintf(note, sizeof(note), "OFF");
            else if (ev->note == XMP_KEY_CUT)
                snprintf(note, sizeof(note), "CUT");
            else if (ev->note == XMP_KEY_FADE)
                snprintf(note, sizeof(note), "FADE");
            else if (ev->note > 0 && ev->note < XMP_KEY_OFF) {
                int n = ev->note - 1;
                snprintf(note, sizeof(note), "%s%d",
                         notes[n % 12], n / 12);
            }

            char ins[8], vol[8], fx[12];
            if (ev->ins)
                snprintf(ins, sizeof(ins), "%02X", ev->ins);
            else
                snprintf(ins, sizeof(ins), "..");

            if (ev->vol)
                snprintf(vol, sizeof(vol), "%02X", ev->vol);
            else
                snprintf(vol, sizeof(vol), "..");

            if (ev->fxt || ev->fxp)
                snprintf(fx, sizeof(fx), "%02X%02X",
                         ev->fxt, ev->fxp);
            else
                snprintf(fx, sizeof(fx), "....");

            cairo_set_source_rgb(cr, 0.85, 0.88, 0.92);
            cairo_move_to(cr, x + 3, y);
            cairo_show_text(cr, note);

            cairo_set_source_rgb(cr, 0.75, 0.83, 0.68);
            cairo_move_to(cr, x + 38, y);
            cairo_show_text(cr, ins);

            cairo_set_source_rgb(cr, 0.75, 0.75, 0.83);
            cairo_move_to(cr, x + 60, y);
            cairo_show_text(cr, vol);

            cairo_set_source_rgb(cr, 0.80, 0.69, 0.83);
            cairo_move_to(cr, x + 78, y);
            cairo_show_text(cr, fx);
        }
    }

    return FALSE;
}

static void pattern_selection_changed(GtkComboBox *combo, gpointer data)
{
    (void)data;
    close_pattern_preview();
    browser_pattern = browser_order = -1;
    const char *id = gtk_combo_box_get_active_id(combo);
    if (id && module_loaded) {
        struct xmp_module_info mi;
        xmp_get_module_info(ctx, &mi);
        browser_order = atoi(id);
        browser_pattern = mi.mod->xxo[browser_order];
        int rows = mi.mod->xxp[browser_pattern]->rows;
        gtk_widget_set_size_request(pattern_grid, PATTERN_TAB_SCALE * (42 + 110 * mi.mod->chn),
                                   PATTERN_TAB_SCALE * (54 + 18 * rows));
    }
    int index = gtk_combo_box_get_active(combo);
    int count = gtk_tree_model_iter_n_children(gtk_combo_box_get_model(combo), NULL);
    gtk_widget_set_sensitive(pattern_prev, index > 0);
    gtk_widget_set_sensitive(pattern_next, index >= 0 && index + 1 < count);
    gtk_widget_set_sensitive(pattern_play, browser_order >= 0);
    gtk_button_set_label(GTK_BUTTON(pattern_play), "▶ Play Pattern");
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(
        GTK_SCROLLED_WINDOW(pattern_scroll_view));
    gtk_adjustment_set_value(v, 0);
    gtk_widget_queue_draw(pattern_grid);
}

static void sync_pattern_choices(void)
{
    pattern_choices_dirty = FALSE;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(pattern_choice));
    if (!module_loaded) {
        gtk_widget_set_sensitive(pattern_play, FALSE);
        gtk_widget_queue_draw(pattern_grid);
        return;
    }
    struct xmp_module_info mi;
    struct xmp_frame_info fi;
    SDL_LockAudioDevice(audio_device);
    xmp_get_module_info(ctx, &mi);
    xmp_get_frame_info(ctx, &fi);
    SDL_UnlockAudioDevice(audio_device);
    gboolean listed[256] = {FALSE};
    int selected = 0, count = 0;
    for (int pos = 0; pos < mi.mod->len; ++pos) {
        int pat = mi.mod->xxo[pos];
        if (pat >= mi.mod->pat || !mi.mod->xxp[pat] || listed[pat])
            continue;
        char id[16], label[32];
        listed[pat] = TRUE;
        g_snprintf(id, sizeof(id), "%d", pos);
        g_snprintf(label, sizeof(label), "Pattern %02d", pat);
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(pattern_choice), id, label);
        if (pat == fi.pattern) selected = count;
        ++count;
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(pattern_choice), count ? selected : -1);
}

static void step_browser_pattern(GtkButton *button, gpointer data)
{
    (void)data;
    GtkComboBox *combo = GTK_COMBO_BOX(pattern_choice);
    int step = GTK_WIDGET(button) == pattern_prev ? -1 : 1;
    gtk_combo_box_set_active(combo, gtk_combo_box_get_active(combo) + step);
}

static void on_pattern_map(GtkWidget *widget, gpointer data)
{
    (void)widget;
    (void)data;
    if (!pattern_ctx) sync_pattern_choices();
}

static void play_browser_pattern(GtkButton *button, gpointer data)
{
    (void)data;
    if (pattern_ctx) {
        close_pattern_preview();
        gtk_button_set_label(button, "▶ Play Pattern");
        return;
    }
    if (!module_loaded || browser_order < 0 || pattern_choices_dirty)
        return;
    xmp_context next = xmp_create_context();
    if (!next || xmp_load_module(next, current_file) < 0 ||
        xmp_start_player(next, AUDIO_RATE, 0) < 0) {
        if (next) xmp_free_context(next);
        set_status("Could not open this module for pattern preview.");
        return;
    }
    struct xmp_module_info mi;
    xmp_get_module_info(next, &mi);
    if (browser_order >= mi.mod->len || mi.mod->xxo[browser_order] != browser_pattern) {
        xmp_free_context(next);
        set_status("Module changed on disk. Reopen it to preview patterns.");
        return;
    }
    xmp_set_position(next, browser_order);
    SDL_LockAudioDevice(audio_device);
    preview_sample = NULL;
    pattern_ctx = next;
    preview_order = browser_order;
    preview_row = frame_remaining = 0;
    pattern_active = TRUE;
    SDL_UnlockAudioDevice(audio_device);
    gtk_button_set_label(button, "■ Stop Preview");
    SDL_PauseAudioDevice(audio_device, 0);
}

static void on_pattern_loop(GtkToggleButton *button, gpointer data)
{
    (void)data;
    SDL_LockAudioDevice(audio_device);
    pattern_loop = gtk_toggle_button_get_active(button);
    SDL_UnlockAudioDevice(audio_device);
}

static void update_pattern_browser(void)
{
    if (pattern_ctx) {
        SDL_LockAudioDevice(audio_device);
        gboolean active = pattern_active;
        int row = preview_row;
        SDL_UnlockAudioDevice(audio_device);
        if (!active) close_pattern_preview();
        if (active && gtk_widget_get_mapped(pattern_grid)) {
            GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(
                GTK_SCROLLED_WINDOW(pattern_scroll_view));
            gtk_adjustment_clamp_page(v, PATTERN_TAB_SCALE * (36 + 18 * row),
                                      PATTERN_TAB_SCALE * (56 + 18 * row));
        }
    }
    if (!gtk_widget_get_mapped(pattern_browser)) return;
    if (pattern_choices_dirty) sync_pattern_choices();
    const char *label = pattern_ctx ? "■ Stop Preview" : "▶ Play Pattern";
    if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(pattern_play)), label)) {
        gtk_button_set_label(GTK_BUTTON(pattern_play), label);
        gtk_widget_queue_draw(pattern_grid);
    } else if (pattern_ctx) {
        gtk_widget_queue_draw(pattern_grid);
    }
}

static gboolean update_display(gpointer data)
{
    (void)data;

    if (modulez_visualizer_is_fullscreen()) {
        const char *title = playback_mode == PLAYBACK_NONE ? NULL : gtk_label_get_text(GTK_LABEL(title_label));
        const char *artist = NULL;
        if (playback_mode == PLAYBACK_FFMPEG) {
            if (file_tag_title && *file_tag_title) title = file_tag_title;
            artist = file_tag_artist;
        } else if (playback_mode == PLAYBACK_SID && sid_audio) {
            artist = sid_audio_author(sid_audio);
        }
        modulez_visualizer_show_track(playback_mode == PLAYBACK_RADIO ? radio_url : current_file,
                                      title, artist);
    }

    update_pattern_browser();
    if (preview_button_active) {
        SDL_LockAudioDevice(audio_device);
        gboolean active = preview_sample != NULL;
        SDL_UnlockAudioDevice(audio_device);
        if (!active)
            refresh_sample_preview_button();
    }

    if (playback_mode == PLAYBACK_NONE)
        return G_SOURCE_CONTINUE;

    int ended;
    int is_playing;
    int current;
    int total;

    if (playback_mode == PLAYBACK_RADIO) {
        SDL_LockAudioDevice(audio_device);
        ended = audio_ended;
        is_playing = playing;
        SDL_UnlockAudioDevice(audio_device);
        char title[1024], error[512];
        g_mutex_lock(&radio_mutex);
        g_strlcpy(title, radio_title, sizeof(title));
        g_strlcpy(error, radio_error, sizeof(error));
        g_mutex_unlock(&radio_mutex);
#ifdef ENABLE_WAV_EXPORT
        if (recording_temp) {
            g_mutex_lock(&recording_mutex);
            guint64 seconds = recorded_frames / AUDIO_RATE;
            gboolean failed = recording_error != NULL;
            g_mutex_unlock(&recording_mutex);
            if (failed) finish_radio_recording();
            else {
                g_autofree char *elapsed = g_strdup_printf("Recording %02" G_GUINT64_FORMAT
                    ":%02" G_GUINT64_FORMAT, seconds / 60, seconds % 60);
                gtk_label_set_text(GTK_LABEL(record_label), elapsed);
            }
        }
#endif
        if (!stopped) {
            gchar *valid = g_utf8_make_valid(title[0] ? title : radio_name, -1);
            gtk_label_set_text(GTK_LABEL(title_label), valid);
            gtk_label_set_text(GTK_LABEL(radio_title_label), valid);
            g_free(valid);
            int retry_delay = SDL_AtomicGet(&radio_retry_delay);
            char retry_status[128];
            if (retry_delay > 0)
                g_snprintf(retry_status, sizeof(retry_status),
                           "Connection lost — retrying after %d seconds", retry_delay);
            else
                g_strlcpy(retry_status, "Reconnecting…", sizeof(retry_status));
            const char *status = ended ? (error[0] ? error : "Disconnected") :
                retry_delay ? retry_status :
                SDL_AtomicGet(&radio_ready) ? "Live radio playing" : "Connecting…";
            gchar *station_status = g_strdup_printf("%s — %s", radio_name, status);
            gtk_label_set_text(GTK_LABEL(radio_status_label), station_status);
            g_free(station_status);
            radio_mark_active(ended ? "Disconnected" :
                retry_delay ? "Reconnecting" :
                SDL_AtomicGet(&radio_ready) ? "Playing" : "Connecting");
            set_status(status);
        }
        update_play_button();
    } else if (file_audio_mode() ||
        playback_mode == PLAYBACK_ZX ||
        playback_mode == PLAYBACK_UADE) {
        SDL_LockAudioDevice(audio_device);
        int64_t position_frames = ffmpeg_position_frames;
        int64_t duration_ms = ffmpeg_duration_ms;
        ended = audio_ended;
        is_playing = playing;
        SDL_UnlockAudioDevice(audio_device);

        current = (int)(position_frames * 1000 / AUDIO_RATE);
        total = duration_ms > 0 ? (int)duration_ms : 1;
        if (current < 0) current = 0;
        if (playback_mode != PLAYBACK_UADE && current > total) current = total;

        if (playback_mode == PLAYBACK_UADE || is_playing || ended) {
            updating_seek = 1;
            if (playback_mode == PLAYBACK_UADE && duration_ms <= 0) {
                double upper = gtk_adjustment_get_upper(
                    gtk_range_get_adjustment(GTK_RANGE(seek_scale)));
                double needed = MIN((double)INT_MAX, (double)current + 60000.0);
                if (needed > upper)
                    gtk_range_set_range(GTK_RANGE(seek_scale), 0, needed);
            }
            gtk_range_set_value(GTK_RANGE(seek_scale), current);
            updating_seek = 0;
        }

        char time_text[80];
        snprintf(time_text, sizeof(time_text), "%02d:%02d / %02d:%02d",
                 current / 60000, (current / 1000) % 60,
                 total / 60000, (total / 1000) % 60);
        if (playback_mode == PLAYBACK_UADE && duration_ms <= 0)
            snprintf(time_text, sizeof(time_text), "%02d:%02d / --:--",
                     current / 60000, (current / 1000) % 60);
        gtk_label_set_text(GTK_LABEL(time_label), time_text);

        if (is_playing && playback_mode == PLAYBACK_UADE)
            set_status("Playing Amiga tune (UADE)");
        else if (is_playing)
            set_status(zx_active_source ? "Playing chiptune" :
                       "Playing audio file");
        else if (ended)
            set_status(playback_mode == PLAYBACK_UADE &&
                       SDL_AtomicGet(&ffmpeg_decode_error) ?
                       "UADE decoding failed" : "Playback finished");
    } else if (playback_mode == PLAYBACK_MIDI) {
        SDL_LockAudioDevice(audio_device);
        int64_t position = midi_audio ? midi_audio_position_ms(midi_audio) : 0;
        int64_t duration = midi_audio ? midi_audio_duration_ms(midi_audio) : 0;
        ended = audio_ended;
        is_playing = playing;
        SDL_UnlockAudioDevice(audio_device);

        total = duration > 0 ? (int)MIN(duration, INT_MAX) : 1;
        current = (int)MIN(position, total);
        if (is_playing || ended) {
            updating_seek = 1;
            gtk_range_set_value(GTK_RANGE(seek_scale), current);
            updating_seek = 0;
        }
        char time_text[80];
        g_snprintf(time_text, sizeof(time_text), "%02d:%02d / %02d:%02d",
                   current / 60000, (current / 1000) % 60,
                   total / 60000, (total / 1000) % 60);
        gtk_label_set_text(GTK_LABEL(time_label), time_text);
        if (is_playing)
            set_status("Playing MIDI file");
        else if (ended)
            set_status("MIDI playback finished");
    } else if (playback_mode == PLAYBACK_SID) {
        SDL_LockAudioDevice(audio_device);
        unsigned int song = sid_audio ? sid_audio_current_song(sid_audio) : 0;
        unsigned int count = sid_audio ? sid_audio_song_count(sid_audio) : 0;
        ended = audio_ended;
        is_playing = playing;
        SDL_UnlockAudioDevice(audio_device);

        char sid_status[128];
        snprintf(sid_status, sizeof(sid_status), "SID subtune %u / %u",
                 song, count);
        gtk_label_set_text(GTK_LABEL(time_label), "SID tune");
        if (is_playing)
            gtk_label_set_text(GTK_LABEL(status_label), sid_status);
        else if (ended)
            set_status("SID playback finished");
        current = 0;
        total = 1;
    } else {
        struct xmp_frame_info fi;
        SDL_LockAudioDevice(audio_device);
        xmp_get_frame_info(ctx, &fi);
        ended = audio_ended;
        is_playing = playing;
        SDL_UnlockAudioDevice(audio_device);

        total = fi.total_time > 0 ? fi.total_time : 1;
        current = fi.time;
        if (current < 0) current = 0;
        if (current > total) current = total;

        if (is_playing || ended) {
            updating_seek = 1;
            gtk_range_set_range(GTK_RANGE(seek_scale), 0, total);
            gtk_range_set_value(GTK_RANGE(seek_scale), current);
            updating_seek = 0;
        }

        char time_text[80];
        snprintf(time_text, sizeof(time_text), "%02d:%02d / %02d:%02d",
                 current / 60000, (current / 1000) % 60,
                 total / 60000, (total / 1000) % 60);
        gtk_label_set_text(GTK_LABEL(time_label), time_text);

        char status[160];
        snprintf(status, sizeof(status),
                 "Order %d    Pattern %d    Row %d    Speed %d    BPM %d",
                 fi.pos, fi.pattern, fi.row, fi.speed, fi.bpm);
        if (is_playing)
            gtk_label_set_text(GTK_LABEL(status_label), status);
        else if (ended)
            set_status("Playback finished");
    }

    if (ended && playback_mode != PLAYBACK_RADIO && !playlist_advance())
        update_play_button();

    if ((visualizer_area && gtk_widget_get_mapped(visualizer_area)) ||
        (eq_graph_area && gtk_widget_get_mapped(eq_graph_area)))
        update_visualizer_spectrum();

    if (scope_area && gtk_widget_get_mapped(scope_area))
        gtk_widget_queue_draw(scope_area);
    if (pattern_area && gtk_widget_get_mapped(pattern_area))
        gtk_widget_queue_draw(pattern_area);
    if (visualizer_area && gtk_widget_get_mapped(visualizer_area))
        gtk_widget_queue_draw(visualizer_area);
    if (eq_graph_area && gtk_widget_get_mapped(eq_graph_area))
        gtk_widget_queue_draw(eq_graph_area);

    return G_SOURCE_CONTINUE;
}

static GtkWidget *make_button(const char *label, GCallback callback)
{
    GtkWidget *button = gtk_button_new_with_label(label);
    g_signal_connect(button, "clicked", callback, NULL);
    return button;
}

/* Graphic equalizer. This state belongs to the user, not the AppImage, so it
 * stays in XDG_CONFIG_HOME when an AppImage is rebuilt or replaced. */
typedef struct {
    const char *name;
    double gains[XMP_EQ_BANDS];
    double preamp;
} EqPreset;

static const EqPreset eq_presets[] = {
    {"Flat",         { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  0},
    {"Rock",         { 4, 3, 2, 0,-1,-1, 1, 3, 4, 3}, -4},
    {"Pop",          {-1, 1, 3, 4, 2,-1,-1, 1, 2, 2}, -4},
    {"Classical",    { 3, 2, 1, 0, 0, 0, 1, 2, 3, 4}, -4},
    {"Jazz",         { 3, 2, 1, 2,-1,-1, 0, 1, 2, 3}, -3},
    {"Bass Boost",   { 6, 5, 4, 2, 0, 0, 0, 0, 0, 0}, -6},
    {"Vocal Clarity",{-3,-2,-1, 0, 2, 3, 4, 3, 1, 0}, -4},
    {"Custom",       { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},  0}
};
#define EQ_CUSTOM_PRESET ((int)G_N_ELEMENTS(eq_presets) - 1)

static gchar *eq_settings_path(void)
{
    return player_config_path("equalizer.ini");
}

static void eq_save_settings(void)
{
    GKeyFile *keyfile = g_key_file_new();
    g_key_file_set_boolean(keyfile, "Equalizer", "enabled", equalizer.enabled);
    g_key_file_set_integer(keyfile, "Equalizer", "preset", eq_preset_index);
    g_key_file_set_double(keyfile, "Equalizer", "preamp", equalizer.target_preamp_db);
    for (int i = 0; i < XMP_EQ_BANDS; ++i) {
        gchar *key = g_strdup_printf("band%d", i);
        g_key_file_set_double(keyfile, "Equalizer", key, equalizer.target_db[i]);
        g_free(key);
    }
    gchar *file = eq_settings_path();
    gchar *directory = g_path_get_dirname(file);
    if (g_mkdir_with_parents(directory, 0700) == 0) {
        gsize size = 0;
        gchar *contents = g_key_file_to_data(keyfile, &size, NULL);
        GError *error = NULL;
        if (!g_file_set_contents(file, contents, size, &error)) {
            g_warning("Could not save equalizer settings: %s", error->message);
            g_clear_error(&error);
        }
        g_free(contents);
    } else {
        g_warning("Could not create equalizer settings directory: %s", directory);
    }
    g_free(file);
    g_free(directory);
    g_key_file_free(keyfile);
}

static gboolean eq_deferred_save(gpointer user_data)
{
    (void)user_data;
    eq_save_timer = 0;
    eq_save_settings();
    return G_SOURCE_REMOVE;
}

static void eq_schedule_save(void)
{
    if (eq_save_timer)
        g_source_remove(eq_save_timer);
    eq_save_timer = g_timeout_add(500, eq_deferred_save, NULL);
}

static void eq_load_settings(void)
{
    gchar *file = eq_settings_path();
    GKeyFile *keyfile = g_key_file_new();
    if (g_key_file_load_from_file(keyfile, file, G_KEY_FILE_NONE, NULL)) {
        if (g_key_file_has_key(keyfile, "Equalizer", "enabled", NULL))
            xmp_eq_set_enabled(&equalizer,
                g_key_file_get_boolean(keyfile, "Equalizer", "enabled", NULL));
        if (g_key_file_has_key(keyfile, "Equalizer", "preset", NULL)) {
            int preset = g_key_file_get_integer(keyfile, "Equalizer", "preset", NULL);
            eq_preset_index = CLAMP(preset, 0, EQ_CUSTOM_PRESET);
        }
        if (g_key_file_has_key(keyfile, "Equalizer", "preamp", NULL))
            xmp_eq_set_preamp(&equalizer,
                g_key_file_get_double(keyfile, "Equalizer", "preamp", NULL));
        for (int i = 0; i < XMP_EQ_BANDS; ++i) {
            gchar *key = g_strdup_printf("band%d", i);
            if (g_key_file_has_key(keyfile, "Equalizer", key, NULL))
                xmp_eq_set_band(&equalizer, i,
                    g_key_file_get_double(keyfile, "Equalizer", key, NULL));
            g_free(key);
        }
    }
    g_key_file_free(keyfile);
    g_free(file);
}

static void eq_refresh_graph(void)
{
    if (eq_graph_area)
        gtk_widget_queue_draw(eq_graph_area);
}

static void eq_apply_preset(int preset)
{
    if (preset < 0 || preset >= EQ_CUSTOM_PRESET)
        return;

    eq_preset_index = preset;
    eq_updating_ui = TRUE;
    SDL_LockAudioDevice(audio_device);
    for (int i = 0; i < XMP_EQ_BANDS; ++i)
        xmp_eq_set_band(&equalizer, i, eq_presets[preset].gains[i]);
    xmp_eq_set_preamp(&equalizer, eq_presets[preset].preamp);
    SDL_UnlockAudioDevice(audio_device);
    for (int i = 0; i < XMP_EQ_BANDS; ++i)
        if (eq_band_scales[i])
            gtk_range_set_value(GTK_RANGE(eq_band_scales[i]),
                                eq_presets[preset].gains[i]);
    if (eq_preamp_scale)
        gtk_range_set_value(GTK_RANGE(eq_preamp_scale), eq_presets[preset].preamp);
    if (eq_preset_combo)
        gtk_combo_box_set_active(GTK_COMBO_BOX(eq_preset_combo), preset);
    eq_updating_ui = FALSE;
    eq_refresh_graph();
    eq_schedule_save();
}

static void eq_on_preset_changed(GtkComboBox *combo, gpointer user_data)
{
    (void)user_data;
    if (eq_updating_ui)
        return;
    int selected = gtk_combo_box_get_active(combo);
    if (selected == EQ_CUSTOM_PRESET) {
        eq_preset_index = EQ_CUSTOM_PRESET;
        eq_schedule_save();
    } else {
        eq_apply_preset(selected);
    }
}

static void eq_mark_custom(void)
{
    if (eq_preset_index == EQ_CUSTOM_PRESET)
        return;
    eq_preset_index = EQ_CUSTOM_PRESET;
    eq_updating_ui = TRUE;
    if (eq_preset_combo)
        gtk_combo_box_set_active(GTK_COMBO_BOX(eq_preset_combo),
                                 EQ_CUSTOM_PRESET);
    eq_updating_ui = FALSE;
}

static void eq_on_band_changed(GtkRange *range, gpointer user_data)
{
    if (eq_updating_ui)
        return;
    int band = GPOINTER_TO_INT(user_data);
    SDL_LockAudioDevice(audio_device);
    xmp_eq_set_band(&equalizer, band, gtk_range_get_value(range));
    SDL_UnlockAudioDevice(audio_device);
    eq_mark_custom();
    eq_refresh_graph();
    eq_schedule_save();
}

static void eq_on_preamp_changed(GtkRange *range, gpointer user_data)
{
    (void)user_data;
    if (eq_updating_ui)
        return;
    SDL_LockAudioDevice(audio_device);
    xmp_eq_set_preamp(&equalizer, gtk_range_get_value(range));
    SDL_UnlockAudioDevice(audio_device);
    eq_mark_custom();
    eq_refresh_graph();
    eq_schedule_save();
}

static void eq_on_enabled_changed(GObject *switch_object,
                                  GParamSpec *pspec, gpointer user_data)
{
    (void)pspec;
    (void)user_data;
    SDL_LockAudioDevice(audio_device);
    xmp_eq_set_enabled(&equalizer,
        gtk_switch_get_active(GTK_SWITCH(switch_object)));
    SDL_UnlockAudioDevice(audio_device);
    eq_refresh_graph();
    eq_schedule_save();
}

static void eq_on_reset(GtkButton *button, gpointer user_data)
{
    (void)button;
    (void)user_data;
    eq_apply_preset(0);
}

static gboolean eq_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data)
{
    (void)user_data;
    const double width = gtk_widget_get_allocated_width(widget);
    const double height = gtk_widget_get_allocated_height(widget);
    const double left = 46, right = width - 24;
    const double top = 25, bottom = height - 33;
    const double plot_w = MAX(1.0, right - left);
    const double plot_h = MAX(1.0, bottom - top);

    cairo_pattern_t *background = cairo_pattern_create_linear(0, 0, 0, height);
    cairo_pattern_add_color_stop_rgb(background, 0,
        mini_viz_background.red, mini_viz_background.green, mini_viz_background.blue);
    cairo_pattern_add_color_stop_rgb(background, 1,
        mini_viz_background.red * .7, mini_viz_background.green * .7,
        mini_viz_background.blue * .7);
    cairo_set_source(cr, background);
    cairo_paint(cr);
    cairo_pattern_destroy(background);

    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                           CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 10.5);
    for (int db = -12; db <= 12; db += 6) {
        double y = top + (12.0 - db) / 24.0 * plot_h;
        cairo_set_source_rgba(cr, eq_theme_accent.red, eq_theme_accent.green,
                              eq_theme_accent.blue, db == 0 ? .35 : .14);
        cairo_set_line_width(cr, db == 0 ? 1.1 : .7);
        cairo_move_to(cr, left, y);
        cairo_line_to(cr, right, y);
        cairo_stroke(cr);
        char label[16];
        g_snprintf(label, sizeof(label), "%+d", db);
        cairo_set_source_rgba(cr, .65, .80, .81, .85);
        cairo_move_to(cr, 8, y + 4);
        cairo_show_text(cr, label);
    }
    const double marks[] = {31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
    const char *mark_text[] = {"31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"};
    const double loglow = log(20), logspan = log(20000.0 / 20.0);
    for (int i = 0; i < XMP_EQ_BANDS; ++i) {
        double x = left + (log(marks[i]) - loglow) / logspan * plot_w;
        cairo_set_source_rgba(cr, eq_theme_accent.red, eq_theme_accent.green,
                              eq_theme_accent.blue, .12);
        cairo_move_to(cr, x, top);
        cairo_line_to(cr, x, bottom);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, .58, .79, .80, .9);
        cairo_move_to(cr, x - (double)strlen(mark_text[i]) * 3.1, height - 12);
        cairo_show_text(cr, mark_text[i]);
    }

    /* The main player's smoothed spectrum appears softly behind the EQ curve. */
    for (int i = 0; i < VIZ_BANDS; ++i) {
        double level = CLAMP(viz_levels[i], 0.0, 1.0);
        double x0 = left + (i + .22) * plot_w / VIZ_BANDS;
        double bar_h = level * plot_h * .7;
        cairo_pattern_t *bar = cairo_pattern_create_linear(0, bottom - bar_h, 0, bottom);
        cairo_pattern_add_color_stop_rgba(bar, 0,
            eq_theme_accent.red, eq_theme_accent.green, eq_theme_accent.blue, .12);
        cairo_pattern_add_color_stop_rgba(bar, 1,
            eq_theme_accent.red, eq_theme_accent.green, eq_theme_accent.blue, .02);
        cairo_set_source(cr, bar);
        cairo_rectangle(cr, x0, bottom - bar_h, plot_w / VIZ_BANDS * .58, bar_h);
        cairo_fill(cr);
        cairo_pattern_destroy(bar);
    }

    /* Draw a smooth logarithmic-frequency response without another DSP lib. */
    XmpEqualizer snapshot = equalizer;
    const int points = 220;
    double curve_x[221], curve_y[221];
    for (int i = 0; i <= points; ++i) {
        double fraction = (double)i / points;
        double freq = 20.0 * exp(logspan * fraction);
        double db = CLAMP(xmp_eq_response_db(&snapshot, freq), -12.0, 12.0);
        curve_x[i] = left + fraction * plot_w;
        curve_y[i] = top + (12.0 - db) / 24.0 * plot_h;
    }
    cairo_move_to(cr, curve_x[0], bottom);
    for (int i = 0; i <= points; ++i)
        cairo_line_to(cr, curve_x[i], curve_y[i]);
    cairo_line_to(cr, curve_x[points], bottom);
    cairo_close_path(cr);
    cairo_pattern_t *fill = cairo_pattern_create_linear(0, top, 0, bottom);
    cairo_pattern_add_color_stop_rgba(fill, 0,
        eq_theme_accent.red, eq_theme_accent.green, eq_theme_accent.blue, .21);
    cairo_pattern_add_color_stop_rgba(fill, 1,
        eq_theme_accent.red, eq_theme_accent.green, eq_theme_accent.blue, .015);
    cairo_set_source(cr, fill);
    cairo_fill(cr);
    cairo_pattern_destroy(fill);
    for (int glow = 5; glow >= 1; --glow) {
        cairo_set_source_rgba(cr, eq_theme_accent.red, eq_theme_accent.green,
                              eq_theme_accent.blue, glow == 1 ? .93 : .045);
        cairo_set_line_width(cr, glow == 1 ? 2.0 : glow * 2.7);
        cairo_move_to(cr, curve_x[0], curve_y[0]);
        for (int i = 1; i <= points; ++i)
            cairo_line_to(cr, curve_x[i], curve_y[i]);
        cairo_stroke(cr);
    }
    return FALSE;
}

static GtkWidget *eq_create_page(gboolean compact_ui)
{
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, compact_ui ? 9 : 16);
    gtk_container_set_border_width(GTK_CONTAINER(page), compact_ui ? 14 : 22);
    GtkWidget *heading = gtk_label_new("10-Band Graphic Equalizer");
    gtk_widget_set_halign(heading, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(heading), "module-title");
    gtk_box_pack_start(GTK_BOX(page), heading, FALSE, FALSE, 0);
    GtkWidget *description = gtk_label_new(
        "Shape your sound in real time across every playback format. "
        "Lower Preamp when boosting frequencies to avoid clipping.");
    gtk_label_set_xalign(GTK_LABEL(description), 0);
    gtk_label_set_line_wrap(GTK_LABEL(description), TRUE);
    gtk_box_pack_start(GTK_BOX(page), description, FALSE, FALSE, 0);

    GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 15);
    gtk_box_pack_start(GTK_BOX(page), toolbar, FALSE, FALSE, 0);
    GtkWidget *preset_label = gtk_label_new("Preset");
    gtk_box_pack_start(GTK_BOX(toolbar), preset_label, FALSE, FALSE, 0);
    eq_preset_combo = gtk_combo_box_text_new();
    for (guint i = 0; i < G_N_ELEMENTS(eq_presets); ++i)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(eq_preset_combo),
                                       eq_presets[i].name);
    gtk_combo_box_set_active(GTK_COMBO_BOX(eq_preset_combo), eq_preset_index);
    g_signal_connect(eq_preset_combo, "changed", G_CALLBACK(eq_on_preset_changed), NULL);
    gtk_box_pack_start(GTK_BOX(toolbar), eq_preset_combo, TRUE, TRUE, 0);
    GtkWidget *reset = make_button("Reset Flat", G_CALLBACK(eq_on_reset));
    gtk_box_pack_start(GTK_BOX(toolbar), reset, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(toolbar), gtk_label_new("EQ On"), FALSE, FALSE, 0);
    eq_enabled_switch = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(eq_enabled_switch), equalizer.enabled);
    g_signal_connect(eq_enabled_switch, "notify::active",
                     G_CALLBACK(eq_on_enabled_changed), NULL);
    gtk_box_pack_start(GTK_BOX(toolbar), eq_enabled_switch, FALSE, FALSE, 0);

    eq_graph_area = gtk_drawing_area_new();
    gtk_widget_set_name(eq_graph_area, "eq-graph");
    gtk_widget_set_size_request(eq_graph_area, -1, compact_ui ? 145 : 280);
    gtk_widget_set_hexpand(eq_graph_area, TRUE);
    g_signal_connect(eq_graph_area, "draw", G_CALLBACK(eq_draw), NULL);
    gtk_box_pack_start(GTK_BOX(page), eq_graph_area, TRUE, TRUE, 0);

    GtkWidget *slider_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_set_homogeneous(GTK_BOX(slider_row), TRUE);
    gtk_widget_set_name(slider_row, "eq-sliders");
    gtk_box_pack_start(GTK_BOX(page), slider_row, FALSE, FALSE, 0);
    const char *frequencies[] = {"31 Hz","62 Hz","125 Hz","250 Hz","500 Hz",
                                 "1 kHz","2 kHz","4 kHz","8 kHz","16 kHz"};
    for (int i = 0; i < XMP_EQ_BANDS; ++i) {
        GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_pack_start(GTK_BOX(slider_row), column, TRUE, TRUE, 0);
        GtkWidget *label = gtk_label_new(frequencies[i]);
        gtk_box_pack_start(GTK_BOX(column), label, FALSE, FALSE, 0);
        eq_band_scales[i] = gtk_scale_new_with_range(
            GTK_ORIENTATION_VERTICAL, -12, 12, 0.5);
        gtk_scale_set_draw_value(GTK_SCALE(eq_band_scales[i]), TRUE);
        gtk_scale_set_digits(GTK_SCALE(eq_band_scales[i]), 1);
        gtk_widget_set_size_request(eq_band_scales[i], -1, compact_ui ? 130 : 200);
        gtk_range_set_value(GTK_RANGE(eq_band_scales[i]), equalizer.target_db[i]);
        g_signal_connect(eq_band_scales[i], "value-changed",
                         G_CALLBACK(eq_on_band_changed), GINT_TO_POINTER(i));
        gtk_box_pack_start(GTK_BOX(column), eq_band_scales[i], FALSE, FALSE, 0);
    }

    GtkWidget *preamp_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start(GTK_BOX(page), preamp_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(preamp_row),
        gtk_label_new("Preamp"), FALSE, FALSE, 0);
    eq_preamp_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                                -12, 12, 0.5);
    gtk_scale_set_digits(GTK_SCALE(eq_preamp_scale), 1);
    gtk_scale_set_value_pos(GTK_SCALE(eq_preamp_scale), GTK_POS_RIGHT);
    gtk_range_set_value(GTK_RANGE(eq_preamp_scale), equalizer.target_preamp_db);
    g_signal_connect(eq_preamp_scale, "value-changed",
                     G_CALLBACK(eq_on_preamp_changed), NULL);
    gtk_box_pack_start(GTK_BOX(preamp_row), eq_preamp_scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(preamp_row),
        gtk_label_new("dB"), FALSE, FALSE, 0);
    return page;
}

static gint theme_hue = 0;  /* 0 = neutral charcoal; 1..360 = hue */
static gint accent_hue = 0; /* 0 = neutral graphite; 1..360 = hue */
static gint theme_brightness = 50; /* 50 = existing brightness */
static GtkCssProvider *custom_theme_provider;

static gchar *theme_color(gint hue, gdouble saturation, gdouble value,
                          const char *neutral)
{
    gdouble red, green, blue;
    /* 0..100 maps to 55..145% of the original value. Even the brightest
     * setting keeps backgrounds dark; 50 reproduces the previous palette. */
    const gdouble factor = .55 + theme_brightness * .009;
    if (!hue) {
        GdkRGBA neutral_rgb;
        if (!gdk_rgba_parse(&neutral_rgb, neutral)) return g_strdup(neutral);
        red = neutral_rgb.red;
        green = neutral_rgb.green;
        blue = neutral_rgb.blue;
    } else {
        gtk_hsv_to_rgb((hue - 1) / 360.0, saturation, value,
                       &red, &green, &blue);
    }
    red = MIN(1.0, red * factor);
    green = MIN(1.0, green * factor);
    blue = MIN(1.0, blue * factor);
    return g_strdup_printf("#%02x%02x%02x",
        (guint)(red * 255 + 0.5), (guint)(green * 255 + 0.5),
        (guint)(blue * 255 + 0.5));
}

static void update_custom_theme(void)
{
    if (!custom_theme_provider) return;
    /* Pure HSV hues, with brightness controlled independently.
     * Neutral slider positions retain the original charcoal grays. */
    gchar *base = theme_color(theme_hue, 1.0, .12, "#242424");
    gchar *panel = theme_color(theme_hue, 1.0, .19, "#303030");
    gchar *field = theme_color(theme_hue, 1.0, .10, "#1f1f1f");
    gchar *hover = theme_color(theme_hue, 1.0, .28, "#444444");
    gchar *accent = theme_color(accent_hue, 1.0, .94, "#777777");
    gchar *selection = theme_color(accent_hue, 1.0, .36, "#555555");
    gchar *css = g_strdup_printf(
        "@define-color modulez_tribute_background %s;"
        "@define-color modulez_tribute_accent %s;"
        "@define-color modulez_shell_panel %s;"
        "window, notebook, notebook stack, window.dialog, window.dialog.background,"
        "window.dialog box, window.dialog grid, window.dialog paned,"
        "window.dialog stack, window.xmp-dialog, .xmp-dialog-surface,"
        "window.xmp-dialog .dialog-action-box, filechooser,"
        "filechooser actionbar, box#samples-page {background-color:%s;color:#e6e6e6;}"
        "notebook header, notebook tab, window.dialog headerbar,"
        "window.dialog .dialog-action-box, popover, popover.background,"
        "menu, menu.background, window.popup, combobox window.popup,"
        "filechooser placessidebar, filechooser placessidebar row,"
        "label#sample-details, label#about-description {background-color:%s;color:#e6e6e6;}"
        "entry, spinbutton, spinbutton entry, filechooser entry,"
        "treeview#playlist-view, treeview#soundfont-view, treeview#radio-view,"
        "list#sample-list, list#sample-list row,"
        "textview#module-comments, textview#module-comments text,"
        "filechooser scrolledwindow, filechooser viewport, filechooser .view,"
        "filechooser treeview, filechooser iconview {background-color:%s;color:#e6e6e6;}"
        "button, combobox button, spinbutton button, notebook tab {"
        "background-color:%s;color:#e6e6e6;border-color:#555555;}"
        "button:hover, notebook tab:hover, menuitem:hover,"
        "treeview#radio-view:hover:not(:selected),"
        "filechooser placessidebar row:hover {background-color:%s;}"
        "notebook tab:checked, treeview#playlist-view:selected,"
        "treeview#soundfont-view:selected, treeview#radio-view:selected, list#sample-list row:selected,"
        "filechooser treeview:selected, filechooser iconview:selected,"
        "menuitem:selected, menuitem:hover {background-color:%s;color:#ffffff;}"
        "notebook tab:checked {border-bottom:2px solid %s;}"
        /* Dialog frames use the same palette as the main window. */
        "#modulez-dialog-window, #modulez-dialog-window:backdrop {"
        "background-color:@modulez_tribute_background;background-image:none;"
        "border:0;box-shadow:none;border-radius:16px;}"
        "#modulez-dialog-window.csd {"
        "background-color:@modulez_tribute_background;background-image:none;"
        "border-radius:16px;}"
        "#modulez-dialog-window.csd decoration {"
        "background:transparent;border:0;"
        "border-radius:16px;box-shadow:0 6px 18px 2px rgba(0,0,0,0.55);}" 
        /* Remove desktop-theme gradients from dialog surfaces, including
         * GtkMessageDialog's internal message area and titlebar boxes. */
        "window.xmp-dialog, window.xmp-dialog.background,"
        "window.xmp-dialog .xmp-dialog-surface, window.xmp-dialog .dialog-vbox,"
        "window.xmp-dialog .dialog-action-box, window.xmp-dialog box,"
        "window.xmp-dialog grid, window.xmp-dialog .message-area {"
        "background-color:@modulez_tribute_background;background-image:none;box-shadow:none;}"
        "#modulez-dialog-titlebar,"
        "#modulez-dialog-titlebar:backdrop {"
        "background-color:@modulez_shell_panel;background-image:none;"
        "border:0;box-shadow:none;color:#e6e6e6;}"
        "#modulez-dialog-titlebar box {"
        "background:transparent;box-shadow:none;}"
        "#modulez-dialog-titlebar {"
        "background-color:@modulez_shell_panel;background-image:none;"
        "border-radius:16px 16px 0 0;border:0;box-shadow:none;"
        "min-height:28px;padding:3px 8px;color:#e6e6e6;}"
        "#modulez-dialog-titlebar button.titlebutton {"
        "background-color:@modulez_tribute_background;background-image:none;"
        "border-radius:999px;border:0;box-shadow:none;padding:3px;"
        "min-width:22px;min-height:22px;color:#e6e6e6;}"
        "#modulez-dialog-titlebar button.titlebutton:hover {"
        "background-color:alpha(@modulez_tribute_accent,0.30);}"
        "#modulez-dialog-titlebar button.titlebutton.close:hover {"
        "background-color:#a33e49;}"
        "window.modulez-modern-dialog.maximized, window.modulez-modern-dialog.tiled,"
        "window.modulez-modern-dialog.maximized decoration, window.modulez-modern-dialog.tiled decoration,"
        "window.modulez-modern-dialog.maximized .modulez-dialog-titlebar,"
        "window.modulez-modern-dialog.tiled .modulez-dialog-titlebar {border-radius:0;box-shadow:none;}"
        /* GTK still owns the main frame extents, resize handles and titlebar gestures. */
        "window#modulez-main-window.csd {"
        "background-color:@modulez_tribute_background;background-image:none;"
        "border-radius:0 0 32px 32px;}"
        "window#modulez-main-window.csd decoration {"
        "border-radius:32px;box-shadow:0 6px 18px 2px rgba(0,0,0,0.55); }"
        "#modulez-window-titlebar {"
        "background-color:@modulez_tribute_background;background-image:none;"
        "border-radius:32px 32px 0 0;border:0;box-shadow:none;"
        "min-height:28px;padding:3px 8px;color:#e6e6e6;}"
        "#modulez-window-titlebar button.titlebutton {"
        "background-color:@modulez_shell_panel;background-image:none;"
        "border-radius:999px;border:0;box-shadow:none;padding:3px;"
        "min-width:22px;min-height:22px;color:#e6e6e6;}"
        "#modulez-window-titlebar button.titlebutton:hover {"
        "background-color:alpha(@modulez_tribute_accent,0.30);}"
        "#modulez-window-titlebar button.titlebutton.close:hover {"
        "background-color:#a33e49;}"
        "window#modulez-main-window.maximized, window#modulez-main-window.fullscreen,"
        "window#modulez-main-window.tiled,"
        "window#modulez-main-window.maximized decoration,"
        "window#modulez-main-window.fullscreen decoration,"
        "window#modulez-main-window.tiled decoration,"
        "window#modulez-main-window.maximized #modulez-window-titlebar,"
        "window#modulez-main-window.fullscreen #modulez-window-titlebar,"
        "window#modulez-main-window.tiled #modulez-window-titlebar {"
        "border-radius:0;box-shadow:none;}"
        "#modulez-artwork-frame {"
        "background-color:shade(@modulez_shell_panel,0.78);"
        "border:1px solid shade(@modulez_shell_panel,1.65);"
        "border-radius:8px;}"

        "#modulez-header, #modulez-sidebar-panel, #modulez-footer {"
        "background-color:@modulez_shell_panel;background-image:none;border-radius:12px;}"
        "#modulez-sidebar-scroll, #modulez-sidebar-scroll viewport, #modulez-sidebar {"
        "background:transparent;color:#e6e6e6;}"
        "#modulez-sidebar row {background:transparent;border-radius:8px;margin:1px 3px;}"
        "#modulez-sidebar row:selected, #modulez-sidebar row:selected:hover {background-color:alpha(@modulez_tribute_accent,0.30);}"
        "#modulez-sidebar row:selected image, #modulez-sidebar row:selected label {color:@modulez_tribute_accent;}"
        "#modulez-sidebar row:hover {background-color:alpha(@modulez_tribute_accent,0.15);}"
        "#modulez-sidebar .dim-label {color:#b0b0b0;font-size:0.85em;}"
        "#modulez-header button, #modulez-sidebar-panel button {padding:4px 10px;border-radius:10px;}"
        "scale highlight, progressbar progress, switch:checked {background-color:%s;}"
        "scale slider, #eq-sliders scale slider, switch slider {"
        "background-color:%s;border-color:%s;}"
        "scale trough, progressbar trough, switch {background-color:%s;}"
        "entry, spinbutton, filechooser entry {caret-color:%s;}"
        "label {color:#e6e6e6;}"
        "scale.rainbow-hue trough {"
        "min-height:16px;border-radius:9px;border:1px solid #555555;"
        "background-image:linear-gradient(to right,#777777 0%%,"
        "#d95b5b 12%%,#e1ab54 24%%,#d6d85a 36%%,"
        "#59c977 48%%,#52c4ca 60%%,#618de0 72%%,"
        "#ad6bd2 85%%,#d95b5b 100%%); }"
        "scale.rainbow-hue highlight {background:transparent;}"
        "scale.rainbow-hue slider {background:#f0f0f0;"
        "border:2px solid #333333;min-width:20px;min-height:20px;}"
        /* Override IRC's fixed Deep Ocean surfaces, retaining text tags. */
        "#xmp-irc-root {background-color:%s;color:#e6e6e6;}"
        "#xmp-irc-root textview, #xmp-irc-root textview text,"
        "#xmp-irc-root entry {background-color:%s;color:#e6e6e6;}"
        "#xmp-irc-root button {background-color:%s;color:#e6e6e6;"
        "border-color:#555555;}"
        "#xmp-irc-root button:hover {background-color:%s;}"
        "#xmp-irc-root notebook header {background-color:%s;"
        "border-color:#555555;}"
        "#xmp-irc-root notebook tab {background-color:%s;color:#e6e6e6;"
        "border-color:#555555;}"
        "#xmp-irc-root notebook tab:checked {background-color:%s;"
        "color:#ffffff;border-bottom:2px solid %s;}"
        "#xmp-irc-root label {color:#e6e6e6;}"
        ,base,accent,panel,base,panel,field,panel,hover,selection,accent,accent,
        accent,accent,field,accent,
        base,field,panel,hover,panel,panel,selection,accent);
    gtk_css_provider_load_from_data(custom_theme_provider, css, -1, NULL);
    modulez_visualizer_set_toolbar_theme(panel, selection, accent);
    gdk_rgba_parse(&mini_viz_background, base);
    gdk_rgba_parse(&eq_theme_accent, accent);
    gdk_rgba_parse(&waveform_theme_background, field);
    /* Neutral keeps the familiar cyan-violet spectrum. Custom hues move both
     * ends of the gradient together, maintaining roughly 75 degrees apart. */
    gint start_hue = accent_hue ? accent_hue : 181;
    gint end_hue = (start_hue + 74 - 1) % 360 + 1;
    gchar *first = theme_color(start_hue, 1.0, .94, "#777777");
    gchar *second = theme_color(end_hue, 1.0, .94, "#777777");
    gdk_rgba_parse(&mini_viz_accent, first);
    gdk_rgba_parse(&mini_viz_accent_second, second);
    g_free(first);
    g_free(second);
    if (visualizer_area) gtk_widget_queue_draw(visualizer_area);
    if (eq_graph_area) gtk_widget_queue_draw(eq_graph_area);
    if (sample_waveform_area)
        gtk_widget_queue_draw(sample_waveform_area);
    if (hvsc_waveform_area)
        gtk_widget_queue_draw(hvsc_waveform_area);
    g_free(css);
    g_free(base); g_free(panel); g_free(field); g_free(hover);
    g_free(accent); g_free(selection);
}

static void apply_style(void)
{
    const char *css =
        "window, notebook, notebook stack { background: #071218; color: #dbeff0; }"
        "label { color: #dbeff0; }"
        /* Dialogs have GTK controls that the player tabs do not use. Cover
         * their panels, file lists, sidebars, entries and spin buttons. */
        "window.dialog, window.dialog.background {"
        " background: #071218; color: #dbeff0; }"
        "window.dialog box, window.dialog grid, window.dialog paned,"
        " window.dialog stack { background-color: #071218; }"
        "window.dialog headerbar, window.dialog .dialog-action-box {"
        " background: #0d1e25; color: #dbeff0; }"
        /* Override the theme's background images as well as its colors.
         * File chooser action buttons live outside the filechooser node. */
        "window.xmp-dialog, .xmp-dialog-surface,"
        "window.xmp-dialog .dialog-action-box {"
        " background: #071218; color: #dbeff0; }"
        "filechooser { background: #071218; color: #dbeff0; }"
        /* GTK places the file-type filter in its own GtkActionBar. */
        "filechooser actionbar { background: #071218; color: #dbeff0; }"
        "filechooser scrolledwindow, filechooser viewport, filechooser .view,"
        " filechooser treeview, filechooser iconview {"
        " background: #050d11; color: #dbeff0; }"
        "filechooser treeview:selected, filechooser iconview:selected {"
        " background: #16515a; color: #ffffff; }"
        "filechooser placessidebar, filechooser placessidebar list,"
        " filechooser placessidebar row, filechooser .sidebar {"
        " background: #0d1e25; color: #dbeff0; }"
        "filechooser placessidebar row:hover { background: #163039; }"
        "filechooser placessidebar row:selected {"
        " background: #16515a; color: #ffffff; }"
        "filechooser placessidebar row:selected label { color: #ffffff; }"
        "window.dialog entry, entry, spinbutton,"
        " spinbutton entry, filechooser entry {"
        " background: #050d11; color: #dbeff0;"
        " border-color: #34616a; caret-color: #65eee0; }"
        "spinbutton button {"
        " background: #10262e; color: #dbeff0;"
        " border-color: #34616a; }"
        "window.dialog button:hover { background: #193b44; }"
        "progressbar trough { background: #163139; }"
        "progressbar progress { background: #39d4c5; }"
        "popover, popover.background { background: #0d1e25;"
        " color: #dbeff0; border-color: #34616a; }"
        /* Combo boxes and file-type filters open GtkMenu popups which
         * otherwise inherit the user's light/dark desktop theme. */
        "menu, menu.background, window.popup {"
        " background-color: #0d1e25; background-image: none;"
        " color: #dbeff0; border-color: #34616a; }"
        "menuitem { background-color: transparent; background-image: none;"
        " color: #dbeff0; }"
        "menuitem label { color: #dbeff0; }"
        "menuitem:hover, menuitem:selected { background-color: #16515a;"
        " background-image: none; color: #ffffff; }"
        "menuitem:hover label, menuitem:selected label { color: #ffffff; }"
        "menuitem:disabled, menuitem:disabled label { color: #819fa2; }"
        /* Force legible tooltips even when the desktop GTK theme supplies a
         * light/yellow tooltip background with light foreground text. */
        "window.tooltip, window.tooltip.background, tooltip, tooltip.background {"
        " background-color: #252a30; background-image: none;"
        " color: #ffffff; border: 1px solid #67757e; border-radius: 6px; }"
        "window.tooltip label, tooltip label, .tooltip label {"
        " color: #ffffff; font-weight: bold; padding: 3px 5px; }"
        "combobox window.popup, combobox window.popup scrolledwindow,"
        " combobox window.popup .view, combobox window.popup treeview {"
        " background-color: #0d1e25; color: #dbeff0; }"
        "combobox window.popup .view:selected,"
        " combobox window.popup treeview:selected {"
        " background-color: #16515a; color: #ffffff; }"
        "notebook header { background: #08181d; border-color: #25545a; }"
        "notebook tab { background: #0d1e25; color: #b8d7d8;"
        " border: 1px solid #28525a; border-radius: 12px; padding: 8px 12px; }"
        "notebook tab:checked { background: #14343b;"
        " border-bottom: 2px solid #45d9cb; }"
        "notebook tab:hover { background: #163039; }"
        "treeview#playlist-view { background-color: #050d11; color: #dbeff0; }"
        "treeview#playlist-view:selected { background-color: #16515a; color: #ffffff; }"
        "treeview#playlist-view row:hover { background-color: #10242d; }"
        "treeview#soundfont-view { background-color: #050d11; color: #dbeff0; }"
        "treeview#soundfont-view:selected { background-color: #16515a; color: #ffffff; }"
        "treeview#soundfont-view row:hover { background-color: #10242d; }"
        "treeview#radio-view { background-color: #050d11; color: #dbeff0; }"
        "treeview#radio-view:selected { background-color: #16515a; color: #ffffff; }"
        "treeview#radio-view:hover:not(:selected) { background-color: #10242d; }"
        "box#samples-page { background-color: #071218; }"
        "scrolledwindow#sample-scroll, scrolledwindow#sample-scroll viewport {"
        " background-color: #050d11; background-image: none; }"
        "list#sample-list { background-color: #050d11;"
        " background-image: none; color: #dbeff0; }"
        "list#sample-list row { background-color: #050d11;"
        " background-image: none; color: #dbeff0; }"
        "list#sample-list row:hover { background-color: #10242d; }"
        "list#sample-list row:selected { background-color: #16515a; color: #ffffff; }"
        "list#sample-list row label { background: transparent; color: #dbeff0; }"
        "list#sample-list row:selected label { color: #ffffff; }"
        "label#sample-details { background-color: #0d1e25; color: #dbeff0; padding: 10px; }"
        "textview#module-comments, textview#module-comments text {"
        " background-color: #050d11; color: #dbeff0; }"
        "button, combobox button { background: #10262e; color: #dbeff0;"
        " border: 1px solid #34616a; border-radius: 12px;"
        " padding: 8px 14px; }"
        "button:hover { background: #193b44; }"
        "scale trough { background: #163139; min-height: 6px; }"
        "scale highlight { background: #39d4c5; }"
        "scale slider { background: #9af4e7; min-width: 14px;"
        " min-height: 14px; }"
        "switch { background: #163139; }"
        "switch:checked { background: #238f8b; }"
        "switch slider { background: #c4fff4; }"
        "#eq-graph { border: 1px solid #2a5c62;"
        " border-radius: 8px; }"
        "#eq-sliders scale slider { background: #65eee0;"
        " border: 1px solid #b1fff4; min-width: 19px; min-height: 19px; }"
        ".module-title { font-size: 19px; font-weight: bold; }"
        "#about-page label { font-size: 13pt; }"
        "#about-page label#about-title { font-size: 20px; font-weight: bold; }"
        "#about-page button { padding: 2px 6px; min-height: 0; font-size: 13pt; }"
        "label#about-description { background-color: #0d1e25;"
        " color: #dbeff0; padding: 8px;"
        " border: 1px solid #34616a; border-radius: 6px; }"
        ".muted { color: #9dbfc2; }";

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    custom_theme_provider = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(custom_theme_provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    update_custom_theme();
}

static gchar *preferences_path(void)
{
    return player_config_path("preferences.ini");
}

static void load_preferences(void)
{
    gchar *path = preferences_path();
    GKeyFile *settings = g_key_file_new();
    if (g_key_file_load_from_file(settings, path, G_KEY_FILE_NONE, NULL) &&
        g_key_file_has_key(settings, "Window", "minimize-to-tray", NULL)) {
        GError *error = NULL;
        gboolean value = g_key_file_get_boolean(
            settings, "Window", "minimize-to-tray", &error);
        if (!error)
            minimize_to_tray = value;
        g_clear_error(&error);
    }
    if (g_key_file_has_key(settings, "Playback", "repeat-mode", NULL)) {
        gint mode = g_key_file_get_integer(settings, "Playback", "repeat-mode", NULL);
        if (mode >= REPEAT_OFF && mode <= REPEAT_ONE)
            repeat_mode = (RepeatMode)mode;
    }
    if (g_key_file_has_key(settings, "Appearance", "theme-hue", NULL))
        theme_hue = CLAMP(g_key_file_get_integer(settings, "Appearance",
                                               "theme-hue", NULL), 0, 360);
    if (g_key_file_has_key(settings, "Appearance", "accent-hue", NULL))
        accent_hue = CLAMP(g_key_file_get_integer(settings, "Appearance",
                                                "accent-hue", NULL), 0, 360);
    if (g_key_file_has_key(settings, "Appearance", "brightness", NULL))
        theme_brightness = CLAMP(g_key_file_get_integer(settings, "Appearance",
                                                      "brightness", NULL), 0, 100);
    if (g_key_file_has_key(settings, "Window", "sidebar-collapsed", NULL))
        sidebar_collapsed = g_key_file_get_boolean(settings, "Window", "sidebar-collapsed", NULL);
    if (g_key_file_has_key(settings, "Window", "modern-window", NULL)) {
        GError *error = NULL;
        gboolean value = g_key_file_get_boolean(settings, "Window", "modern-window", &error);
        if (!error) modern_window = value;
        g_clear_error(&error);
    }
    g_key_file_free(settings);
    g_free(path);
}

static void save_preferences(void)
{
    gchar *path = preferences_path();
    gchar *directory = g_path_get_dirname(path);
    GKeyFile *settings = g_key_file_new();
    g_key_file_set_boolean(settings, "Window", "minimize-to-tray",
                           minimize_to_tray);
    g_key_file_set_boolean(settings, "Window", "sidebar-collapsed", sidebar_collapsed);
    g_key_file_set_boolean(settings, "Window", "modern-window", modern_window);
    g_key_file_set_integer(settings, "Playback", "repeat-mode", repeat_mode);
    g_key_file_set_integer(settings, "Appearance", "theme-hue", theme_hue);
    g_key_file_set_integer(settings, "Appearance", "accent-hue", accent_hue);
    g_key_file_set_integer(settings, "Appearance", "brightness", theme_brightness);

    if (g_mkdir_with_parents(directory, 0700) == 0) {
        gsize length = 0;
        gchar *contents = g_key_file_to_data(settings, &length, NULL);
        GError *error = NULL;
        if (!g_file_set_contents(path, contents, length, &error)) {
            g_warning("Could not save Modulez Player preferences: %s", error->message);
            g_clear_error(&error);
        }
        g_free(contents);
    } else {
        g_warning("Could not create Modulez Player preferences directory: %s", directory);
    }

    g_key_file_free(settings);
    g_free(directory);
    g_free(path);
}

static GtkWidget *theme_hue_scale, *accent_hue_scale, *brightness_scale;

static void on_theme_hue_changed(GtkRange *range, gpointer data)
{
    (void)data;
    theme_hue = (gint)gtk_range_get_value(range);
    update_custom_theme();
    save_preferences();
}

static void on_accent_hue_changed(GtkRange *range, gpointer data)
{
    (void)data;
    accent_hue = (gint)gtk_range_get_value(range);
    update_custom_theme();
    save_preferences();
}

static void on_brightness_changed(GtkRange *range, gpointer data)
{
    (void)data;
    theme_brightness = (gint)gtk_range_get_value(range);
    update_custom_theme();
    save_preferences();
}

static void on_reset_charcoal(GtkButton *button, gpointer data)
{
    (void)button; (void)data;
    gtk_range_set_value(GTK_RANGE(theme_hue_scale), 0);
    gtk_range_set_value(GTK_RANGE(accent_hue_scale), 0);
    gtk_range_set_value(GTK_RANGE(brightness_scale), 50);
}

static void on_playlist_repeat_mode(GtkCheckMenuItem *item, gpointer data)
{
    if (!gtk_check_menu_item_get_active(item))
        return;
    repeat_mode = (RepeatMode)GPOINTER_TO_INT(data);
    save_preferences();
}

static gboolean on_playlist_button_press(GtkWidget *widget,
                                         GdkEventButton *event, gpointer data)
{
    (void)widget;
    (void)data;
    if (event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_SECONDARY)
        return FALSE;

    GtkWidget *menu = gtk_menu_new();
#ifdef ENABLE_WAV_EXPORT
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(widget));
    GtkTreePath *hit = NULL;
    if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(widget), event->x, event->y,
                                     &hit, NULL, NULL, NULL)) {
        if (!gtk_tree_selection_path_is_selected(selection, hit)) {
            gtk_tree_selection_unselect_all(selection);
            gtk_tree_selection_select_path(selection, hit);
        }
        gtk_tree_path_free(hit);
    }
    GtkWidget *export_item = gtk_menu_item_new_with_label("Export selected tracks…");
    gtk_widget_set_sensitive(export_item, gtk_tree_selection_count_selected_rows(selection) > 0);
    g_signal_connect(export_item, "activate", G_CALLBACK(on_batch_export), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), export_item);
    if (playback_mode != PLAYBACK_NONE && playback_mode != PLAYBACK_RADIO) {
        GtkWidget *current = gtk_menu_item_new_with_label("Export current tune to WAV…");
        g_signal_connect(current, "activate", G_CALLBACK(on_export_wav), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), current);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
#endif
    GtkWidget *heading = gtk_menu_item_new_with_label("Playlist repeat");
    gtk_widget_set_sensitive(heading, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), heading);

    const char *names[] = { "Off", "All", "One (current song/subsong)" };
    GSList *group = NULL;
    for (int i = REPEAT_OFF; i <= REPEAT_ONE; ++i) {
        GtkWidget *item = gtk_radio_menu_item_new_with_label(group, names[i]);
        group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(item));
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), i == repeat_mode);
        g_signal_connect(item, "toggled", G_CALLBACK(on_playlist_repeat_mode),
                         GINT_TO_POINTER(i));
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    }
    g_signal_connect_swapped(menu, "selection-done",
                             G_CALLBACK(gtk_widget_destroy), menu);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
    return TRUE;
}

static void on_minimize_to_tray_changed(GtkToggleButton *button, gpointer data)
{
    (void)data;
    minimize_to_tray = gtk_toggle_button_get_active(button);
    save_preferences();
}

static gboolean on_window_delete(GtkWidget *widget, GdkEvent *event,
                                 gpointer data)
{
    (void)event;
    (void)data;
    if (minimize_to_tray && xmp_tray_icon_is_available(tray_icon)) {
        gtk_widget_hide(widget);
        return TRUE;
    }
    /* No tray host: allow GTK to destroy the window so XMP cannot become
     * an inaccessible background process. */
    return FALSE;
}

static void on_tray_show(gpointer data)
{
    (void)data;
    gtk_widget_show(window);
    gtk_window_present(GTK_WINDOW(window));
}

static void on_tray_play_pause(gpointer data)
{
    (void)data;
    if (playback_mode == PLAYBACK_NONE && !zx_pending) {
        if (!playlist_play_index(0))
            set_status("Add songs to the playlist to start playback");
        return;
    }
    on_play(NULL, NULL);
}

static void on_tray_stop(gpointer data)
{
    (void)data;
    on_stop(NULL, NULL);
}

static void on_tray_previous(gpointer data)
{
    (void)data;
    if (!playlist_skip_track(-1))
        set_status("Add tracks to the playlist to use Previous/Next");
}

static void on_tray_next(gpointer data)
{
    (void)data;
    if (!playlist_skip_track(1))
        set_status("Add tracks to the playlist to use Previous/Next");
}

static gboolean destroy_window_from_idle(gpointer data)
{
    (void)data;
    gtk_widget_destroy(window);
    return G_SOURCE_REMOVE;
}

static void on_tray_quit(gpointer data)
{
    (void)data;
    /* Finish the menu callback before tearing down the menu and window. */
    g_idle_add(destroy_window_from_idle, NULL);
}

#include "remote/player.inc"

static void on_destroy(GtkWidget *widget, gpointer data)
{
    remote_stop();
    (void)widget;
    (void)data;
    world_closing = TRUE;
    if (world_cancel) g_cancellable_cancel(world_cancel);
    g_clear_object(&world_cancel);
    g_clear_pointer(&world_params, g_free);

    xmp_tray_icon_free(tray_icon);
    tray_icon = NULL;

    if (eq_save_timer) {
        g_source_remove(eq_save_timer);
        eq_save_timer = 0;
    }
    eq_save_settings();

#ifdef ENABLE_WAV_EXPORT
    if (active_batch) {
        cancel_batch(active_batch);
        g_source_remove(active_batch->timer);
        free_batch(active_batch);
    }
    if (active_wav_export) {
        WavExportTask *task = active_wav_export;
        g_atomic_int_set(&task->cancel, 1);
        if (task->progress_timer)
            g_source_remove(task->progress_timer);
        g_thread_join(task->thread);
        gtk_widget_destroy(task->dialog);
        active_wav_export = NULL;
        free_wav_export_task(task);
    }
#endif

    stop_ffmpeg_decoder();
    zx_cancel_pending();
    zx_remove_active();

    if (audio_device) {
        SDL_PauseAudioDevice(audio_device, 1);
        SDL_LockAudioDevice(audio_device);
        if (player_started) xmp_end_player(ctx);
        if (module_loaded) xmp_release_module(ctx);
        if (sid_audio) {
            sid_audio_close(sid_audio);
            sid_audio = NULL;
        }
        if (midi_audio) {
            midi_audio_close(midi_audio);
            midi_audio = NULL;
        }
        player_started = 0;
        module_loaded = 0;
        SDL_UnlockAudioDevice(audio_device);
        SDL_CloseAudioDevice(audio_device);
    }

    if (ctx) xmp_free_context(ctx);
    g_free(selected_soundfont);
    g_free(favorite_soundfont);
    SDL_Quit();
    g_application_quit(g_application_get_default());
}

static GtkWidget *compact_tab_label(const char *name, const char *description)
{
    GtkWidget *label = gtk_label_new(name);
    gtk_widget_set_tooltip_text(label, description);
    return label;
}

/* Releases use vMAJOR.MINOR[.PATCH][-rREVISION]. Missing fields are zero. */
static gboolean parse_release(const char *tag, guint64 parts[4])
{
    GMatchInfo *match = NULL;
    GRegex *pattern = g_regex_new("^v?([0-9]{1,9})\\.([0-9]{1,9})(?:\\.([0-9]{1,9}))?(?:-r([0-9]{1,9}))?$",
                                  0, 0, NULL);
    gboolean valid = g_regex_match(pattern, tag, 0, &match);
    if (valid) {
        for (int i = 0; i < 4; ++i) {
            gchar *field = g_match_info_fetch(match, i + 1);
            parts[i] = field ? g_ascii_strtoull(field, NULL, 10) : 0;
            g_free(field);
        }
    }
    g_match_info_free(match);
    g_regex_unref(pattern);
    return valid;
}

/* AppRun handles this status only after the old single-instance process exits. */
#define RESTART_AFTER_UPDATE 75
static gboolean restart_after_update;

static gchar *appimage_installer(void)
{
    const gchar *image = g_getenv("MODULEZ_APPIMAGE_PATH");
    const gchar *appdir = g_getenv("APPDIR");
    if (!image || !appdir || !g_file_test(image, G_FILE_TEST_IS_REGULAR))
        return NULL;
    gchar *helper = g_build_filename(appdir, "usr", "libexec", "modulez", "install-update", NULL);
    if (!g_file_test(helper, G_FILE_TEST_IS_EXECUTABLE))
        g_clear_pointer(&helper, g_free);
    return helper;
}

static void update_install_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    GtkLabel *label = GTK_LABEL(data);
    if (g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, NULL))
        gtk_label_set_markup(label, "Update installed. <a href=\"restart\">Restart now</a> or keep listening.");
    else
        gtk_label_set_markup(label, "Update failed. Check the connection, free space and folder permissions. "
                             CHECK_LINK " · <a href=\"" RELEASES_URL "/latest\">View release</a>");
    g_object_unref(label);
}

static void update_check_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    GtkLabel *label = GTK_LABEL(data);
    GSubprocess *process = G_SUBPROCESS(source);
    gchar *url = NULL;
    gchar *message = NULL;
    const char prefix[] = RELEASES_URL "/tag/";
    guint64 latest[4], current[4];
    if (g_subprocess_communicate_utf8_finish(process, result, &url, NULL, NULL) &&
        g_subprocess_get_successful(process) && url && g_str_has_prefix(url, prefix) &&
        parse_release(url + strlen(prefix), latest) &&
        parse_release(MODULEZ_VERSION "-r" MODULEZ_RELEASE_REVISION, current)) {
        int i = 0;
        while (i < 4 && latest[i] == current[i]) ++i;
        if (i < 4 && latest[i] > current[i]) {
            const gchar *tag = url + strlen(prefix);
            gchar *helper = appimage_installer();
            g_object_set_data_full(G_OBJECT(label), "release-tag", g_strdup(tag), g_free);
            message = g_markup_printf_escaped(helper ? "%s is available. <a href=\"install\">Install update</a> · <a href=\"%s\">View release</a>"
                                                     : "%s is available. <a href=\"%s\">View release</a>",
                                              tag, url);
            g_free(helper);
        } else
            message = g_strdup("You’re up to date.");
    }
    gtk_label_set_markup(label, message ? message : "Couldn’t check for updates. " CHECK_LINK);
    g_free(message);
    g_free(url);
    g_object_unref(label);
}

static gboolean about_update_link(GtkLabel *label, const gchar *uri, gpointer data)
{
    (void)data;
    if (g_str_equal(uri, "restart")) {
        restart_after_update = TRUE;
        on_tray_quit(NULL);
        return TRUE;
    }
    if (g_str_equal(uri, "install")) {
        gchar *helper = appimage_installer();
        const gchar *tag = g_object_get_data(G_OBJECT(label), "release-tag");
        GSubprocess *install = helper && tag
            ? g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE, NULL, helper, tag, NULL)
            : NULL;
        g_free(helper);
        if (!install) {
            gtk_label_set_markup(label, "Couldn’t start the AppImage updater. " CHECK_LINK);
            return TRUE;
        }
        gtk_label_set_text(label, "Downloading and verifying the update…");
        g_subprocess_wait_check_async(install, NULL, update_install_finished, g_object_ref(label));
        g_object_unref(install);
        return TRUE;
    }
    if (!g_str_equal(uri, "check")) return FALSE;
    GSubprocess *process = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                            G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL,
        "curl", "--disable", "--silent", "--fail", "--head", "--max-time", "12",
        "--output", "/dev/null", "--write-out", "%{redirect_url}",
        RELEASES_URL "/latest", NULL);
    if (!process) {
        gtk_label_set_markup(label, "Couldn’t start curl. " CHECK_LINK);
        return TRUE;
    }
    gtk_label_set_text(label, "Checking…");
    g_subprocess_communicate_utf8_async(process, NULL, NULL, update_check_finished,
                                        g_object_ref(label));
    g_object_unref(process);
    return TRUE;
}

static GUri *archive_site_uri(const gchar *text)
{
    if (!text || strpbrk(text, " \t\r\n")) return NULL;
    GUri *uri = g_uri_parse(text, G_URI_FLAGS_NONE, NULL);
    if (uri) {
        const gchar *scheme = g_uri_get_scheme(uri);
        const gchar *host = g_uri_get_host(uri);
        if (scheme && host && *host && !g_uri_get_userinfo(uri) &&
            (!g_ascii_strcasecmp(scheme, "https") || !g_ascii_strcasecmp(scheme, "http")))
            return uri;
        g_uri_unref(uri);
    }
    return NULL;
}

static GKeyFile *read_archive_sites(const gchar *path, GError **error)
{
    GKeyFile *sites = g_key_file_new();
    g_autoptr(GError) failure = NULL;
    if (!g_key_file_load_from_file(sites, path, G_KEY_FILE_NONE, &failure) &&
        !g_error_matches(failure, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
        g_propagate_error(error, g_steal_pointer(&failure));
        g_key_file_unref(sites);
        return NULL;
    }
    return sites;
}

static void load_archive_sites(GtkComboBoxText *picker)
{
    g_autofree gchar *path = player_config_path("archive-sites.ini");
    g_autoptr(GKeyFile) sites = read_archive_sites(path, NULL);
    if (!sites) return;
    g_auto(GStrv) groups = g_key_file_get_groups(sites, NULL);
    for (guint i = 0; groups[i]; i++) {
        g_autofree gchar *url = g_key_file_get_string(sites, groups[i], "url", NULL);
        g_autofree gchar *name = g_key_file_get_string(sites, groups[i], "name", NULL);
        g_autoptr(GUri) uri = archive_site_uri(url);
        if (uri)
            gtk_combo_box_text_append(picker, url, name && *name ? name : g_uri_get_host(uri));
    }
}

static gboolean save_archive_site(const gchar *name, const gchar *url, GError **error)
{
    g_autofree gchar *path = player_config_path("archive-sites.ini");
    g_autoptr(GKeyFile) sites = read_archive_sites(path, error);
    if (!sites) return FALSE;
    g_autofree gchar *group = g_uuid_string_random();
    g_key_file_set_string(sites, group, "name", name);
    g_key_file_set_string(sites, group, "url", url);
    g_autofree gchar *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Could not create the settings folder: %s", g_strerror(errno));
        return FALSE;
    }
    return g_key_file_save_to_file(sites, path, error);
}

static void add_archive_site(GtkButton *button, gpointer data)
{
    (void)button;
    GtkComboBoxText *picker = GTK_COMBO_BOX_TEXT(data);
    GtkWidget *dialog = gtk_dialog_new_with_buttons("Add music site", GTK_WINDOW(window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel", GTK_RESPONSE_CANCEL,
        "_Add site", GTK_RESPONSE_ACCEPT, NULL);
    theme_dialog(dialog);
    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_box_set_spacing(GTK_BOX(box), 6);
    GtkWidget *address = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(address), "https://example.org/music/");
    gtk_entry_set_width_chars(GTK_ENTRY(address), 40);
    GtkWidget *label = gtk_label_new_with_mnemonic("Site _address");
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), address);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), address, FALSE, FALSE, 0);
    GtkWidget *name = gtk_entry_new();
    label = gtk_label_new_with_mnemonic("Display _name (optional)");
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), name);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), name, FALSE, FALSE, 0);
    GtkWidget *message = gtk_label_new(NULL);
    gtk_label_set_line_wrap(GTK_LABEL(message), TRUE);
    gtk_box_pack_start(GTK_BOX(box), message, FALSE, FALSE, 0);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_entry_set_activates_default(GTK_ENTRY(address), TRUE);
    gtk_entry_set_activates_default(GTK_ENTRY(name), TRUE);
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(address);
    while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        g_autofree gchar *url = g_strdup(gtk_entry_get_text(GTK_ENTRY(address)));
        g_strstrip(url);
        g_autoptr(GUri) uri = archive_site_uri(url);
        if (!uri) {
            gtk_label_set_text(GTK_LABEL(message), "Enter an HTTP or HTTPS site address without credentials.");
            continue;
        }
        if (gtk_combo_box_set_active_id(GTK_COMBO_BOX(picker), url)) break;
        g_autofree gchar *title = g_strdup(gtk_entry_get_text(GTK_ENTRY(name)));
        g_strstrip(title);
        const gchar *display = *title ? title : g_uri_get_host(uri);
        g_autoptr(GError) error = NULL;
        if (!save_archive_site(display, url, &error)) {
            gtk_label_set_text(GTK_LABEL(message), error->message);
            continue;
        }
        gtk_combo_box_text_append(picker, url, display);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(picker), url);
        break;
    }
    gtk_widget_destroy(dialog);
}

static const char modulez_webtv_catalog[] =
    "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>WebTV Music</title>"
    "<style>:root{color-scheme:dark;background:#202124;color:white;font: bold 20px/1.5 sans-serif}body{max-width:56rem;margin:1rem auto;padding:0 1rem}ul{padding:0;list-style:none}li{padding:.65rem 0;border-bottom:1px solid #555}a{color:white;padding:.15rem .3rem}a:focus-visible{outline:3px solid #9bd5ff}</style>"
    "<main><h1>WebTV Music Preservation</h1><ul>"
    "<li><strong>Affectionate</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/affectionate.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/affectionate.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>bach-air</strong> Johann Sebastian Bach <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/airong1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/airong1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Anticipation</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/anticipation.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/anticipation.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Aqua Sky-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/aqua1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/aqua1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>schubert-ave-maria</strong> Franz Schubert <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/ave1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/ave1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>backwaters</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/backwater.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/backwater.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Badinerie-w-samples</strong> J. S. Bach <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/badinerie.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/badinerie.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>nrk-bumblebee</strong> Nicolai Rimsky-Korsakov <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/bees.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/bees.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>bleulight</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/bleulight.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/bleulight.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>blue-fog-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/blue-fog.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/blue-fog.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>brahms-rhapsody</strong> Johannes Brahms <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/brahms-rhapsody.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/brahms-rhapsody.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>bugbreaker-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/bugbreaker.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/bugbreaker.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Busybody</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/busybody.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/busybody.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>CamelWorld-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/camels.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/camels.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>cave</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/cave1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/cave1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Celestial-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/celestial.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/celestial.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Chillin-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chillin.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chillin.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>chop-squad-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chop-squad.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chop-squad.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>chopin-ballade-1</strong> Frederic Chopin <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chopin-ballade-1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chopin-ballade-1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>chopin-ballade-2</strong> Frederic Chopin <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chopin-ballade-2.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chopin-ballade-2.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>chopin-nocturne</strong> Frederic Chopin <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chopin-nocturne.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chopin-nocturne.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>chunnel</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chunnell.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/chunnell.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>bach-prelude-1</strong> Johann Sebastian Bach <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/clavierr.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/clavierr.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>cozy</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/cozy2.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/cozy2.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Curious</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/curious.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/curious.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>garden-of-time-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/garden.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/garden.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Grandeur</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/grandeur.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/grandeur.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>grinning pound-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/grinpound.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/grinpound.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Modern Rock</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/groov.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/groov.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Groovedeux-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/groovdeux.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/groovdeux.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Happy Go Lucky</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/happy-go-lucky.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/happy-go-lucky.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>hardtek005-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/hardtek.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/hardtek.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Hi-tech-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/high-tech.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/high-tech.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>hyperactive</strong> Thomas Dolby <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/jazzin.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/jazzin.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Jetset-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/jetset.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/jetset.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>kraftytechy-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/kraftytech3.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/kraftytech3.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>la-barriera-w-samples</strong> Anonymous <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/la-barriera.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/la-barriera.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Loungy-Sixties</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/loungy-sixties.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/loungy-sixties.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Man-o-war-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/man-o-war.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/man-o-war.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>mouret-rondeau</strong> Jean-Phillipe Mouret <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/master1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/master1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>mendelssohn-prelude</strong> Felix Mendelssohn <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/menop.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/menop.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>mendelssohn-prelude</strong> Felix Mendelssohn <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/menop(2).rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/menop(2).rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>mozart-symphony40</strong> Wolfgang Amadeus Mozart <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/mozart-symphony40.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/mozart-symphony40.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Mystical</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/mystical.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/mystical.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>naugal</strong> Kim Cascone <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/naugaler.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/naugaler.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>obliquia-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/obliquia.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/obliquia.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>overmind</strong> Kim Cascone <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/ovrmind.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/ovrmind.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>pacifica</strong> Kim Cascone <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/pacifica1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/pacifica1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Pastorale</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/pastorale.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/pastorale.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>personal twilight</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/personal-twilight.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/personal-twilight.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>popster-full-samples</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/popster.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/popster.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>precipice</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/precipice.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/precipice.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>purcell-voluntary</strong> Henry Purcell <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/Purcell-voluntary.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/Purcell-voluntary.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Quietude</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/quietude.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/quietude.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Ambient</strong> Thomas Dolby <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/relax1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/relax1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Reminisce</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/reminisce.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/reminisce.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>renegado-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/renegado.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/renegado.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>schizo-trance-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/schizotrance.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/schizotrance.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>seethroo-full-alt</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/seethroo.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/seethroo.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>shibuya-ku</strong> Paul &#x27;Kyoto Sushi Man&#x27; Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/shibuya-ku1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/shibuya-ku1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>smetana-moldau</strong> Bedrich Smetana <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/smetana-moldau.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/smetana-moldau.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Smoothgroove-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/smooth-groov.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/smooth-groov.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Sociable</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/sociable.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/sociable.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Sunlane-full\r</strong> Thomas Dolby &amp; Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/sunlane.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/sunlane.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>SynchoTronic</strong> Paul Sebastien, Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/synchotronic.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/synchotronic.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>travelling</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/travelng.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/travelng.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>tripwire-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/tripwire.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/tripwire.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>Tropicalist-full</strong> Brian Salter <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/tropicalist.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/tropicalist.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>undersea</strong> Kim Cascone <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/undersea1.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/undersea1.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>vampster-full</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/vampster.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/vampster.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>waitinggame</strong> Paul Sebastien <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/waitingame.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/waitingame.rmf#modulez-queue\">Add to playlist</a></li>"
    "<li><strong>windows-everywhere</strong> Kim Cascone <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/windows-everywhere.rmf\">Play</a> · <a href=\"https://www.cosomenterprise.com/webtv-music/originals/rmf/windows-everywhere.rmf#modulez-queue\">Add to playlist</a></li>"
    "</ul></main></html>";

static const char modulez_soundmusicsys_catalog[] =
"<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>SoundMusicSys RMFs</title>"
"<style>:root{color-scheme:dark;background:#202124;color:#fff;font:bold 20px/1.5 sans-serif}body{max-width:60rem;margin:1rem auto;padding:0 1rem}input{background:#303134;color:white;font:inherit;padding:.3em;max-width:95%}summary{cursor:pointer;padding:.5rem 0}ul{list-style:none;padding:0}li{padding:.4rem 0;border-bottom:1px solid #555}a{color:white;padding:.2rem}a:focus-visible,summary:focus-visible,input:focus-visible{outline:3px solid #9bd5ff}span{overflow-wrap:anywhere}</style>"
"<main><h1>SoundMusicSys RMFs</h1><label>Search 990 tracks <input id=\"search\" type=\"search\"></label><p id=\"empty\" hidden>No matching tracks.</p>"
"<details><summary>mod2rmf (16)</summary><ul><li><span>1981-DataJack.s3m.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/1981-DataJack.s3m.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/1981-DataJack.s3m.rmf#modulez-queue\">Add to playlist</a></li><li><span>1984-Network.s3m.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/1984-Network.s3m.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/1984-Network.s3m.rmf#modulez-queue\">Add to playlist</a></li><li><span>3d.mod.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/3d.mod.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/3d.mod.rmf#modulez-queue\">Add to playlist</a></li><li><span>Alcatraz - CrunchoMatic intro.xm.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/Alcatraz%20-%20CrunchoMatic%20intro.xm.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/Alcatraz%20-%20CrunchoMatic%20intro.xm.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/aqua.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/aqua.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua.spread.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/aqua.spread.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/aqua.spread.rmf#modulez-queue\">Add to playlist</a></li><li><span>BeatHook.s3m.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/BeatHook.s3m.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/BeatHook.s3m.rmf#modulez-queue\">Add to playlist</a></li><li><span>btwlsd.mod.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/btwlsd.mod.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/btwlsd.mod.rmf#modulez-queue\">Add to playlist</a></li><li><span>collapse_music1.s3m.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/collapse_music1.s3m.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/collapse_music1.s3m.rmf#modulez-queue\">Add to playlist</a></li><li><span>collapse_music2.s3m.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/collapse_music2.s3m.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/collapse_music2.s3m.rmf#modulez-queue\">Add to playlist</a></li><li><span>intro number 112.mod.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/intro%20number%20112.mod.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/intro%20number%20112.mod.rmf#modulez-queue\">Add to playlist</a></li><li><span>loader02.mod.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/loader02.mod.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/loader02.mod.rmf#modulez-queue\">Add to playlist</a></li><li><span>loader1.mod.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/loader1.mod.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/loader1.mod.rmf#modulez-queue\">Add to playlist</a></li><li><span>MegaManX.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/MegaManX.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/MegaManX.rmf#modulez-queue\">Add to playlist</a></li><li><span>modnews.s3m.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/modnews.s3m.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/modnews.s3m.rmf#modulez-queue\">Add to playlist</a></li><li><span>PLANETS.mod.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/PLANETS.mod.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/mod2rmf/PLANETS.mod.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>Other (224)</summary><ul><li><span>130reversal-long (MPEG 56k).rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/130reversal-long%20%28MPEG%2056k%29.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/130reversal-long%20%28MPEG%2056k%29.rmf#modulez-queue\">Add to playlist</a></li><li><span>1voice.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/1voice.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/1voice.rmf#modulez-queue\">Add to playlist</a></li><li><span>2voices.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/2voices.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/2voices.rmf#modulez-queue\">Add to playlist</a></li><li><span>4voices.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/4voices.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/4voices.rmf#modulez-queue\">Add to playlist</a></li><li><span>8voices.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/8voices.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/8voices.rmf#modulez-queue\">Add to playlist</a></li><li><span>acid-sting.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/acid-sting.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/acid-sting.rmf#modulez-queue\">Add to playlist</a></li><li><span>aerialize-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aerialize-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aerialize-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>affectionate.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/affectionate.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/affectionate.rmf#modulez-queue\">Add to playlist</a></li><li><span>africatest4.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/africatest4.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/africatest4.rmf#modulez-queue\">Add to playlist</a></li><li><span>ah-ha.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ah-ha.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ah-ha.rmf#modulez-queue\">Add to playlist</a></li><li><span>Ajarna.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Ajarna.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Ajarna.rmf#modulez-queue\">Add to playlist</a></li><li><span>ambient-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>ambient-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>ambient-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>ambient.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ambient.rmf#modulez-queue\">Add to playlist</a></li><li><span>anxiety-attack.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/anxiety-attack.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/anxiety-attack.rmf#modulez-queue\">Add to playlist</a></li><li><span>applauncher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/applauncher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/applauncher.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aqua-sky-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aqua-sky-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aqua-sky-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aqua-sky-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aqua-sky.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/aqua-sky.rmf#modulez-queue\">Add to playlist</a></li><li><span>astral-matrix.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/astral-matrix.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/astral-matrix.rmf#modulez-queue\">Add to playlist</a></li><li><span>bach-prelude-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/bach-prelude-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/bach-prelude-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-Beeps.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Beeps.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Beeps.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-Clock.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Clock.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Clock.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-Dubby.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Dubby.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Dubby.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-Groove2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Groove2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Groove2.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-InfoPulse.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-InfoPulse.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-InfoPulse.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-News.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-News.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-News.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-Piano.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Piano.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Piano.rmf#modulez-queue\">Add to playlist</a></li><li><span>Background-Smooth.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Smooth.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Background-Smooth.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/badinerie.rmf#modulez-queue\">Add to playlist</a></li><li><span>beatnik-analogue.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/beatnik-analogue.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/beatnik-analogue.rmf#modulez-queue\">Add to playlist</a></li><li><span>beatnik-echo.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/beatnik-echo.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/beatnik-echo.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/bleulight-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/bleulight-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>blue-fog.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/blue-fog.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/blue-fog.rmf#modulez-queue\">Add to playlist</a></li><li><span>BostonRain.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/BostonRain.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/BostonRain.rmf#modulez-queue\">Add to playlist</a></li><li><span>bugbreaker.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/bugbreaker.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/bugbreaker.rmf#modulez-queue\">Add to playlist</a></li><li><span>busybody.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/busybody.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/busybody.rmf#modulez-queue\">Add to playlist</a></li><li><span>buzz-by.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/buzz-by.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/buzz-by.rmf#modulez-queue\">Add to playlist</a></li><li><span>cafe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cafe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cafe.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/camelworld-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>cascaderup.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cascaderup.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cascaderup.rmf#modulez-queue\">Add to playlist</a></li><li><span>cave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cave.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/celestial-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>Chaos Game2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Chaos%20Game2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Chaos%20Game2.rmf#modulez-queue\">Add to playlist</a></li><li><span>chiclet-click.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chiclet-click.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chiclet-click.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chillin.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chop-squad-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chop-squad-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chop-squad-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chop-squad-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-ballade-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chopin-ballade-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chopin-ballade-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-ballade-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chopin-ballade-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/chopin-ballade-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>classical-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>classical-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>classical-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>classical.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/classical.rmf#modulez-queue\">Add to playlist</a></li><li><span>click-warble.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/click-warble.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/click-warble.rmf#modulez-queue\">Add to playlist</a></li><li><span>collision.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/collision.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/collision.rmf#modulez-queue\">Add to playlist</a></li><li><span>colossus.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/colossus.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/colossus.rmf#modulez-queue\">Add to playlist</a></li><li><span>contemplate.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/contemplate.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/contemplate.rmf#modulez-queue\">Add to playlist</a></li><li><span>corp-tag.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/corp-tag.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/corp-tag.rmf#modulez-queue\">Add to playlist</a></li><li><span>creeping-fear.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/creeping-fear.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/creeping-fear.rmf#modulez-queue\">Add to playlist</a></li><li><span>cubic-fall.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cubic-fall.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/cubic-fall.rmf#modulez-queue\">Add to playlist</a></li><li><span>curious.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/curious.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/curious.rmf#modulez-queue\">Add to playlist</a></li><li><span>Cut Loop long.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Cut%20Loop%20long.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Cut%20Loop%20long.rmf#modulez-queue\">Add to playlist</a></li><li><span>descent.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/descent.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/descent.rmf#modulez-queue\">Add to playlist</a></li><li><span>Determinator.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Determinator.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Determinator.rmf#modulez-queue\">Add to playlist</a></li><li><span>DoorSlam.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/DoorSlam.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/DoorSlam.rmf#modulez-queue\">Add to playlist</a></li><li><span>doubleclicker.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/doubleclicker.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/doubleclicker.rmf#modulez-queue\">Add to playlist</a></li><li><span>elven-collision.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/elven-collision.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/elven-collision.rmf#modulez-queue\">Add to playlist</a></li><li><span>EndGame.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/EndGame.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/EndGame.rmf#modulez-queue\">Add to playlist</a></li><li><span>entrysnapper.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/entrysnapper.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/entrysnapper.rmf#modulez-queue\">Add to playlist</a></li><li><span>ethnik.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ethnik.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/ethnik.rmf#modulez-queue\">Add to playlist</a></li><li><span>euro-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/euro-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/euro-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>evening-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/evening-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/evening-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>falling-beep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/falling-beep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/falling-beep.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Arrival.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Arrival.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Arrival.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Cascade.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Cascade.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Cascade.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-CorpSting1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-CorpSting1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-CorpSting1.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Finished.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Finished.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Finished.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Harp.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Harp.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Harp.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Horserace.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Horserace.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Horserace.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Majesty.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Majesty.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Majesty.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Mars.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Mars.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Mars.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Presenting.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Presenting.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Presenting.rmf#modulez-queue\">Add to playlist</a></li><li><span>Fanfare-Sports.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Sports.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Fanfare-Sports.rmf#modulez-queue\">Add to playlist</a></li><li><span>filteredsquarewave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/filteredsquarewave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/filteredsquarewave.rmf#modulez-queue\">Add to playlist</a></li><li><span>flasher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/flasher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/flasher.rmf#modulez-queue\">Add to playlist</a></li><li><span>flowchart.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/flowchart.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/flowchart.rmf#modulez-queue\">Add to playlist</a></li><li><span>fluteyopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/fluteyopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/fluteyopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>foscil.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/foscil.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/foscil.rmf#modulez-queue\">Add to playlist</a></li><li><span>friendlypad.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/friendlypad.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/friendlypad.rmf#modulez-queue\">Add to playlist</a></li><li><span>funky-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/funky-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/funky-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>funky-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/funky-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/funky-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>funky-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/funky-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/funky-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/garden-of-time-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/garden-of-time-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/garden-of-time-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/garden-of-time-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/garden-of-time-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/garden-of-time-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>glimmer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/glimmer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/glimmer.rmf#modulez-queue\">Add to playlist</a></li><li><span>grab-em.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grab-em.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grab-em.rmf#modulez-queue\">Add to playlist</a></li><li><span>green-world.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/green-world.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/green-world.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grinning-pound-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grinning-pound-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grinning-pound-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grinning-pound-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grinning-pound-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/grinning-pound-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-solo.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-solo.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/groovedeux-solo.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hardtek.rmf#modulez-queue\">Add to playlist</a></li><li><span>health_and_safety.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/health_and_safety.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/health_and_safety.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello-kitty.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hello-kitty.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hello-kitty.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello-kitty2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hello-kitty2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hello-kitty2.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hi-tech-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hi-tech-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hi-tech-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hi-tech-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hi-tech-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hi-tech-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hide &#x27;n Seek.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hide%20%27n%20Seek.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hide%20%27n%20Seek.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-Kicker1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Kicker1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Kicker1.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-Kicker2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Kicker2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Kicker2.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-Kicker5.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Kicker5.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Kicker5.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-LudwigVan.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-LudwigVan.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-LudwigVan.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-Magic.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Magic.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-Magic.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-MysteryChime.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-MysteryChime.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-MysteryChime.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-SportsOrganCharge.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-SportsOrganCharge.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-SportsOrganCharge.rmf#modulez-queue\">Add to playlist</a></li><li><span>Hits-ZoomAndHit.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-ZoomAndHit.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Hits-ZoomAndHit.rmf#modulez-queue\">Add to playlist</a></li><li><span>hornstabber.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hornstabber.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hornstabber.rmf#modulez-queue\">Add to playlist</a></li><li><span>house.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/house.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/house.rmf#modulez-queue\">Add to playlist</a></li><li><span>hyperactive.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hyperactive.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/hyperactive.rmf#modulez-queue\">Add to playlist</a></li><li><span>inside-out.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/inside-out.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/inside-out.rmf#modulez-queue\">Add to playlist</a></li><li><span>intermission_time.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/intermission_time.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/intermission_time.rmf#modulez-queue\">Add to playlist</a></li><li><span>intrigue.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/intrigue.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/intrigue.rmf#modulez-queue\">Add to playlist</a></li><li><span>Intro.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Intro.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Intro.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-groove03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset-groove03.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jetset.rmf#modulez-queue\">Add to playlist</a></li><li><span>jungle.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jungle.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/jungle.rmf#modulez-queue\">Add to playlist</a></li><li><span>little_boss.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/little_boss.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/little_boss.rmf#modulez-queue\">Add to playlist</a></li><li><span>loop.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loop.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loop.rmf#modulez-queue\">Add to playlist</a></li><li><span>loopnote_pan.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loopnote_pan.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loopnote_pan.rmf#modulez-queue\">Add to playlist</a></li><li><span>loopnote_rez.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loopnote_rez.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loopnote_rez.rmf#modulez-queue\">Add to playlist</a></li><li><span>lounge.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/lounge.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/lounge.rmf#modulez-queue\">Add to playlist</a></li><li><span>loungy-sixties.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loungy-sixties.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/loungy-sixties.rmf#modulez-queue\">Add to playlist</a></li><li><span>LT_RMF_alaw.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_alaw.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_alaw.rmf#modulez-queue\">Add to playlist</a></li><li><span>LT_RMF_IMA.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_IMA.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_IMA.rmf#modulez-queue\">Add to playlist</a></li><li><span>LT_RMF_MPEG.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_MPEG.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_MPEG.rmf#modulez-queue\">Add to playlist</a></li><li><span>LT_RMF_no-cust.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_no-cust.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_no-cust.rmf#modulez-queue\">Add to playlist</a></li><li><span>LT_RMF_PCM.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_PCM.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_PCM.rmf#modulez-queue\">Add to playlist</a></li><li><span>LT_RMF_ulaw.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_ulaw.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/LT_RMF_ulaw.rmf#modulez-queue\">Add to playlist</a></li><li><span>Misc-CashRegister.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Misc-CashRegister.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Misc-CashRegister.rmf#modulez-queue\">Add to playlist</a></li><li><span>Misc-ThruPhoneRing.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Misc-ThruPhoneRing.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Misc-ThruPhoneRing.rmf#modulez-queue\">Add to playlist</a></li><li><span>modern-rock.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/modern-rock.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/modern-rock.rmf#modulez-queue\">Add to playlist</a></li><li><span>mono16_22.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono16_22.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono16_22.rmf#modulez-queue\">Add to playlist</a></li><li><span>mono16_44.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono16_44.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono16_44.rmf#modulez-queue\">Add to playlist</a></li><li><span>mono8_22.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono8_22.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono8_22.rmf#modulez-queue\">Add to playlist</a></li><li><span>mono8_44.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono8_44.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mono8_44.rmf#modulez-queue\">Add to playlist</a></li><li><span>mystical.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mystical.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/mystical.rmf#modulez-queue\">Add to playlist</a></li><li><span>normalwithoutsamples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/normalwithoutsamples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/normalwithoutsamples.rmf#modulez-queue\">Add to playlist</a></li><li><span>Offbeat.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Offbeat.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Offbeat.rmf#modulez-queue\">Add to playlist</a></li><li><span>panik.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/panik.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/panik.rmf#modulez-queue\">Add to playlist</a></li><li><span>PedrosTurn.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/PedrosTurn.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/PedrosTurn.rmf#modulez-queue\">Add to playlist</a></li><li><span>pixie_kicks.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/pixie_kicks.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/pixie_kicks.rmf#modulez-queue\">Add to playlist</a></li><li><span>polyzoot-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/polyzoot-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/polyzoot-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>Purcell-voluntary.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Purcell-voluntary.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Purcell-voluntary.rmf#modulez-queue\">Add to playlist</a></li><li><span>renegado-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/renegado-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/renegado-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>rum_punchy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/rum_punchy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/rum_punchy.rmf#modulez-queue\">Add to playlist</a></li><li><span>Salt flats at dawn.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Salt%20flats%20at%20dawn.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Salt%20flats%20at%20dawn.rmf#modulez-queue\">Add to playlist</a></li><li><span>sfx-medley.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/sfx-medley.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/sfx-medley.rmf#modulez-queue\">Add to playlist</a></li><li><span>sine.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/sine.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/sine.rmf#modulez-queue\">Add to playlist</a></li><li><span>snearz.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/snearz.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/snearz.rmf#modulez-queue\">Add to playlist</a></li><li><span>Sound Surfing.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Sound%20Surfing.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Sound%20Surfing.rmf#modulez-queue\">Add to playlist</a></li><li><span>spacerock2L.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/spacerock2L.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/spacerock2L.rmf#modulez-queue\">Add to playlist</a></li><li><span>squarewave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/squarewave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/squarewave.rmf#modulez-queue\">Add to playlist</a></li><li><span>stereo16_22.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo16_22.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo16_22.rmf#modulez-queue\">Add to playlist</a></li><li><span>stereo16_44.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo16_44.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo16_44.rmf#modulez-queue\">Add to playlist</a></li><li><span>stereo8_22.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo8_22.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo8_22.rmf#modulez-queue\">Add to playlist</a></li><li><span>stereo8_44.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo8_44.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stereo8_44.rmf#modulez-queue\">Add to playlist</a></li><li><span>stub.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stub.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/stub.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/synchotronic-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/synchotronic-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>techno-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>techno-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>techno-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>techno.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/techno.rmf#modulez-queue\">Add to playlist</a></li><li><span>tell-me-about.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tell-me-about.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tell-me-about.rmf#modulez-queue\">Add to playlist</a></li><li><span>the-future-is.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/the-future-is.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/the-future-is.rmf#modulez-queue\">Add to playlist</a></li><li><span>the_big_onion.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/the_big_onion.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/the_big_onion.rmf#modulez-queue\">Add to playlist</a></li><li><span>Timeport.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Timeport.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Timeport.rmf#modulez-queue\">Add to playlist</a></li><li><span>trance-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>trance-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>trance-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>trance.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/trance.rmf#modulez-queue\">Add to playlist</a></li><li><span>Trechno.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Trechno.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Trechno.rmf#modulez-queue\">Add to playlist</a></li><li><span>tricky_tracks.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tricky_tracks.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tricky_tracks.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tropicalist-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tropicalist-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tropicalist-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/tropicalist-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-BeepClick1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-BeepClick1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-BeepClick1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-CarriageReturn.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-CarriageReturn.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-CarriageReturn.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Chimes.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-Chimes.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-Chimes.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Choice1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-Choice1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UI-Choice1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UncleJamesFunk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UncleJamesFunk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/UncleJamesFunk.rmf#modulez-queue\">Add to playlist</a></li><li><span>Up 4 It.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Up%204%20It.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/Up%204%20It.rmf#modulez-queue\">Add to playlist</a></li><li><span>waitinggame.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/waitinggame.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/waitinggame.rmf#modulez-queue\">Add to playlist</a></li><li><span>wantcha.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/Other/wantcha.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/Other/wantcha.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-ambient (22)</summary><ul><li><span>backwaters.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/backwaters.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/backwaters.rmf#modulez-queue\">Add to playlist</a></li><li><span>byzantium-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/byzantium-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/byzantium-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>byzantium.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/byzantium.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/byzantium.rmf#modulez-queue\">Add to playlist</a></li><li><span>cave-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/cave-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/cave-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>cave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/cave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/cave.rmf#modulez-queue\">Add to playlist</a></li><li><span>chunnel.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/chunnel.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/chunnel.rmf#modulez-queue\">Add to playlist</a></li><li><span>cozy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/cozy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/cozy.rmf#modulez-queue\">Add to playlist</a></li><li><span>moodrider-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/moodrider-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/moodrider-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>moodrider.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/moodrider.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/moodrider.rmf#modulez-queue\">Add to playlist</a></li><li><span>naugal.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/naugal.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/naugal.rmf#modulez-queue\">Add to playlist</a></li><li><span>overmind-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/overmind-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/overmind-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>overmind.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/overmind.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/overmind.rmf#modulez-queue\">Add to playlist</a></li><li><span>pacifica-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/pacifica-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/pacifica-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>pacifica.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/pacifica.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/pacifica.rmf#modulez-queue\">Add to playlist</a></li><li><span>personal-twilight.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/personal-twilight.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/personal-twilight.rmf#modulez-queue\">Add to playlist</a></li><li><span>precipice.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/precipice.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/precipice.rmf#modulez-queue\">Add to playlist</a></li><li><span>shibuya-ku.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/shibuya-ku.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/shibuya-ku.rmf#modulez-queue\">Add to playlist</a></li><li><span>travelling-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/travelling-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/travelling-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>travelling.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/travelling.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/travelling.rmf#modulez-queue\">Add to playlist</a></li><li><span>undersea-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/undersea-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/undersea-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>undersea.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/undersea.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/undersea.rmf#modulez-queue\">Add to playlist</a></li><li><span>waitinggame.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/waitinggame.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-ambient/waitinggame.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-atmospheres (28)</summary><ul><li><span>7th-storey-traffic.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/7th-storey-traffic.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/7th-storey-traffic.rmf#modulez-queue\">Add to playlist</a></li><li><span>busy-bar.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/busy-bar.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/busy-bar.rmf#modulez-queue\">Add to playlist</a></li><li><span>forest-birds.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/forest-birds.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/forest-birds.rmf#modulez-queue\">Add to playlist</a></li><li><span>komputordome.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/komputordome.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/komputordome.rmf#modulez-queue\">Add to playlist</a></li><li><span>lush-lagoon-big.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/lush-lagoon-big.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/lush-lagoon-big.rmf#modulez-queue\">Add to playlist</a></li><li><span>lush-lagoon.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/lush-lagoon.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/lush-lagoon.rmf#modulez-queue\">Add to playlist</a></li><li><span>modern-office.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/modern-office.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/modern-office.rmf#modulez-queue\">Add to playlist</a></li><li><span>money.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/money.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/money.rmf#modulez-queue\">Add to playlist</a></li><li><span>mystical-cave-big.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/mystical-cave-big.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/mystical-cave-big.rmf#modulez-queue\">Add to playlist</a></li><li><span>mystical-cave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/mystical-cave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/mystical-cave.rmf#modulez-queue\">Add to playlist</a></li><li><span>netherworld.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/netherworld.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/netherworld.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-factory-big.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-factory-big.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-factory-big.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-factory.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-factory.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-factory.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-forest-alt1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest-alt1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest-alt1.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-forest-alt2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest-alt2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest-alt2.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-forest-alt3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest-alt3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest-alt3.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-forest.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/night-forest.rmf#modulez-queue\">Add to playlist</a></li><li><span>rainforest-alt1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/rainforest-alt1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/rainforest-alt1.rmf#modulez-queue\">Add to playlist</a></li><li><span>rainforest-alt2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/rainforest-alt2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/rainforest-alt2.rmf#modulez-queue\">Add to playlist</a></li><li><span>rainforest.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/rainforest.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/rainforest.rmf#modulez-queue\">Add to playlist</a></li><li><span>spacecraft.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/spacecraft.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/spacecraft.rmf#modulez-queue\">Add to playlist</a></li><li><span>sports-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/sports-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/sports-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>sports.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/sports.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/sports.rmf#modulez-queue\">Add to playlist</a></li><li><span>tarmac.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/tarmac.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/tarmac.rmf#modulez-queue\">Add to playlist</a></li><li><span>thunderstorm.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/thunderstorm.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/thunderstorm.rmf#modulez-queue\">Add to playlist</a></li><li><span>war-zone.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/war-zone.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/war-zone.rmf#modulez-queue\">Add to playlist</a></li><li><span>wind.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/wind.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/wind.rmf#modulez-queue\">Add to playlist</a></li><li><span>windchimes.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/windchimes.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-atmospheres/windchimes.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-classical (18)</summary><ul><li><span>bach-air.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/bach-air.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/bach-air.rmf#modulez-queue\">Add to playlist</a></li><li><span>bach-prelude-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/bach-prelude-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/bach-prelude-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>brahms-rhapsody.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/brahms-rhapsody.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/brahms-rhapsody.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-ballade-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/chopin-ballade-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/chopin-ballade-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-ballade-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/chopin-ballade-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/chopin-ballade-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-nocturne.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/chopin-nocturne.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/chopin-nocturne.rmf#modulez-queue\">Add to playlist</a></li><li><span>la-barriera-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/la-barriera-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/la-barriera-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>lvb-moonlight.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/lvb-moonlight.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/lvb-moonlight.rmf#modulez-queue\">Add to playlist</a></li><li><span>lvb-ode-to-joy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/lvb-ode-to-joy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/lvb-ode-to-joy.rmf#modulez-queue\">Add to playlist</a></li><li><span>lvb-scherzo9th.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/lvb-scherzo9th.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/lvb-scherzo9th.rmf#modulez-queue\">Add to playlist</a></li><li><span>mendelssohn-prelude.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mendelssohn-prelude.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mendelssohn-prelude.rmf#modulez-queue\">Add to playlist</a></li><li><span>mm-promenade.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mm-promenade.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mm-promenade.rmf#modulez-queue\">Add to playlist</a></li><li><span>mouret-rondeau.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mouret-rondeau.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mouret-rondeau.rmf#modulez-queue\">Add to playlist</a></li><li><span>mozart-symphony40.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mozart-symphony40.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/mozart-symphony40.rmf#modulez-queue\">Add to playlist</a></li><li><span>nrk-bumblebee.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/nrk-bumblebee.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/nrk-bumblebee.rmf#modulez-queue\">Add to playlist</a></li><li><span>purcell-voluntary.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/purcell-voluntary.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/purcell-voluntary.rmf#modulez-queue\">Add to playlist</a></li><li><span>schubert-ave-maria.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/schubert-ave-maria.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/schubert-ave-maria.rmf#modulez-queue\">Add to playlist</a></li><li><span>smetana-moldau.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/smetana-moldau.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-classical/smetana-moldau.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-electronica (8)</summary><ul><li><span>corduroy-trousers.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/corduroy-trousers.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/corduroy-trousers.rmf#modulez-queue\">Add to playlist</a></li><li><span>gun.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/gun.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/gun.rmf#modulez-queue\">Add to playlist</a></li><li><span>illusion-phase-remix.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/illusion-phase-remix.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/illusion-phase-remix.rmf#modulez-queue\">Add to playlist</a></li><li><span>illusion-phase.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/illusion-phase.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/illusion-phase.rmf#modulez-queue\">Add to playlist</a></li><li><span>impulse.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/impulse.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/impulse.rmf#modulez-queue\">Add to playlist</a></li><li><span>melbourne.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/melbourne.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/melbourne.rmf#modulez-queue\">Add to playlist</a></li><li><span>nuroflora.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/nuroflora.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/nuroflora.rmf#modulez-queue\">Add to playlist</a></li><li><span>red.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/red.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-electronica/red.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-holiday (14)</summary><ul><li><span>auld-lang-syne.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/auld-lang-syne.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/auld-lang-syne.rmf#modulez-queue\">Add to playlist</a></li><li><span>deck-the-hall-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/deck-the-hall-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/deck-the-hall-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>deck-the-hall.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/deck-the-hall.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/deck-the-hall.rmf#modulez-queue\">Add to playlist</a></li><li><span>god-rest-ye-merry.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/god-rest-ye-merry.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/god-rest-ye-merry.rmf#modulez-queue\">Add to playlist</a></li><li><span>hallelujah.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/hallelujah.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/hallelujah.rmf#modulez-queue\">Add to playlist</a></li><li><span>jingle-bells-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/jingle-bells-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/jingle-bells-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>jingle-bells.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/jingle-bells.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/jingle-bells.rmf#modulez-queue\">Add to playlist</a></li><li><span>joy-to-the-world.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/joy-to-the-world.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/joy-to-the-world.rmf#modulez-queue\">Add to playlist</a></li><li><span>o-christmas-tree.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/o-christmas-tree.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/o-christmas-tree.rmf#modulez-queue\">Add to playlist</a></li><li><span>silent-night.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/silent-night.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/silent-night.rmf#modulez-queue\">Add to playlist</a></li><li><span>sugar-plum-fairy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/sugar-plum-fairy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/sugar-plum-fairy.rmf#modulez-queue\">Add to playlist</a></li><li><span>we-wish-you.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/we-wish-you.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/we-wish-you.rmf#modulez-queue\">Add to playlist</a></li><li><span>what-child-is-this-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/what-child-is-this-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/what-child-is-this-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>what-child-is-this.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/what-child-is-this.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday/what-child-is-this.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-holiday-sfx (4)</summary><ul><li><span>happy-new-year.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/happy-new-year.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/happy-new-year.rmf#modulez-queue\">Add to playlist</a></li><li><span>santa-claus.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/santa-claus.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/santa-claus.rmf#modulez-queue\">Add to playlist</a></li><li><span>sleighbells.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/sleighbells.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/sleighbells.rmf#modulez-queue\">Add to playlist</a></li><li><span>snowsteps.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/snowsteps.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-holiday-sfx/snowsteps.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-mellow (57)</summary><ul><li><span>aqua-sky-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/aqua-sky-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/badinerie-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/badinerie-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/badinerie-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/badinerie-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/badinerie-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/badinerie-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/camelworld-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/celestial-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/chillin-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/garden-of-time-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/grinning-pound-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/pastorale-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/smoothgroov-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-mellow/sunlane-w-samples.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-moods (15)</summary><ul><li><span>affectionate.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/affectionate.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/affectionate.rmf#modulez-queue\">Add to playlist</a></li><li><span>anticipation.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/anticipation.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/anticipation.rmf#modulez-queue\">Add to playlist</a></li><li><span>anxiety-attack.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/anxiety-attack.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/anxiety-attack.rmf#modulez-queue\">Add to playlist</a></li><li><span>busybody.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/busybody.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/busybody.rmf#modulez-queue\">Add to playlist</a></li><li><span>contemplate.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/contemplate.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/contemplate.rmf#modulez-queue\">Add to playlist</a></li><li><span>creeping-fear.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/creeping-fear.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/creeping-fear.rmf#modulez-queue\">Add to playlist</a></li><li><span>curious.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/curious.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/curious.rmf#modulez-queue\">Add to playlist</a></li><li><span>grandeur.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/grandeur.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/grandeur.rmf#modulez-queue\">Add to playlist</a></li><li><span>happy-go-lucky.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/happy-go-lucky.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/happy-go-lucky.rmf#modulez-queue\">Add to playlist</a></li><li><span>intrigue.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/intrigue.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/intrigue.rmf#modulez-queue\">Add to playlist</a></li><li><span>loungy-sixties.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/loungy-sixties.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/loungy-sixties.rmf#modulez-queue\">Add to playlist</a></li><li><span>mystical.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/mystical.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/mystical.rmf#modulez-queue\">Add to playlist</a></li><li><span>quietude.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/quietude.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/quietude.rmf#modulez-queue\">Add to playlist</a></li><li><span>reminisce.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/reminisce.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/reminisce.rmf#modulez-queue\">Add to playlist</a></li><li><span>sociable.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/sociable.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-moods/sociable.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-sonic-icons (86)</summary><ul><li><span>acid-sting.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/acid-sting.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/acid-sting.rmf#modulez-queue\">Add to playlist</a></li><li><span>alien-landscape.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/alien-landscape.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/alien-landscape.rmf#modulez-queue\">Add to playlist</a></li><li><span>applauncher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/applauncher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/applauncher.rmf#modulez-queue\">Add to playlist</a></li><li><span>asteroid-belt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/asteroid-belt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/asteroid-belt.rmf#modulez-queue\">Add to playlist</a></li><li><span>astral-matrix.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/astral-matrix.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/astral-matrix.rmf#modulez-queue\">Add to playlist</a></li><li><span>atomictea.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/atomictea.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/atomictea.rmf#modulez-queue\">Add to playlist</a></li><li><span>bellweather.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/bellweather.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/bellweather.rmf#modulez-queue\">Add to playlist</a></li><li><span>blue-blade.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/blue-blade.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/blue-blade.rmf#modulez-queue\">Add to playlist</a></li><li><span>bubble-memory.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/bubble-memory.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/bubble-memory.rmf#modulez-queue\">Add to playlist</a></li><li><span>buzz-by.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/buzz-by.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/buzz-by.rmf#modulez-queue\">Add to playlist</a></li><li><span>cascaderup.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/cascaderup.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/cascaderup.rmf#modulez-queue\">Add to playlist</a></li><li><span>celloaccent.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/celloaccent.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/celloaccent.rmf#modulez-queue\">Add to playlist</a></li><li><span>chiclet-click.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/chiclet-click.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/chiclet-click.rmf#modulez-queue\">Add to playlist</a></li><li><span>chirp-alert.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/chirp-alert.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/chirp-alert.rmf#modulez-queue\">Add to playlist</a></li><li><span>click-warble.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/click-warble.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/click-warble.rmf#modulez-queue\">Add to playlist</a></li><li><span>collision.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/collision.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/collision.rmf#modulez-queue\">Add to playlist</a></li><li><span>copper-moon.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/copper-moon.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/copper-moon.rmf#modulez-queue\">Add to playlist</a></li><li><span>cubic-fall.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/cubic-fall.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/cubic-fall.rmf#modulez-queue\">Add to playlist</a></li><li><span>descent.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/descent.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/descent.rmf#modulez-queue\">Add to playlist</a></li><li><span>doubleclicker.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/doubleclicker.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/doubleclicker.rmf#modulez-queue\">Add to playlist</a></li><li><span>elven-collision.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/elven-collision.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/elven-collision.rmf#modulez-queue\">Add to playlist</a></li><li><span>entrysnapper.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/entrysnapper.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/entrysnapper.rmf#modulez-queue\">Add to playlist</a></li><li><span>euro-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/euro-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/euro-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>falling-beep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/falling-beep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/falling-beep.rmf#modulez-queue\">Add to playlist</a></li><li><span>flasher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/flasher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/flasher.rmf#modulez-queue\">Add to playlist</a></li><li><span>flowchart.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/flowchart.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/flowchart.rmf#modulez-queue\">Add to playlist</a></li><li><span>fluteyopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/fluteyopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/fluteyopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>foscil.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/foscil.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/foscil.rmf#modulez-queue\">Add to playlist</a></li><li><span>friendlypad.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/friendlypad.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/friendlypad.rmf#modulez-queue\">Add to playlist</a></li><li><span>gravity.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/gravity.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/gravity.rmf#modulez-queue\">Add to playlist</a></li><li><span>green-world.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/green-world.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/green-world.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello-kitty.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hello-kitty.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hello-kitty.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello-kitty2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hello-kitty2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hello-kitty2.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-popclick.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hi-popclick.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hi-popclick.rmf#modulez-queue\">Add to playlist</a></li><li><span>hornstabber.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hornstabber.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/hornstabber.rmf#modulez-queue\">Add to playlist</a></li><li><span>insectoid.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/insectoid.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/insectoid.rmf#modulez-queue\">Add to playlist</a></li><li><span>inside-out.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/inside-out.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/inside-out.rmf#modulez-queue\">Add to playlist</a></li><li><span>lo-popclick.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lo-popclick.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lo-popclick.rmf#modulez-queue\">Add to playlist</a></li><li><span>lowstaberbreathe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lowstaberbreathe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lowstaberbreathe.rmf#modulez-queue\">Add to playlist</a></li><li><span>lunar-landing.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lunar-landing.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lunar-landing.rmf#modulez-queue\">Add to playlist</a></li><li><span>lunar-orbit-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lunar-orbit-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lunar-orbit-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>lunar-orbit-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lunar-orbit-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lunar-orbit-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>lusherdrone.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lusherdrone.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lusherdrone.rmf#modulez-queue\">Add to playlist</a></li><li><span>lushopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lushopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/lushopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>marshimmer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/marshimmer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/marshimmer.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-4.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-4.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mechanix-4.rmf#modulez-queue\">Add to playlist</a></li><li><span>mellow-yellow.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mellow-yellow.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mellow-yellow.rmf#modulez-queue\">Add to playlist</a></li><li><span>metalfolderopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/metalfolderopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/metalfolderopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>microbes.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/microbes.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/microbes.rmf#modulez-queue\">Add to playlist</a></li><li><span>mission-control.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mission-control.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/mission-control.rmf#modulez-queue\">Add to playlist</a></li><li><span>moon-glow.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/moon-glow.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/moon-glow.rmf#modulez-queue\">Add to playlist</a></li><li><span>moon-sprout.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/moon-sprout.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/moon-sprout.rmf#modulez-queue\">Add to playlist</a></li><li><span>moonrise.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/moonrise.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/moonrise.rmf#modulez-queue\">Add to playlist</a></li><li><span>nebula-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/nebula-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/nebula-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>noodle-factory.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/noodle-factory.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/noodle-factory.rmf#modulez-queue\">Add to playlist</a></li><li><span>oil-fone.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/oil-fone.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/oil-fone.rmf#modulez-queue\">Add to playlist</a></li><li><span>orbital.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/orbital.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/orbital.rmf#modulez-queue\">Add to playlist</a></li><li><span>particle-spray.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/particle-spray.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/particle-spray.rmf#modulez-queue\">Add to playlist</a></li><li><span>phazer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/phazer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/phazer.rmf#modulez-queue\">Add to playlist</a></li><li><span>purple-sphere.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/purple-sphere.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/purple-sphere.rmf#modulez-queue\">Add to playlist</a></li><li><span>push-thru.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/push-thru.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/push-thru.rmf#modulez-queue\">Add to playlist</a></li><li><span>quazar.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/quazar.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/quazar.rmf#modulez-queue\">Add to playlist</a></li><li><span>raygun.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/raygun.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/raygun.rmf#modulez-queue\">Add to playlist</a></li><li><span>ring-cloud.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/ring-cloud.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/ring-cloud.rmf#modulez-queue\">Add to playlist</a></li><li><span>silver-sphere.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/silver-sphere.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/silver-sphere.rmf#modulez-queue\">Add to playlist</a></li><li><span>soft-insertion.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/soft-insertion.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/soft-insertion.rmf#modulez-queue\">Add to playlist</a></li><li><span>soft-selection.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/soft-selection.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/soft-selection.rmf#modulez-queue\">Add to playlist</a></li><li><span>solar-flare.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/solar-flare.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/solar-flare.rmf#modulez-queue\">Add to playlist</a></li><li><span>space-junk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/space-junk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/space-junk.rmf#modulez-queue\">Add to playlist</a></li><li><span>space-legs.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/space-legs.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/space-legs.rmf#modulez-queue\">Add to playlist</a></li><li><span>splunk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/splunk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/splunk.rmf#modulez-queue\">Add to playlist</a></li><li><span>square-beep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/square-beep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/square-beep.rmf#modulez-queue\">Add to playlist</a></li><li><span>success.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/success.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/success.rmf#modulez-queue\">Add to playlist</a></li><li><span>swish-42.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/swish-42.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/swish-42.rmf#modulez-queue\">Add to playlist</a></li><li><span>synthtoggler.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/synthtoggler.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/synthtoggler.rmf#modulez-queue\">Add to playlist</a></li><li><span>terraform.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/terraform.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/terraform.rmf#modulez-queue\">Add to playlist</a></li><li><span>tickermove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/tickermove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/tickermove.rmf#modulez-queue\">Add to playlist</a></li><li><span>tranquility-base.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/tranquility-base.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/tranquility-base.rmf#modulez-queue\">Add to playlist</a></li><li><span>venus-clave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/venus-clave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/venus-clave.rmf#modulez-queue\">Add to playlist</a></li><li><span>venus-probe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/venus-probe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/venus-probe.rmf#modulez-queue\">Add to playlist</a></li><li><span>warbler.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/warbler.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/warbler.rmf#modulez-queue\">Add to playlist</a></li><li><span>womperhit.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/womperhit.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/womperhit.rmf#modulez-queue\">Add to playlist</a></li><li><span>zoopover.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/zoopover.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons/zoopover.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-sonic-icons2 (29)</summary><ul><li><span>bell-core.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bell-core.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bell-core.rmf#modulez-queue\">Add to playlist</a></li><li><span>bionic.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bionic.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bionic.rmf#modulez-queue\">Add to playlist</a></li><li><span>bite-beep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bite-beep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bite-beep.rmf#modulez-queue\">Add to playlist</a></li><li><span>bubble-round.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bubble-round.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/bubble-round.rmf#modulez-queue\">Add to playlist</a></li><li><span>buzzzz.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/buzzzz.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/buzzzz.rmf#modulez-queue\">Add to playlist</a></li><li><span>chirp-alert.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/chirp-alert.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/chirp-alert.rmf#modulez-queue\">Add to playlist</a></li><li><span>chompy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/chompy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/chompy.rmf#modulez-queue\">Add to playlist</a></li><li><span>connect.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/connect.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/connect.rmf#modulez-queue\">Add to playlist</a></li><li><span>creaky.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/creaky.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/creaky.rmf#modulez-queue\">Add to playlist</a></li><li><span>drops.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/drops.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/drops.rmf#modulez-queue\">Add to playlist</a></li><li><span>fizzlet.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/fizzlet.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/fizzlet.rmf#modulez-queue\">Add to playlist</a></li><li><span>flash-note.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/flash-note.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/flash-note.rmf#modulez-queue\">Add to playlist</a></li><li><span>goodbye1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/goodbye1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/goodbye1.rmf#modulez-queue\">Add to playlist</a></li><li><span>goodbye2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/goodbye2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/goodbye2.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/hello1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/hello1.rmf#modulez-queue\">Add to playlist</a></li><li><span>horizon.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/horizon.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/horizon.rmf#modulez-queue\">Add to playlist</a></li><li><span>long-shake.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/long-shake.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/long-shake.rmf#modulez-queue\">Add to playlist</a></li><li><span>phase-charge.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/phase-charge.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/phase-charge.rmf#modulez-queue\">Add to playlist</a></li><li><span>ping-me.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/ping-me.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/ping-me.rmf#modulez-queue\">Add to playlist</a></li><li><span>plunk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/plunk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/plunk.rmf#modulez-queue\">Add to playlist</a></li><li><span>short-buzz.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/short-buzz.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/short-buzz.rmf#modulez-queue\">Add to playlist</a></li><li><span>spine.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/spine.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/spine.rmf#modulez-queue\">Add to playlist</a></li><li><span>squee.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/squee.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/squee.rmf#modulez-queue\">Add to playlist</a></li><li><span>star-glide.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/star-glide.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/star-glide.rmf#modulez-queue\">Add to playlist</a></li><li><span>toaster.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/toaster.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/toaster.rmf#modulez-queue\">Add to playlist</a></li><li><span>toner.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/toner.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/toner.rmf#modulez-queue\">Add to playlist</a></li><li><span>trill.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/trill.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/trill.rmf#modulez-queue\">Add to playlist</a></li><li><span>warm.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/warm.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/warm.rmf#modulez-queue\">Add to playlist</a></li><li><span>whirly.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/whirly.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-sonic-icons2/whirly.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-stingers (20)</summary><ul><li><span>ah-ha.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/ah-ha.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/ah-ha.rmf#modulez-queue\">Add to playlist</a></li><li><span>big-entrance.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/big-entrance.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/big-entrance.rmf#modulez-queue\">Add to playlist</a></li><li><span>cafe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/cafe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/cafe.rmf#modulez-queue\">Add to playlist</a></li><li><span>colossus.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/colossus.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/colossus.rmf#modulez-queue\">Add to playlist</a></li><li><span>corp-tag.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/corp-tag.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/corp-tag.rmf#modulez-queue\">Add to playlist</a></li><li><span>crickets-loop.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/crickets-loop.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/crickets-loop.rmf#modulez-queue\">Add to playlist</a></li><li><span>ethnik.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/ethnik.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/ethnik.rmf#modulez-queue\">Add to playlist</a></li><li><span>evening-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/evening-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/evening-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>glimmer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/glimmer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/glimmer.rmf#modulez-queue\">Add to playlist</a></li><li><span>grab-em.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/grab-em.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/grab-em.rmf#modulez-queue\">Add to playlist</a></li><li><span>kule-guy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/kule-guy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/kule-guy.rmf#modulez-queue\">Add to playlist</a></li><li><span>monkey.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/monkey.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/monkey.rmf#modulez-queue\">Add to playlist</a></li><li><span>nature.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/nature.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/nature.rmf#modulez-queue\">Add to playlist</a></li><li><span>number-one.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/number-one.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/number-one.rmf#modulez-queue\">Add to playlist</a></li><li><span>ocean.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/ocean.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/ocean.rmf#modulez-queue\">Add to playlist</a></li><li><span>piano.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/piano.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/piano.rmf#modulez-queue\">Add to playlist</a></li><li><span>profile.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/profile.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/profile.rmf#modulez-queue\">Add to playlist</a></li><li><span>subtle.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/subtle.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/subtle.rmf#modulez-queue\">Add to playlist</a></li><li><span>swing-up.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/swing-up.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/swing-up.rmf#modulez-queue\">Add to playlist</a></li><li><span>techy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/techy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-stingers/techy.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-travel (19)</summary><ul><li><span>adelie-deflowered.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/adelie-deflowered.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/adelie-deflowered.rmf#modulez-queue\">Add to playlist</a></li><li><span>algarve.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/algarve.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/algarve.rmf#modulez-queue\">Add to playlist</a></li><li><span>debussy-entretiens.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/debussy-entretiens.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/debussy-entretiens.rmf#modulez-queue\">Add to playlist</a></li><li><span>earth-and-sky.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/earth-and-sky.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/earth-and-sky.rmf#modulez-queue\">Add to playlist</a></li><li><span>havana-fire.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/havana-fire.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/havana-fire.rmf#modulez-queue\">Add to playlist</a></li><li><span>homage.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/homage.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/homage.rmf#modulez-queue\">Add to playlist</a></li><li><span>jsbach-siciliano.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/jsbach-siciliano.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/jsbach-siciliano.rmf#modulez-queue\">Add to playlist</a></li><li><span>lost-in-the-greek-islands.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/lost-in-the-greek-islands.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/lost-in-the-greek-islands.rmf#modulez-queue\">Add to playlist</a></li><li><span>moss-beach.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/moss-beach.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/moss-beach.rmf#modulez-queue\">Add to playlist</a></li><li><span>parisian-cafe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/parisian-cafe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/parisian-cafe.rmf#modulez-queue\">Add to playlist</a></li><li><span>ravel-pavane.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/ravel-pavane.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/ravel-pavane.rmf#modulez-queue\">Add to playlist</a></li><li><span>sicilian-love-affair.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/sicilian-love-affair.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/sicilian-love-affair.rmf#modulez-queue\">Add to playlist</a></li><li><span>sun-drunk-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/sun-drunk-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/sun-drunk-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>sun-drunk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/sun-drunk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/sun-drunk.rmf#modulez-queue\">Add to playlist</a></li><li><span>tavarua.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/tavarua.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/tavarua.rmf#modulez-queue\">Add to playlist</a></li><li><span>trinidad.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/trinidad.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/trinidad.rmf#modulez-queue\">Add to playlist</a></li><li><span>valley-of-the-minds-eye.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/valley-of-the-minds-eye.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/valley-of-the-minds-eye.rmf#modulez-queue\">Add to playlist</a></li><li><span>where-shadows-dream-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/where-shadows-dream-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/where-shadows-dream-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>where-shadows-dream.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/where-shadows-dream.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-travel/where-shadows-dream.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-underground (37)</summary><ul><li><span>aerialize-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/aerialize-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/aerialize-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>aerialize-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/aerialize-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/aerialize-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bleulight.rmf#modulez-queue\">Add to playlist</a></li><li><span>blue-fog-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/blue-fog-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/blue-fog-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>blue-fog-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/blue-fog-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/blue-fog-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>blue-fog-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/blue-fog-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/blue-fog-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>bugbreaker-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bugbreaker-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bugbreaker-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>bugbreaker-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bugbreaker-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bugbreaker-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>bugbreaker-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bugbreaker-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/bugbreaker-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/chop-squad-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/chop-squad-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/chop-squad-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/chop-squad-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/chop-squad-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/chop-squad-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>frenitian-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/frenitian-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/frenitian-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>frenitian-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/frenitian-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/frenitian-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>frenitian-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/frenitian-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/frenitian-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>irradiator-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>irradiator-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>irradiator-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>irradiator-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/irradiator-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>obliquia-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/obliquia-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/obliquia-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>obliquia-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/obliquia-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/obliquia-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>polyzoot-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/polyzoot-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/polyzoot-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>polyzoot.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/polyzoot.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/polyzoot.rmf#modulez-queue\">Add to playlist</a></li><li><span>renegado-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/renegado-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/renegado-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>renegado-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/renegado-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/renegado-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>renegado-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/renegado-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/renegado-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>seethroo-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/seethroo-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/seethroo-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>seethroo-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/seethroo-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/seethroo-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>seethroo-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/seethroo-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/seethroo-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>the-future-is.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/the-future-is.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/the-future-is.rmf#modulez-queue\">Add to playlist</a></li><li><span>tripwire-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/tripwire-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/tripwire-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>tripwire-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/tripwire-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/tripwire-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>vampster.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/vampster.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/vampster.rmf#modulez-queue\">Add to playlist</a></li><li><span>windows-everywhere.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/windows-everywhere.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-underground/windows-everywhere.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-upbeat (72)</summary><ul><li><span>groovedeux-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-solo.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-solo.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-solo.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/groovedeux-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hardtek-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/hi-tech-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-groove03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-groove03.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/jetset-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/kraftytechy-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/man-o-war-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-full-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-full-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-full-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/popster-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-short01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-short01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-short01.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-short02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-short02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/schizo-trance-short02.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/synchotronic-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-upbeat/tropicalist-w-samples.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>UI (28)</summary><ul><li><span>UI-Click1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click10.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click10.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click10.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click11.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click11.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click11.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click12.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click12.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click12.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click13.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click13.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click13.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click14.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click14.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click14.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click15.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click15.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click15.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click16.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click16.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click16.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click17.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click17.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click17.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click18.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click18.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click18.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click2.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click3.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click4.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click4.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click4.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click5.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click5.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click5.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click6.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click6.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click6.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click7.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click7.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click7.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Click9.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click9.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Click9.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Load1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Load1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Load1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-MouseOver1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-MouseOver1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-MouseOver1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-MouseOverDrone1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-MouseOverDrone1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-MouseOverDrone1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Notification1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Notification1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Notification1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-OpenOrClose1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-OpenOrClose1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-OpenOrClose1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-OpenOrClose2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-OpenOrClose2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-OpenOrClose2.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-OpenOrClose3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-OpenOrClose3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-OpenOrClose3.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-Question.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Question.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-Question.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-SimpleClick1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-SimpleClick1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-SimpleClick1.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-SimpleClick2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-SimpleClick2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-SimpleClick2.rmf#modulez-queue\">Add to playlist</a></li><li><span>UI-SystemBeep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-SystemBeep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/UI/UI-SystemBeep.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV (3)</summary><ul><li><span>echotune1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/echotune1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/echotune1.rmf#modulez-queue\">Add to playlist</a></li><li><span>echotune2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/echotune2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/echotune2.rmf#modulez-queue\">Add to playlist</a></li><li><span>echotune3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/echotune3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/echotune3.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / ambient (2)</summary><ul><li><span>cozy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/ambient/cozy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/ambient/cozy.rmf#modulez-queue\">Add to playlist</a></li><li><span>precipice.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/ambient/precipice.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/ambient/precipice.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / classical (3)</summary><ul><li><span>chopin-ballade-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/classical/chopin-ballade-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/classical/chopin-ballade-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>mouret-rondeau.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/classical/mouret-rondeau.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/classical/mouret-rondeau.rmf#modulez-queue\">Add to playlist</a></li><li><span>nrk-bumblebee.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/classical/nrk-bumblebee.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/classical/nrk-bumblebee.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / mellow (2)</summary><ul><li><span>aqua-sky-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/mellow/aqua-sky-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/mellow/aqua-sky-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/mellow/chillin-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/mellow/chillin-full.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / moods (2)</summary><ul><li><span>creeping-fear.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/moods/creeping-fear.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/moods/creeping-fear.rmf#modulez-queue\">Add to playlist</a></li><li><span>loungy-sixties.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/moods/loungy-sixties.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/moods/loungy-sixties.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / sonic-icons (9)</summary><ul><li><span>bubble-memory.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/bubble-memory.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/bubble-memory.rmf#modulez-queue\">Add to playlist</a></li><li><span>chiclet-click.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/chiclet-click.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/chiclet-click.rmf#modulez-queue\">Add to playlist</a></li><li><span>click-warble.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/click-warble.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/click-warble.rmf#modulez-queue\">Add to playlist</a></li><li><span>euro-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/euro-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/euro-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>flasher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/flasher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/flasher.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/mechanix-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/mechanix-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>moon-glow.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/moon-glow.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/moon-glow.rmf#modulez-queue\">Add to playlist</a></li><li><span>soft-selection.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/soft-selection.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/soft-selection.rmf#modulez-queue\">Add to playlist</a></li><li><span>warbler.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/warbler.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/sonic-icons/warbler.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / stingers (3)</summary><ul><li><span>big-entrance.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/stingers/big-entrance.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/stingers/big-entrance.rmf#modulez-queue\">Add to playlist</a></li><li><span>number-one.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/stingers/number-one.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/stingers/number-one.rmf#modulez-queue\">Add to playlist</a></li><li><span>piano.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/stingers/piano.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/stingers/piano.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>rmf-best-of / upbeat (1)</summary><ul><li><span>tropicalist-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/upbeat/tropicalist-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/rmf-best-of/upbeat/tropicalist-full.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / ambient (10)</summary><ul><li><span>backwaters.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/backwaters.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/backwaters.rmf#modulez-queue\">Add to playlist</a></li><li><span>cozy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/cozy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/cozy.rmf#modulez-queue\">Add to playlist</a></li><li><span>moodrider-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/moodrider-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/moodrider-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>moodrider.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/moodrider.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/moodrider.rmf#modulez-queue\">Add to playlist</a></li><li><span>overmind.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/overmind.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/overmind.rmf#modulez-queue\">Add to playlist</a></li><li><span>pacifica.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/pacifica.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/pacifica.rmf#modulez-queue\">Add to playlist</a></li><li><span>precipice.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/precipice.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/precipice.rmf#modulez-queue\">Add to playlist</a></li><li><span>shibuya-ku.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/shibuya-ku.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/shibuya-ku.rmf#modulez-queue\">Add to playlist</a></li><li><span>travelling.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/travelling.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/travelling.rmf#modulez-queue\">Add to playlist</a></li><li><span>waitinggame.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/waitinggame.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/ambient/waitinggame.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / atmospheres (5)</summary><ul><li><span>komputordome.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/komputordome.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/komputordome.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-forest-alt1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/night-forest-alt1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/night-forest-alt1.rmf#modulez-queue\">Add to playlist</a></li><li><span>night-forest-alt3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/night-forest-alt3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/night-forest-alt3.rmf#modulez-queue\">Add to playlist</a></li><li><span>rainforest-alt1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/rainforest-alt1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/rainforest-alt1.rmf#modulez-queue\">Add to playlist</a></li><li><span>spacecraft.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/spacecraft.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/atmospheres/spacecraft.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / classical (12)</summary><ul><li><span>bach-prelude-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/bach-prelude-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/bach-prelude-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>brahms-rhapsody.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/brahms-rhapsody.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/brahms-rhapsody.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-ballade-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/chopin-ballade-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/chopin-ballade-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-ballade-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/chopin-ballade-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/chopin-ballade-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>chopin-nocturne.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/chopin-nocturne.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/chopin-nocturne.rmf#modulez-queue\">Add to playlist</a></li><li><span>flight_of_the_bumblebee.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/flight_of_the_bumblebee.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/flight_of_the_bumblebee.rmf#modulez-queue\">Add to playlist</a></li><li><span>lvb-ode-to-joy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/lvb-ode-to-joy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/lvb-ode-to-joy.rmf#modulez-queue\">Add to playlist</a></li><li><span>lvb-scherzo9th.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/lvb-scherzo9th.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/lvb-scherzo9th.rmf#modulez-queue\">Add to playlist</a></li><li><span>mm-promenade.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/mm-promenade.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/mm-promenade.rmf#modulez-queue\">Add to playlist</a></li><li><span>moonlight_sonata.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/moonlight_sonata.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/moonlight_sonata.rmf#modulez-queue\">Add to playlist</a></li><li><span>mouret-rondeau.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/mouret-rondeau.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/mouret-rondeau.rmf#modulez-queue\">Add to playlist</a></li><li><span>purcell-voluntary.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/purcell-voluntary.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/classical/purcell-voluntary.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / mellow (51)</summary><ul><li><span>aqua-sky-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>aqua-sky.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/aqua-sky.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-full-alt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/badinerie-full-alt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/badinerie-full-alt.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/badinerie-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/badinerie-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>badinerie.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/badinerie.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/badinerie.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>camelworld-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/camelworld-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>celestial.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/celestial.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>chillin.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/chillin.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>garden-of-time.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/garden-of-time.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>grinning-pound-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/grinning-pound-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/pastorale-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/pastorale-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/pastorale-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/pastorale-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>pastorale-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/pastorale-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/pastorale-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>smoothgroov-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/smoothgroov-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>sunlane-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/mellow/sunlane-short.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / moods (13)</summary><ul><li><span>affectionate.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/affectionate.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/affectionate.rmf#modulez-queue\">Add to playlist</a></li><li><span>anticipation.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/anticipation.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/anticipation.rmf#modulez-queue\">Add to playlist</a></li><li><span>anxiety-attack.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/anxiety-attack.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/anxiety-attack.rmf#modulez-queue\">Add to playlist</a></li><li><span>contemplate.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/contemplate.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/contemplate.rmf#modulez-queue\">Add to playlist</a></li><li><span>creeping-fear.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/creeping-fear.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/creeping-fear.rmf#modulez-queue\">Add to playlist</a></li><li><span>curious.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/curious.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/curious.rmf#modulez-queue\">Add to playlist</a></li><li><span>grandeur.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/grandeur.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/grandeur.rmf#modulez-queue\">Add to playlist</a></li><li><span>intrigue.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/intrigue.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/intrigue.rmf#modulez-queue\">Add to playlist</a></li><li><span>loungy-sixties.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/loungy-sixties.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/loungy-sixties.rmf#modulez-queue\">Add to playlist</a></li><li><span>mystical.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/mystical.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/mystical.rmf#modulez-queue\">Add to playlist</a></li><li><span>quietude.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/quietude.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/quietude.rmf#modulez-queue\">Add to playlist</a></li><li><span>reminisce.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/reminisce.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/reminisce.rmf#modulez-queue\">Add to playlist</a></li><li><span>sociable.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/sociable.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/moods/sociable.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / sonic-icons (86)</summary><ul><li><span>acid-sting.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/acid-sting.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/acid-sting.rmf#modulez-queue\">Add to playlist</a></li><li><span>alien-landscape.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/alien-landscape.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/alien-landscape.rmf#modulez-queue\">Add to playlist</a></li><li><span>applauncher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/applauncher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/applauncher.rmf#modulez-queue\">Add to playlist</a></li><li><span>asteroid-belt.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/asteroid-belt.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/asteroid-belt.rmf#modulez-queue\">Add to playlist</a></li><li><span>astral-matrix.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/astral-matrix.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/astral-matrix.rmf#modulez-queue\">Add to playlist</a></li><li><span>atomictea.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/atomictea.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/atomictea.rmf#modulez-queue\">Add to playlist</a></li><li><span>bellweather.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/bellweather.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/bellweather.rmf#modulez-queue\">Add to playlist</a></li><li><span>blue-blade.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/blue-blade.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/blue-blade.rmf#modulez-queue\">Add to playlist</a></li><li><span>bubble-memory.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/bubble-memory.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/bubble-memory.rmf#modulez-queue\">Add to playlist</a></li><li><span>buzz-by.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/buzz-by.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/buzz-by.rmf#modulez-queue\">Add to playlist</a></li><li><span>cascaderup.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/cascaderup.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/cascaderup.rmf#modulez-queue\">Add to playlist</a></li><li><span>celloaccent.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/celloaccent.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/celloaccent.rmf#modulez-queue\">Add to playlist</a></li><li><span>chiclet-click.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/chiclet-click.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/chiclet-click.rmf#modulez-queue\">Add to playlist</a></li><li><span>chirp-alert.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/chirp-alert.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/chirp-alert.rmf#modulez-queue\">Add to playlist</a></li><li><span>click-warble.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/click-warble.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/click-warble.rmf#modulez-queue\">Add to playlist</a></li><li><span>collision.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/collision.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/collision.rmf#modulez-queue\">Add to playlist</a></li><li><span>copper-moon.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/copper-moon.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/copper-moon.rmf#modulez-queue\">Add to playlist</a></li><li><span>cubic-fall.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/cubic-fall.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/cubic-fall.rmf#modulez-queue\">Add to playlist</a></li><li><span>descent.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/descent.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/descent.rmf#modulez-queue\">Add to playlist</a></li><li><span>doubleclicker.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/doubleclicker.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/doubleclicker.rmf#modulez-queue\">Add to playlist</a></li><li><span>elven-collision.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/elven-collision.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/elven-collision.rmf#modulez-queue\">Add to playlist</a></li><li><span>entrysnapper.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/entrysnapper.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/entrysnapper.rmf#modulez-queue\">Add to playlist</a></li><li><span>euro-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/euro-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/euro-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>falling-beep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/falling-beep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/falling-beep.rmf#modulez-queue\">Add to playlist</a></li><li><span>flasher.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/flasher.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/flasher.rmf#modulez-queue\">Add to playlist</a></li><li><span>flowchart.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/flowchart.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/flowchart.rmf#modulez-queue\">Add to playlist</a></li><li><span>fluteyopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/fluteyopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/fluteyopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>foscil.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/foscil.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/foscil.rmf#modulez-queue\">Add to playlist</a></li><li><span>friendlypad.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/friendlypad.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/friendlypad.rmf#modulez-queue\">Add to playlist</a></li><li><span>gravity.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/gravity.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/gravity.rmf#modulez-queue\">Add to playlist</a></li><li><span>green-world.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/green-world.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/green-world.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello-kitty.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hello-kitty.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hello-kitty.rmf#modulez-queue\">Add to playlist</a></li><li><span>hello-kitty2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hello-kitty2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hello-kitty2.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-popclick.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hi-popclick.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hi-popclick.rmf#modulez-queue\">Add to playlist</a></li><li><span>hornstabber.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hornstabber.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/hornstabber.rmf#modulez-queue\">Add to playlist</a></li><li><span>insectoid.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/insectoid.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/insectoid.rmf#modulez-queue\">Add to playlist</a></li><li><span>inside-out.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/inside-out.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/inside-out.rmf#modulez-queue\">Add to playlist</a></li><li><span>lo-popclick.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lo-popclick.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lo-popclick.rmf#modulez-queue\">Add to playlist</a></li><li><span>lowstaberbreathe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lowstaberbreathe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lowstaberbreathe.rmf#modulez-queue\">Add to playlist</a></li><li><span>lunar-landing.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lunar-landing.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lunar-landing.rmf#modulez-queue\">Add to playlist</a></li><li><span>lunar-orbit-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lunar-orbit-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lunar-orbit-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>lunar-orbit-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lunar-orbit-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lunar-orbit-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>lusherdrone.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lusherdrone.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lusherdrone.rmf#modulez-queue\">Add to playlist</a></li><li><span>lushopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lushopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/lushopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>marshimmer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/marshimmer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/marshimmer.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-2.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-2.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-2.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-3.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-3.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-3.rmf#modulez-queue\">Add to playlist</a></li><li><span>mechanix-4.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-4.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mechanix-4.rmf#modulez-queue\">Add to playlist</a></li><li><span>mellow-yellow.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mellow-yellow.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mellow-yellow.rmf#modulez-queue\">Add to playlist</a></li><li><span>metalfolderopen.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/metalfolderopen.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/metalfolderopen.rmf#modulez-queue\">Add to playlist</a></li><li><span>microbes.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/microbes.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/microbes.rmf#modulez-queue\">Add to playlist</a></li><li><span>mission-control.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mission-control.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/mission-control.rmf#modulez-queue\">Add to playlist</a></li><li><span>moon-glow.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/moon-glow.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/moon-glow.rmf#modulez-queue\">Add to playlist</a></li><li><span>moon-sprout.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/moon-sprout.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/moon-sprout.rmf#modulez-queue\">Add to playlist</a></li><li><span>moonrise.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/moonrise.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/moonrise.rmf#modulez-queue\">Add to playlist</a></li><li><span>nebula-1.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/nebula-1.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/nebula-1.rmf#modulez-queue\">Add to playlist</a></li><li><span>noodle-factory.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/noodle-factory.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/noodle-factory.rmf#modulez-queue\">Add to playlist</a></li><li><span>oil-fone.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/oil-fone.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/oil-fone.rmf#modulez-queue\">Add to playlist</a></li><li><span>orbital.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/orbital.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/orbital.rmf#modulez-queue\">Add to playlist</a></li><li><span>particle-spray.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/particle-spray.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/particle-spray.rmf#modulez-queue\">Add to playlist</a></li><li><span>phazer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/phazer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/phazer.rmf#modulez-queue\">Add to playlist</a></li><li><span>purple-sphere.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/purple-sphere.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/purple-sphere.rmf#modulez-queue\">Add to playlist</a></li><li><span>push-thru.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/push-thru.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/push-thru.rmf#modulez-queue\">Add to playlist</a></li><li><span>quazar.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/quazar.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/quazar.rmf#modulez-queue\">Add to playlist</a></li><li><span>raygun.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/raygun.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/raygun.rmf#modulez-queue\">Add to playlist</a></li><li><span>ring-cloud.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/ring-cloud.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/ring-cloud.rmf#modulez-queue\">Add to playlist</a></li><li><span>silver-sphere.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/silver-sphere.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/silver-sphere.rmf#modulez-queue\">Add to playlist</a></li><li><span>soft-insertion.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/soft-insertion.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/soft-insertion.rmf#modulez-queue\">Add to playlist</a></li><li><span>soft-selection.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/soft-selection.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/soft-selection.rmf#modulez-queue\">Add to playlist</a></li><li><span>solar-flare.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/solar-flare.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/solar-flare.rmf#modulez-queue\">Add to playlist</a></li><li><span>space-junk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/space-junk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/space-junk.rmf#modulez-queue\">Add to playlist</a></li><li><span>space-legs.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/space-legs.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/space-legs.rmf#modulez-queue\">Add to playlist</a></li><li><span>splunk.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/splunk.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/splunk.rmf#modulez-queue\">Add to playlist</a></li><li><span>square-beep.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/square-beep.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/square-beep.rmf#modulez-queue\">Add to playlist</a></li><li><span>success.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/success.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/success.rmf#modulez-queue\">Add to playlist</a></li><li><span>swish-42.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/swish-42.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/swish-42.rmf#modulez-queue\">Add to playlist</a></li><li><span>synthtoggler.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/synthtoggler.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/synthtoggler.rmf#modulez-queue\">Add to playlist</a></li><li><span>terraform.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/terraform.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/terraform.rmf#modulez-queue\">Add to playlist</a></li><li><span>tickermove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/tickermove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/tickermove.rmf#modulez-queue\">Add to playlist</a></li><li><span>tranquility-base.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/tranquility-base.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/tranquility-base.rmf#modulez-queue\">Add to playlist</a></li><li><span>venus-clave.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/venus-clave.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/venus-clave.rmf#modulez-queue\">Add to playlist</a></li><li><span>venus-probe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/venus-probe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/venus-probe.rmf#modulez-queue\">Add to playlist</a></li><li><span>warbler.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/warbler.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/warbler.rmf#modulez-queue\">Add to playlist</a></li><li><span>womperhit.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/womperhit.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/womperhit.rmf#modulez-queue\">Add to playlist</a></li><li><span>zoopover.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/zoopover.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/sonic-icons/zoopover.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / stingers (20)</summary><ul><li><span>ah-ha.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/ah-ha.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/ah-ha.rmf#modulez-queue\">Add to playlist</a></li><li><span>big-entrance.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/big-entrance.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/big-entrance.rmf#modulez-queue\">Add to playlist</a></li><li><span>cafe.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/cafe.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/cafe.rmf#modulez-queue\">Add to playlist</a></li><li><span>colossus.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/colossus.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/colossus.rmf#modulez-queue\">Add to playlist</a></li><li><span>corp-tag.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/corp-tag.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/corp-tag.rmf#modulez-queue\">Add to playlist</a></li><li><span>crickets-loop.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/crickets-loop.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/crickets-loop.rmf#modulez-queue\">Add to playlist</a></li><li><span>ethnik.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/ethnik.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/ethnik.rmf#modulez-queue\">Add to playlist</a></li><li><span>evening-star.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/evening-star.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/evening-star.rmf#modulez-queue\">Add to playlist</a></li><li><span>glimmer.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/glimmer.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/glimmer.rmf#modulez-queue\">Add to playlist</a></li><li><span>grab-em.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/grab-em.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/grab-em.rmf#modulez-queue\">Add to playlist</a></li><li><span>kule-guy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/kule-guy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/kule-guy.rmf#modulez-queue\">Add to playlist</a></li><li><span>monkey.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/monkey.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/monkey.rmf#modulez-queue\">Add to playlist</a></li><li><span>nature.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/nature.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/nature.rmf#modulez-queue\">Add to playlist</a></li><li><span>number-one.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/number-one.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/number-one.rmf#modulez-queue\">Add to playlist</a></li><li><span>ocean.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/ocean.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/ocean.rmf#modulez-queue\">Add to playlist</a></li><li><span>piano.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/piano.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/piano.rmf#modulez-queue\">Add to playlist</a></li><li><span>profile.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/profile.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/profile.rmf#modulez-queue\">Add to playlist</a></li><li><span>subtle.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/subtle.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/subtle.rmf#modulez-queue\">Add to playlist</a></li><li><span>swing-up.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/swing-up.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/swing-up.rmf#modulez-queue\">Add to playlist</a></li><li><span>techy.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/techy.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/stingers/techy.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / underground (10)</summary><ul><li><span>aerialize-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/aerialize-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/aerialize-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/bleulight-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/bleulight-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/bleulight-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/bleulight-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>bleulight.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/bleulight.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/bleulight.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/chop-squad-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/chop-squad-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>chop-squad-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/chop-squad-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/chop-squad-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>polyzoot.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/polyzoot.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/polyzoot.rmf#modulez-queue\">Add to playlist</a></li><li><span>seethroo-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/seethroo-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/seethroo-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>tripwire-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/tripwire-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/tripwire-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>windows-everywhere.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/windows-everywhere.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/underground/windows-everywhere.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"<details><summary>WebTV / upbeat (61)</summary><ul><li><span>groovedeux-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-solo.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-solo.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-solo.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux-w-samples.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-w-samples.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux-w-samples.rmf#modulez-queue\">Add to playlist</a></li><li><span>groovedeux.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/groovedeux.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>hardtek-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hardtek-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>hi-tech.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/hi-tech.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-groove02.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-groove03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-groove03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-groove03.rmf#modulez-queue\">Add to playlist</a></li><li><span>jetset-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/jetset-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>kraftytechy-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/kraftytechy-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>man-o-war-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/man-o-war-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>popster-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/popster-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-short01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-short01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-short01.rmf#modulez-queue\">Add to playlist</a></li><li><span>schizo-trance-short02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-short02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/schizo-trance-short02.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-flourish04.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish04.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-flourish04.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-groove.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-groove.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-groove.rmf#modulez-queue\">Add to playlist</a></li><li><span>synchotronic-short.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-short.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/synchotronic-short.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-flourish01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-flourish01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-flourish01.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-flourish02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-flourish02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-flourish02.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-flourish03.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-flourish03.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-flourish03.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-full.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-full.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-full.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-groove01.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-groove01.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-groove01.rmf#modulez-queue\">Add to playlist</a></li><li><span>tropicalist-groove02.rmf</span> <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-groove02.rmf\">Play</a> · <a href=\"https://www.soundmusicsys.com/content/RMF/WebTV/upbeat/tropicalist-groove02.rmf#modulez-queue\">Add to playlist</a></li></ul></details>"
"</main>"
"<script>"
"const search = document.querySelector('#search');"
"search.addEventListener('input', () => {"
"  const term = search.value.trim().toLowerCase();"
"  let any = false;"
"  for (const folder of document.querySelectorAll('details')) {"
"    const folderMatch = folder.querySelector('summary').textContent.toLowerCase().includes(term);"
"    let matches = false;"
"    for (const row of folder.querySelectorAll('li')) {"
"      const name = row.querySelector('span').textContent.toLowerCase();"
"      row.hidden = !(folderMatch || name.includes(term));"
"      if (!row.hidden) matches = true;"
"    }"
"    folder.hidden = !matches;"
"    folder.open = Boolean(term && matches);"
"    if (matches) any = true;"
"  }"
"  document.querySelector('#empty').hidden = any;"
"});"
"</script></html>";

#include "headspace_browser.h"

static void archive_selected(GtkComboBox *picker, gpointer data)
{
    const gchar *url = gtk_combo_box_get_active_id(picker);
    if (!url) return;
    if (g_str_equal(url, "https://www.cosomenterprise.com/webtv-music/")) {
        webkit_web_view_load_html(WEBKIT_WEB_VIEW(data), modulez_webtv_catalog, "https://www.cosomenterprise.com/webtv-music/");
        return;
    }
    if (g_str_equal(url, "https://www.soundmusicsys.com/content/RMF/")) {
        webkit_web_view_load_html(WEBKIT_WEB_VIEW(data), modulez_soundmusicsys_catalog, "https://www.soundmusicsys.com/content/RMF/");
        return;
    }
    if (g_str_equal(url, HS_BASE)) {
        hs_show_albums(WEBKIT_WEB_VIEW(data));
        return;
    }
    if (!g_str_equal(url, "modland")) {
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(data), url);
        return;
    }

    static const gchar formats[] =
        "<!doctype html><html lang='en'><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'>"
        "<title>Modland</title><style>"
        ":root{color-scheme:dark;background:#242424;color:#e6e6e6;font:1rem sans-serif}"
        "body{max-width:38rem;margin:2rem auto;padding:0 1rem}"
        "h1{font-size:1.5rem} ul{list-style:none;padding:0}"
        "li a{display:block;background:#303030;padding:.7rem 1rem;margin:.4rem 0;border-radius:.4rem}"
        "a{color:#91cfff}a:focus-visible{outline:2px solid currentColor}"
        "small{display:block;margin-top:.5rem;color:#ccc}</style>"
        "<main><h1>Modland</h1><p>Browse music by tracker format.</p><ul>"
        "<li><a href='Protracker/'>ProTracker (MOD)</a></li>"
        "<li><a href='Fasttracker%202/'>FastTracker 2 (XM)</a></li>"
        "<li><a href='Screamtracker%203/'>Scream Tracker 3 (S3M)</a></li>"
        "<li><a href='Impulsetracker/'>Impulse Tracker (IT)</a></li></ul>"
        "<a href='./'>Browse all formats</a>"
        "<small>The full archive includes formats Modulez Player may be unable to play.</small></main></html>";
    webkit_web_view_load_html(WEBKIT_WEB_VIEW(data), formats,
                              "https://ftp.modland.com/pub/modules/modulez-formats.html");
}

static gboolean archive_track_link(GUri *uri)
{
    if (!uri) return FALSE;
    const gchar *scheme = g_uri_get_scheme(uri);
    const gchar *host = g_uri_get_host(uri);
    if (!host || !scheme || (g_ascii_strcasecmp(scheme, "https") &&
                             g_ascii_strcasecmp(scheme, "http"))) return FALSE;
    const gchar *path = g_uri_get_path(uri);
    if (!g_ascii_strcasecmp(host, "amp.dascene.net")) return FALSE;
    if (modland_file_uri(uri) ||
        (!g_ascii_strcasecmp(host, "api.modarchive.org") && g_strcmp0(path, "/downloads.php") == 0))
        return TRUE;
    g_autofree gchar *track = url_audio_uri_name(uri, FALSE, TRUE);
    return track != NULL;
}

/* Preserve the browser's original response, including its suggested filename. */
static gboolean browser_destination(WebKitDownload *download, const gchar *suggested,
                                    gpointer data)
{
    UrlDownload *job = g_task_get_task_data(G_TASK(data));
    WebKitURIResponse *response = webkit_download_get_response(download);
    guint status = webkit_uri_response_get_status_code(response);
    if (status >= 400) {
        g_set_error(&job->browser_error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "Server returned HTTP %u.", status);
    } else if (webkit_uri_response_get_content_length(response) > URL_DOWNLOAD_LIMIT) {
        g_set_error_literal(&job->browser_error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Download exceeds the 64 MiB limit.");
    } else {
        job->browser_dir = g_dir_make_tmp("modulez-download-XXXXXX", &job->browser_error);
    }
    if (job->browser_dir) {
        job->browser_name = g_strdup(suggested);
        job->browser_file = g_build_filename(job->browser_dir, "track", NULL);
        g_autofree gchar *uri = g_filename_to_uri(job->browser_file, NULL, &job->browser_error);
        if (uri) {
            webkit_download_set_destination(download, uri);
            return TRUE;
        }
    }
    webkit_download_cancel(download);
    return TRUE;
}

static void browser_received(WebKitDownload *download, guint64 length, gpointer data)
{
    (void)length;
    UrlDownload *job = g_task_get_task_data(G_TASK(data));
    if (!job->browser_error && webkit_download_get_received_data_length(download) > URL_DOWNLOAD_LIMIT) {
        g_set_error_literal(&job->browser_error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Download exceeds the 64 MiB limit.");
        webkit_download_cancel(download);
    }
}

static void browser_failed(WebKitDownload *download, GError *error, gpointer data)
{
    (void)download;
    UrlDownload *job = g_task_get_task_data(G_TASK(data));
    if (!job->browser_error) job->browser_error = g_error_copy(error);
}

static void browser_finished(WebKitDownload *download, gpointer data)
{
    GTask *task = G_TASK(data);
    UrlDownload *job = g_task_get_task_data(task);
    g_signal_handlers_disconnect_by_data(job->cancel, download);
    if (job->browser_error)
        g_task_return_error(task, g_steal_pointer(&job->browser_error));
    else if (!job->browser_file)
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "No file was downloaded.");
    else
        g_task_run_in_thread(task, url_download_worker);
}

static void archive_download_started(WebKitWebContext *context, WebKitDownload *download,
                                     gpointer data)
{
    (void)context;
    (void)data;
    const gchar *uri = webkit_uri_request_get_uri(webkit_download_get_request(download));
    GTask *task = new_download_task(g_strdup(uri), FALSE);
    UrlDownload *job = g_task_get_task_data(task);
    g_object_set_data_full(G_OBJECT(download), "track-task", task, g_object_unref);
    g_signal_connect_swapped(job->cancel, "cancelled", G_CALLBACK(webkit_download_cancel), download);
    g_signal_connect(download, "decide-destination", G_CALLBACK(browser_destination), task);
    g_signal_connect(download, "received-data", G_CALLBACK(browser_received), task);
    g_signal_connect(download, "failed", G_CALLBACK(browser_failed), task);
    g_signal_connect(download, "finished", G_CALLBACK(browser_finished), task);
}

static gboolean archive_navigation(WebKitWebView *web, WebKitPolicyDecision *decision,
                                   WebKitPolicyDecisionType type, gpointer data)
{
    (void)web;
    (void)data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitResponsePolicyDecision *policy = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        if (!webkit_response_policy_decision_is_main_frame_main_resource(policy)) return FALSE;
        WebKitURIResponse *response = webkit_response_policy_decision_get_response(policy);
        g_autoptr(GUri) target = g_uri_parse(webkit_uri_response_get_uri(response),
                                            G_URI_FLAGS_ENCODED, NULL);
        const gchar *host = target ? g_uri_get_host(target) : NULL;
        const gchar *path = target ? g_uri_get_path(target) : NULL;
        const gchar *mime = webkit_uri_response_get_mime_type(response);
        guint status = webkit_uri_response_get_status_code(response);
        if (host && !g_ascii_strcasecmp(host, "amp.dascene.net") && path &&
            status >= 200 && status < 300 && mime &&
            (!g_ascii_strcasecmp(mime, "application/octet-stream") ||
             g_str_has_prefix(mime, "audio/") || g_str_has_suffix(mime, "gzip")) &&
            (g_str_has_prefix(path, "/module/") || g_str_has_prefix(path, "/modules/") ||
             !strcmp(path, "/downmod.php"))) {
            webkit_policy_decision_download(decision);
            return TRUE;
        }
        return FALSE;
    }
    WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(
        WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const gchar *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    const gchar *scheme = g_uri_peek_scheme(uri);
    if (webkit_navigation_action_get_navigation_type(action) == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED &&
        webkit_navigation_action_is_user_gesture(action)) {
        g_autoptr(GUri) target = g_uri_parse(uri, G_URI_FLAGS_ENCODED, NULL);
        if (g_str_has_prefix(uri, "modulez-headspace:")) {
            webkit_policy_decision_ignore(decision);
            if (!g_strcmp0(webkit_web_view_get_uri(web), HS_BASE))
                hs_activate(web, uri + strlen("modulez-headspace:"));
            return TRUE;
        }
        if (archive_track_link(target)) {
            webkit_policy_decision_ignore(decision);
            if ((!g_strcmp0(g_uri_get_host(target), "www.cosomenterprise.com") ||
                 !g_strcmp0(g_uri_get_host(target), "www.soundmusicsys.com")) &&
                !g_strcmp0(g_uri_get_fragment(target), "modulez-queue")) {
                start_url_download(g_uri_to_string_partial(target, G_URI_HIDE_FRAGMENT), TRUE);
            } else {
                start_url_download(g_strdup(uri), FALSE);
            }
            return TRUE;
        }
    }
    if (scheme && (!g_ascii_strcasecmp(scheme, "http") || !g_ascii_strcasecmp(scheme, "https")))
        return FALSE;
    webkit_policy_decision_ignore(decision);
    return TRUE;
}

static void build_archive_browser(GtkWidget *page, gpointer data)
{
    (void)data;
    g_signal_handlers_disconnect_by_func(page, build_archive_browser, NULL);
    WebKitWebContext *context = webkit_web_context_new_ephemeral();
    g_signal_connect(context, "download-started", G_CALLBACK(archive_download_started), NULL);
    GtkWidget *web = webkit_web_view_new_with_context(context);
    g_object_unref(context);
    /* Paint the empty view before starting the first navigation. */
    GdkRGBA background;
    gdk_rgba_parse(&background, "#242424");
    webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(web), &background);
    const gchar *modland_pages[] = { "https://ftp.modland.com/*", NULL };
    WebKitUserStyleSheet *sheet = webkit_user_style_sheet_new(
        ":root { color-scheme:dark !important; }"
        "html,body { background:#242424 !important; color:#e6e6e6 !important; }"
        "pre,table,thead,tbody,tr,th,td { background:transparent !important; color:inherit !important; }"
        "#list,th { border-color:#484848 !important; }"
        "#list th { background:#303030 !important; }"
        "#list tr:nth-child(even) { background:#292929 !important; }"
        "a:link { color:#91cfff !important; }"
        "a:visited { color:#c5b1db !important; }"
        "a:hover,a:focus { color:#fff !important; text-decoration:underline !important; }"
        "a:focus-visible { outline:2px solid #91cfff !important; }",
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_STYLE_LEVEL_USER,
        modland_pages, NULL);
    webkit_user_content_manager_add_style_sheet(
        webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(web)), sheet);
    webkit_user_style_sheet_unref(sheet);
    const gchar *archive_pages[] = {
        "https://modarchive.org/*", "https://www.modarchive.org/*", NULL
    };
    sheet = webkit_user_style_sheet_new(
        "html,body{color-scheme:dark;background:#232323!important;color:#dedede!important;"
        "margin:0!important;font:18px/1.5 sans-serif!important}"
        ".container,.supercontainer{box-sizing:border-box!important;width:100%!important;"
        "max-width:none!important;min-width:0!important;margin:0!important;"
        "padding:clamp(10px,2vw,32px)!important;background:#232323!important}"
        ".minibox,.minibox-minimised,.sub-header{display:none!important}"
        ".mainbg> .center:first-child{text-align:left!important;margin:0 0 .5rem!important}"
        ".mainbg> .center:first-child>a[href='index.php'] img{display:none!important}"
        ".mainbg> .center:first-child>a[href='index.php']::after{content:'The Mod Archive';"
        "font-size:1.4rem;font-weight:bold;color:#ededed}"
        ".mainbg :is(div,section,table,tr,th,td,p,ul,li,fieldset,pre){"
        "background-color:transparent!important;background-image:none!important;"
        "border-color:#505050!important;color:inherit!important}"
        ".mainbg :is(p,li,td,th,span,small,font,label,pre,a){font-size:1rem!important;"
        "line-height:1.5!important;color:inherit!important}"
        ".mainbg :is(h1,h2,h3,h4,b,strong){color:#eee!important}"
        ".mainbg h1{font-size:1.65rem!important}.mainbg h2{font-size:1.35rem!important}"
        ".mainbg h3{font-size:1.15rem!important}"
        ".mainbg :is(.bgmenu,.generic-box,.bgsegment2,th){background:#2d2d2d!important}"
        ".mainbg .home-page-welcome,.mainbg .paragraph{max-width:78ch!important}"
        ".mainbg img,.mainbg input,.mainbg textarea{max-width:100%!important}"
        ".mainbg a:link{color:#9dd3ef!important}.mainbg a:visited{color:#c9b4df!important}"
        ".mainbg a:focus-visible{outline:2px solid #9dd3ef!important;outline-offset:1px}"
        ".mainbg :is(input,button,select,textarea){background:#333!important;color:#eee!important;"
        "border:1px solid #646464!important;font:inherit!important;box-sizing:border-box!important}"
        "#treemenu1{display:flex;flex-wrap:wrap}#treemenu1>li{float:none!important}"
        "#treemenu1 a{background:#303030!important;width:auto!important;height:auto!important;"
        "white-space:nowrap!important;padding:.3em .75em!important}"
        "#treemenu1 a:hover,#treemenu1 a:focus{background:#434343!important}"
        "#treemenu1 ul li{float:none!important}#treemenu1 ul li ul{left:100%!important}"
        "#treemenu1 ul{width:max-content!important}"
        ".mainbg .treemenu{position:relative;z-index:2}",
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_STYLE_LEVEL_USER,
        archive_pages, NULL);
    webkit_user_content_manager_add_style_sheet(
        webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(web)), sheet);
    webkit_user_style_sheet_unref(sheet);
    const gchar *rmf_collection_pages[] = {
        "https://archive.org/details/headspace-rmf-collections*",
        "https://archive.org/download/headspace-rmf-collections/*",
        "https://www.cosomenterprise.com/webtv-music/*",
        NULL
    };
    sheet = webkit_user_style_sheet_new(
        ":root{color-scheme:dark!important;font-size:20px!important}"
        "html,body{background:#202124!important;color:white!important}"
        "body,body *{color:white!important;font-weight:700!important;"
        "text-shadow:none!important}"
        "body :is(main,article,section,header,footer,nav,aside,div,table,"
        "thead,tbody,tr,th,td,ul,ol,li,details,summary,pre){"
        "background-color:#202124!important;background-image:none!important}"
        "body :is(p,li,a,span,small,label,summary,td,th,pre,button,input,"
        "select,textarea){font-size:1rem!important;line-height:1.45!important}"
        "body :is(h1,h2,h3){line-height:1.2!important}"
        "body h1{font-size:1.65rem!important}body h2{font-size:1.4rem!important}"
        "body a[href]{text-decoration:underline!important}"
        "body :is(button,input,select,textarea,option){background:#303134!important;"
        "color:white!important;border-color:#858585!important}"
        "body ::placeholder{color:#ddd!important;opacity:1!important}"
        "body :focus-visible{outline:3px solid #9bd5ff!important;outline-offset:2px}",
        WEBKIT_USER_CONTENT_INJECT_TOP_FRAME, WEBKIT_USER_STYLE_LEVEL_USER,
        rmf_collection_pages, NULL);
    webkit_user_content_manager_add_style_sheet(
        webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(web)), sheet);
    webkit_user_style_sheet_unref(sheet);
    g_signal_connect(web, "decide-policy", G_CALLBACK(archive_navigation), NULL);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *back = gtk_button_new_from_icon_name("go-previous-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(back, "Back");
    g_signal_connect_swapped(back, "clicked", G_CALLBACK(webkit_web_view_go_back), web);
    gtk_box_pack_start(GTK_BOX(bar), back, FALSE, FALSE, 0);
    GtkWidget *picker = gtk_combo_box_text_new();
    GtkComboBoxText *sites = GTK_COMBO_BOX_TEXT(picker);
    gtk_combo_box_text_append(sites, "modland", "Modland");
    gtk_combo_box_text_append(sites, "https://modarchive.org/", "The Mod Archive");
    gtk_combo_box_text_append(sites, "https://amp.dascene.net/modules", "Amiga Music Preservation");
    gtk_combo_box_text_append(sites, "https://www.soundmusicsys.com/content/RMF/", "SoundMusicSys RMF");
    gtk_combo_box_text_append(sites, "https://archive.org/details/headspace-rmf-collections", "Headspace RMF Collections");
    gtk_combo_box_text_append(sites, "https://www.cosomenterprise.com/webtv-music/", "WebTV Music Preservation");
    load_archive_sites(sites);
    g_signal_connect(picker, "changed", G_CALLBACK(archive_selected), web);
    gtk_box_pack_start(GTK_BOX(bar), picker, FALSE, FALSE, 0);
    GtkWidget *add = gtk_button_new_with_label("Add site…");
    g_signal_connect(add, "clicked", G_CALLBACK(add_archive_site), picker);
    gtk_box_pack_start(GTK_BOX(bar), add, FALSE, FALSE, 0);
    GtkWidget *drop = gtk_button_new_with_label("Paste track URL…");
    gtk_drag_dest_unset(web);
    g_signal_connect(drop, "clicked", G_CALLBACK(on_open_url), GINT_TO_POINTER(TRUE));
    gtk_widget_set_tooltip_text(drop, "Add a track to the playlist");
    gtk_box_pack_start(GTK_BOX(bar), drop, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(page), bar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), gtk_label_new("Click a track download link to play it, or drag it onto the player to queue it."), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(page), web, TRUE, TRUE, 0);
    gtk_widget_set_tooltip_text(web, "Drag a track download link anywhere on the player to queue it");
    gtk_combo_box_set_active(GTK_COMBO_BOX(picker), 0);
    gtk_widget_show_all(page);
}

/* Keep the existing notebook pages and use a separate navigation list. */
typedef struct {
    GtkNotebook *notebook;
    GtkListBox *list;
    GtkWidget *toggle;
    GtkWidget *labels[20];
    guint label_count;
    gboolean syncing;
} ModulezSidebar;

static void sidebar_apply(ModulezSidebar *nav)
{
    for (guint i = 0; i < nav->label_count; ++i)
        gtk_widget_set_visible(nav->labels[i], !sidebar_collapsed);
    gtk_button_set_image(GTK_BUTTON(nav->toggle), gtk_image_new_from_icon_name(
        sidebar_collapsed ? "go-next-symbolic" : "go-previous-symbolic",
        GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(nav->toggle,
        sidebar_collapsed ? "Expand navigation" : "Collapse navigation");
}

static void sidebar_toggle(GtkButton *button, gpointer data)
{
    (void)button;
    ModulezSidebar *nav = data;
    sidebar_collapsed = !sidebar_collapsed;
    sidebar_apply(nav);
    save_preferences();
}

static void sidebar_selected(GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
    (void)list;
    ModulezSidebar *nav = data;
    if (!row || nav->syncing) return;
    int page = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "page-index")) - 1;
    if (page >= 0) gtk_notebook_set_current_page(nav->notebook, page);
}

/* The live canvas must use the viewport, not the notebook's tallest page. */
static void visualizer_page_switch(GtkNotebook *notebook, GtkWidget *page,
                                  guint index, gpointer data)
{
    (void)notebook; (void)index;
    GtkStack *stack = GTK_STACK(data);
    GtkWidget *placeholder = g_object_get_data(G_OBJECT(stack), "vis-placeholder");
    const gchar *name = "pages";

    if (page == g_object_get_data(G_OBJECT(stack), "player-placeholder"))
        name = "player";

    if (page == placeholder) name = "visualizer";
    if (page == g_object_get_data(G_OBJECT(stack), "archive-placeholder")) name = "archives";
    gtk_stack_set_visible_child_name(stack, name);
}

static void sidebar_page_changed(GtkNotebook *notebook, GtkWidget *page,
                                 guint index, gpointer data)
{
    (void)notebook; (void)page;
    ModulezSidebar *nav = data;
    GList *rows = gtk_container_get_children(GTK_CONTAINER(nav->list));
    nav->syncing = TRUE;
    for (GList *it = rows; it; it = it->next) {
        if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(it->data), "page-index")) == (int)index + 1) {
            gtk_list_box_select_row(nav->list, GTK_LIST_BOX_ROW(it->data));
            break;
        }
    }
    nav->syncing = FALSE;
    g_list_free(rows);
}

static ModulezSidebar *sidebar_create(GtkWidget *container, GtkNotebook *notebook)
{
    static const struct { const char *label, *icon; int page; } entries[] = {
        {"PLAYER", NULL, -1},
        {"Player", "audio-x-generic-symbolic", 0},
        {"Samples", "media-record-symbolic", 1},
        {"Patterns", "view-grid-symbolic", 2},
        {"DISCOVER", NULL, -1},
        {"Browse Music", "web-browser-symbolic", 11},
        {"Radio", "network-wireless-symbolic", 6},
        {"HVSC", "folder-music-symbolic", 5},
        {"IRC", "mail-message-new-symbolic", 7},
        {"TOOLS", NULL, -1},
        {"SoundFonts", "audio-x-generic-symbolic", 3},
        {"Equalizer", "preferences-system-symbolic", 4},
        {"Visualizer", "video-display-symbolic", 8},
        {"SYSTEM", NULL, -1},
        {"Preferences", "emblem-system-symbolic", 9},
        {"About", "help-about-symbolic", 10}
    };
    ModulezSidebar *nav = g_new0(ModulezSidebar, 1);
    nav->notebook = notebook;
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_name(panel, "modulez-sidebar-panel");
    gtk_container_set_border_width(GTK_CONTAINER(panel), 4);
    gtk_box_pack_start(GTK_BOX(container), panel, FALSE, FALSE, 0);
    g_object_set_data_full(G_OBJECT(panel), "modulez-navigation", nav, g_free);
    nav->toggle = gtk_button_new();
    gtk_box_pack_start(GTK_BOX(panel), nav->toggle, FALSE, FALSE, 0);
    g_signal_connect(nav->toggle, "clicked", G_CALLBACK(sidebar_toggle), nav);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_name(scroll, "modulez-sidebar-scroll");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 0);
    gtk_box_pack_start(GTK_BOX(panel), scroll, TRUE, TRUE, 0);
    nav->list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_widget_set_name(GTK_WIDGET(nav->list), "modulez-sidebar");
    gtk_list_box_set_selection_mode(nav->list, GTK_SELECTION_SINGLE);
    gtk_container_add(GTK_CONTAINER(scroll), GTK_WIDGET(nav->list));
    for (guint i = 0; i < G_N_ELEMENTS(entries); ++i) {
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(line), 4);
        gtk_container_add(GTK_CONTAINER(row), line);
        GtkWidget *label = gtk_label_new(entries[i].label);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        if (entries[i].page < 0) {
            gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
            gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
            gtk_style_context_add_class(gtk_widget_get_style_context(label), "dim-label");
            /* Hide the entire section heading when collapsed. */
            nav->labels[nav->label_count++] = row;
            gtk_widget_set_no_show_all(row, TRUE);
        } else {
            GtkWidget *image = gtk_image_new_from_icon_name(entries[i].icon, GTK_ICON_SIZE_MENU);
            gtk_box_pack_start(GTK_BOX(line), image, FALSE, FALSE, 0);
            g_object_set_data(G_OBJECT(row), "page-index", GINT_TO_POINTER(entries[i].page + 1));
            gtk_widget_set_tooltip_text(row, entries[i].label);
            nav->labels[nav->label_count++] = label;
            gtk_widget_set_no_show_all(label, TRUE);
        }
        gtk_box_pack_start(GTK_BOX(line), label, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(nav->list), row);
        gtk_widget_show_all(line);
        gtk_widget_show(label);
    }
    g_signal_connect(nav->list, "row-selected", G_CALLBACK(sidebar_selected), nav);
    g_signal_connect(notebook, "switch-page", G_CALLBACK(sidebar_page_changed), nav);
    return nav;
}

/* Install the titlebar before the toplevel is realized. Do not implement
 * custom dragging/resizing: GtkHeaderBar and GtkWindow already handle both. */
static void install_window_decorations(void)
{
    GdkScreen *screen = gtk_widget_get_screen(window);
    /* Non-composited X11 cannot display transparent rounded corners reliably.
     * Keep a native window frame in that case, without changing the saved choice. */
    if (!modern_window || !screen || !gdk_screen_is_composited(screen) ||
        !gdk_screen_get_rgba_visual(screen))
        return;

    GtkWidget *bar = gtk_header_bar_new();
    gtk_widget_set_name(window, "modulez-main-window");
    gtk_widget_set_name(bar, "modulez-window-titlebar");
    gtk_header_bar_set_title(GTK_HEADER_BAR(bar), "Modulez Player " MODULEZ_VERSION);
    gtk_header_bar_set_has_subtitle(GTK_HEADER_BAR(bar), FALSE);
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(bar), TRUE);
    gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(bar), ":minimize,maximize,close");
    gtk_window_set_titlebar(GTK_WINDOW(window), bar);
}

static void on_modern_window_changed(GtkToggleButton *button, gpointer data)
{
    (void)data;
    modern_window = gtk_toggle_button_get_active(button);
    save_preferences();
    set_status("Window style saved. Quit and reopen Modulez Player to apply.");
}


/* Community feedback: no telemetry or automatic submissions. */
static void on_feedback(GtkButton *button, gpointer data)
{
    (void)button;
    (void)data;

    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Modulez Player Feedback",
        GTK_WINDOW(window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Close", GTK_RESPONSE_CLOSE,
        "Email Feedback", 101,
        "Report Bug", 102,
        "Suggest Feature", 103,
        NULL);

    theme_dialog(dialog);
    gtk_window_set_resizable(GTK_WINDOW(dialog), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 520, -1);

    GtkWidget *content =
        gtk_dialog_get_content_area(GTK_DIALOG(dialog));

    gtk_container_set_border_width(GTK_CONTAINER(content), 18);
    gtk_box_set_spacing(GTK_BOX(content), 12);

    GtkWidget *heading =
        gtk_label_new("Help improve Modulez Player");

    gtk_label_set_markup(GTK_LABEL(heading),
        "<span size=\"large\" weight=\"bold\">"
        "Help improve Modulez Player</span>");

    gtk_box_pack_start(GTK_BOX(content),
        heading, FALSE, FALSE, 0);

    GtkWidget *message = gtk_label_new(
        "Have a suggestion, found a bug, or simply enjoy "
        "using Modulez Player?\n"
        "Your feedback is always welcome.");

    gtk_label_set_line_wrap(GTK_LABEL(message), TRUE);
    gtk_label_set_justify(GTK_LABEL(message), GTK_JUSTIFY_CENTER);

    gtk_box_pack_start(GTK_BOX(content),
        message, FALSE, FALSE, 0);

    GtkWidget *email =
        gtk_label_new("dasteelesoftware@gmail.com");

    gtk_label_set_selectable(GTK_LABEL(email), TRUE);

    gtk_box_pack_start(GTK_BOX(content),
        email, FALSE, FALSE, 0);

    GtkWidget *privacy = gtk_label_new(
        "Nothing is collected or sent automatically.");

    gtk_style_context_add_class(
        gtk_widget_get_style_context(privacy), "dim-label");

    gtk_box_pack_start(GTK_BOX(content),
        privacy, FALSE, FALSE, 0);

    gtk_dialog_set_default_response(
        GTK_DIALOG(dialog), GTK_RESPONSE_CLOSE);

    gtk_widget_show_all(dialog);

    gint response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);

    gchar *uri = NULL;

    if (response == 101) {
        gchar *subject = g_uri_escape_string(
            "[Modulez Player " MODULEZ_VERSION "] Feedback",
            NULL, FALSE);

        uri = g_strdup_printf(
            "mailto:dasteelesoftware@gmail.com?subject=%s",
            subject);

        g_free(subject);
    } else if (response == 102) {
        uri = g_strdup(
            "https://github.com/dasteele-ctrl/"
            "xmp-module-player/issues/new"
            "?title=Bug%20report%3A%20");
    } else if (response == 103) {
        uri = g_strdup(
            "https://github.com/dasteele-ctrl/"
            "xmp-module-player/issues/new"
            "?title=Feature%20request%3A%20");
    }

    if (uri) {
        GError *error = NULL;

        if (!gtk_show_uri_on_window(
                GTK_WINDOW(window), uri,
                GDK_CURRENT_TIME, &error)) {

            GtkWidget *warning = gtk_message_dialog_new(
                GTK_WINDOW(window),
                GTK_DIALOG_MODAL,
                GTK_MESSAGE_ERROR,
                GTK_BUTTONS_CLOSE,
                "Unable to open feedback link.");

            gtk_message_dialog_format_secondary_text(
                GTK_MESSAGE_DIALOG(warning), "%s",
                error ? error->message : "Unknown error");

            gtk_dialog_run(GTK_DIALOG(warning));
            gtk_widget_destroy(warning);

            g_clear_error(&error);
        }

        g_free(uri);
    }
}

static int create_player(void)
{
    /* Request a dark GTK fallback for controls the application does not
     * explicitly style (notably file-chooser internals and popup menus). */
    g_object_set(gtk_settings_get_default(),
                 "gtk-application-prefer-dark-theme", TRUE, NULL);

    xmp_eq_init(&equalizer);
    eq_load_settings();
    load_preferences();

    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        g_printerr("SDL audio initialization failed: %s\n", SDL_GetError());
        return 1;
    }

    ctx = xmp_create_context();
    if (!ctx) {
        g_printerr("Could not create libxmp context.\n");
        SDL_Quit();
        return 1;
    }

    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    want.callback = audio_callback;

    audio_device = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (!audio_device) {
        g_printerr("Could not open audio device: %s\n", SDL_GetError());
        xmp_free_context(ctx);
        SDL_Quit();
        return 1;
    }
    SDL_PauseAudioDevice(audio_device, 1);

    apply_style();

    char *saved_soundfont_file = get_soundfont_settings_file();
    if (g_file_get_contents(saved_soundfont_file, &selected_soundfont,
                            NULL, NULL)) {
        g_strstrip(selected_soundfont);
        if (!*selected_soundfont)
            g_clear_pointer(&selected_soundfont, g_free);
    }
    g_free(saved_soundfont_file);

    GdkPixbuf *app_icon = gdk_pixbuf_new_from_resource_at_scale(
        "/org/helllabs/xmp/icons/xmp.png", 192, 192, TRUE, NULL);

    window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    g_signal_connect(window, "key-press-event",
                     G_CALLBACK(on_visualizer_shortcut), NULL);
    gtk_window_set_title(GTK_WINDOW(window), "Modulez Player " MODULEZ_VERSION);
    install_window_decorations();

    /* Size the initial window to the monitor's usable area. GTK will not
     * honor a smaller default size if notebook pages request more space, so
     * the tall pages also use shorter minimum widgets on compact displays. */
    gint initial_width = 900;
    gint initial_height = 720;
    gboolean compact_ui = FALSE;
    GdkDisplay *display = gdk_display_get_default();
    GdkMonitor *monitor = display ? gdk_display_get_primary_monitor(display) : NULL;
    if (!monitor && display)
        monitor = gdk_display_get_monitor(display, 0);
    if (monitor) {
        GdkRectangle workarea;
        gdk_monitor_get_workarea(monitor, &workarea);
        compact_ui = workarea.height < 960;
        initial_width = MIN(initial_width, MAX(650, workarea.width - 48));
        initial_height = MIN(initial_height, MAX(480, workarea.height - 48));
    }

    enable_playlist_drops(window);
    if (app_icon)
        gtk_window_set_icon(GTK_WINDOW(window), app_icon);
    gtk_window_set_default_size(GTK_WINDOW(window), initial_width, initial_height);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    g_signal_connect(window, "delete-event", G_CALLBACK(on_window_delete), NULL);
    g_signal_connect(window, "destroy", G_CALLBACK(on_destroy), NULL);

    XmpTrayActions tray_actions = {
        .show = on_tray_show,
        .play_pause = on_tray_play_pause,
        .stop = on_tray_stop,
        .previous = on_tray_previous,
        .next = on_tray_next,
        .quit = on_tray_quit
    };
    tray_icon = xmp_tray_icon_new(app_icon, &tray_actions);

    GtkWidget *notebook = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(notebook), TRUE);
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(notebook), FALSE);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(notebook), FALSE);
    GtkWidget *shell = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(shell), compact_ui ? 8 : 12);
    gtk_container_add(GTK_CONTAINER(window), shell);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_name(header, "modulez-header");
    gtk_container_set_border_width(GTK_CONTAINER(header), 6);
    gtk_box_pack_start(GTK_BOX(shell), header, FALSE, FALSE, 0);
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(shell), body, TRUE, TRUE, 0);

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, compact_ui ? 8 : 12);
    gtk_container_set_border_width(GTK_CONTAINER(outer), compact_ui ? 4 : 8);

    GtkWidget *player_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, compact_ui ? 8 : 12);
    gtk_container_set_border_width(GTK_CONTAINER(player_page), compact_ui ? 4 : 8);
    gtk_box_pack_start(GTK_BOX(player_page), outer, TRUE, TRUE, 0);

    GtkWidget *presentation_row =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

    gtk_box_pack_start(GTK_BOX(header),
        presentation_row, FALSE, FALSE, 0);

    GtkWidget *presentation_left =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);

    gtk_box_pack_start(GTK_BOX(presentation_row),
        presentation_left, TRUE, TRUE, 0);

    GtkWidget *top =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

    gtk_box_pack_start(GTK_BOX(presentation_left),
        top, FALSE, FALSE, 0);

    GdkPixbuf *small_cover = app_icon
        ? gdk_pixbuf_scale_simple(app_icon, compact_ui ? 48 : 60,
                                  compact_ui ? 48 : 60, GDK_INTERP_BILINEAR)
        : NULL;
    GtkWidget *cover = app_icon
        ? gtk_image_new_from_pixbuf(small_cover ? small_cover : app_icon)
        : gtk_image_new();
    if (small_cover)
        g_object_unref(small_cover);
    gtk_widget_set_size_request(cover, compact_ui ? 48 : 60,
                               compact_ui ? 48 : 60);
    gtk_box_pack_start(GTK_BOX(top), cover, FALSE, FALSE, 0);

    GtkWidget *info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_pack_start(GTK_BOX(top), info, TRUE, TRUE, 0);

    title_label = gtk_label_new("No module loaded");
    gtk_label_set_xalign(GTK_LABEL(title_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(title_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(title_label), 32);
    gtk_widget_set_name(title_label, "module-title");
    gtk_style_context_add_class(gtk_widget_get_style_context(title_label),
                                "module-title");
    gtk_box_pack_start(GTK_BOX(info), title_label, FALSE, FALSE, 0);

    format_label = gtk_label_new("Open a music file to begin");
    gtk_label_set_xalign(GTK_LABEL(format_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(format_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(info), format_label, FALSE, FALSE, 0);

    channels_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(channels_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(channels_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(info), channels_label, FALSE, FALSE, 0);

    /* Unobtrusive feedback icon in the Now Playing header. */
    GtkWidget *feedback_button = gtk_button_new_from_icon_name(
        "mail-message-new-symbolic", GTK_ICON_SIZE_BUTTON);

    gtk_button_set_relief(
        GTK_BUTTON(feedback_button), GTK_RELIEF_NONE);

    gtk_widget_set_valign(feedback_button, GTK_ALIGN_START);

    gtk_widget_set_tooltip_text(feedback_button,
        "Send feedback or suggest a feature");

    atk_object_set_name(
        gtk_widget_get_accessible(feedback_button),
        "Send feedback");

    g_signal_connect(feedback_button, "clicked",
        G_CALLBACK(on_feedback), NULL);




    artwork_image = gtk_image_new();

    g_object_add_weak_pointer(
        G_OBJECT(artwork_image), (gpointer *)&artwork_image);

    gint artwork_display_size = compact_ui ? 144 : 180;

    gtk_widget_set_size_request(artwork_image,
        artwork_display_size, artwork_display_size);

    gtk_widget_set_valign(artwork_image, GTK_ALIGN_CENTER);

    g_object_set_data(G_OBJECT(artwork_image), "artwork-size",
        GINT_TO_POINTER(artwork_display_size));

    gtk_widget_set_tooltip_text(artwork_image, "Album artwork");

    artwork_frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    g_object_add_weak_pointer(
        G_OBJECT(artwork_frame), (gpointer *)&artwork_frame);

    gtk_widget_set_name(artwork_frame, "modulez-artwork-frame");

    gtk_container_set_border_width(
        GTK_CONTAINER(artwork_frame), 5);

    gtk_widget_set_valign(artwork_frame, GTK_ALIGN_CENTER);

    gtk_box_pack_start(GTK_BOX(artwork_frame),
        artwork_image, FALSE, FALSE, 0);

    gtk_widget_set_no_show_all(artwork_frame, TRUE);

    gtk_box_pack_end(GTK_BOX(presentation_row),
        artwork_frame, FALSE, FALSE, 0);

    gtk_widget_hide(artwork_frame);

    /* Spectrum beside the album artwork. */
    visualizer_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(visualizer_area, -1, compact_ui ? 44 : 52);
    gtk_widget_set_hexpand(visualizer_area, TRUE);
    g_signal_connect(visualizer_area, "draw",
                     G_CALLBACK(draw_visualizer), NULL);
    gtk_box_pack_start(GTK_BOX(presentation_left),
        visualizer_area, FALSE, FALSE, 0);

    gtk_widget_set_valign(presentation_left, GTK_ALIGN_CENTER);

    GtkWidget *file_controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(header), file_controls, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(file_controls),
        make_button("Open File", G_CALLBACK(on_open)), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(file_controls),
        make_button("Open URL", G_CALLBACK(on_open_url)), FALSE, FALSE, 0);
    remote_button = make_button("Pair remote", G_CALLBACK(remote_dialog));
    gtk_box_pack_start(GTK_BOX(file_controls), remote_button, FALSE, FALSE, 0);
    GtkWidget *file_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(file_spacer, 12, -1);
    gtk_box_pack_start(GTK_BOX(file_controls), file_spacer, FALSE, FALSE, 0);
    volume_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(volume_scale), TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(volume_scale), GTK_POS_RIGHT);
    gtk_widget_set_size_request(volume_scale, compact_ui ? 100 : 140, -1);
    gtk_range_set_value(GTK_RANGE(volume_scale), master_volume);
    g_signal_connect(volume_scale, "value-changed", G_CALLBACK(on_volume_changed), NULL);
    gtk_widget_set_tooltip_text(volume_scale, "Volume");
    gtk_box_pack_start(GTK_BOX(file_controls), player_mute_button_new(GTK_RANGE(volume_scale)), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(file_controls), volume_scale, TRUE, TRUE, 0);

    /* Feedback remains accessible without obstructing album artwork. */
    gtk_widget_set_valign(feedback_button, GTK_ALIGN_CENTER);

    gtk_box_pack_end(GTK_BOX(file_controls),
        feedback_button, FALSE, FALSE, 0);

    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_set_homogeneous(GTK_BOX(controls), TRUE);
    gtk_box_pack_start(GTK_BOX(header), controls, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(controls),
        make_button("|◀", G_CALLBACK(on_previous)), TRUE, TRUE, 0);

    play_button = gtk_button_new_with_label("▶  Play");
    g_signal_connect(play_button, "clicked", G_CALLBACK(on_play), NULL);
    gtk_box_pack_start(GTK_BOX(controls), play_button, TRUE, TRUE, 0);

    stop_button = make_button("■  Stop", G_CALLBACK(on_stop));
    gtk_widget_set_no_show_all(stop_button, TRUE);
    gtk_widget_show(stop_button);
    gtk_box_pack_start(GTK_BOX(controls), stop_button, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(controls),
        make_button("▶|", G_CALLBACK(on_next)), TRUE, TRUE, 0);

    gtk_box_pack_start(GTK_BOX(header),
        gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);

    /* Keep the search and toggle reachable when the track list is collapsed. */
    GtkWidget *playlist_controls =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(outer), playlist_controls,
                       FALSE, FALSE, 0);

    GtkWidget *playlist_heading = gtk_label_new("Playlist");
    gtk_widget_set_halign(playlist_heading, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(playlist_controls), playlist_heading,
                       FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(playlist_controls),
        make_button("Add Files", G_CALLBACK(on_playlist_add)),
        FALSE, FALSE, 0);

    GtkWidget *add_folder_button = gtk_button_new_from_icon_name(
        "folder-open-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(add_folder_button,
        "Add a folder and all subfolders to the playlist");
    g_signal_connect(add_folder_button, "clicked",
                     G_CALLBACK(on_playlist_add_folder), NULL);
    gtk_box_pack_start(GTK_BOX(playlist_controls), add_folder_button,
                       FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(playlist_controls),
        make_button("Load M3U", G_CALLBACK(on_playlist_load_m3u)),
        FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(playlist_controls),
        make_button("Save M3U", G_CALLBACK(on_playlist_save_m3u)),
        FALSE, FALSE, 0);
    GtkWidget *playlist_actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(outer), playlist_actions, FALSE, FALSE, 0);
    for (int direction = -1; direction <= 1; direction += 2) {
        const char *label = direction < 0 ? "Move up" : "Move down";
        GtkWidget *move = gtk_button_new_from_icon_name(
            direction < 0 ? "go-up-symbolic" : "go-down-symbolic", GTK_ICON_SIZE_BUTTON);
        gtk_widget_set_tooltip_text(move, label);
        atk_object_set_name(gtk_widget_get_accessible(move), label);
        g_signal_connect(move, "clicked", G_CALLBACK(move_playlist_selection),
                         GINT_TO_POINTER(direction));
        gtk_box_pack_start(GTK_BOX(playlist_actions), move, FALSE, FALSE, 0);
    }
    gtk_box_pack_start(GTK_BOX(playlist_actions),
        make_button("Remove", G_CALLBACK(on_playlist_remove)),
        FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(playlist_actions),
        make_button("Clear", G_CALLBACK(on_playlist_clear)),
        FALSE, FALSE, 0);

#ifdef ENABLE_WAV_EXPORT
    gtk_box_pack_start(GTK_BOX(playlist_actions),
        make_button("Export…", G_CALLBACK(on_batch_export)), FALSE, FALSE, 0);
#endif
    playlist_store = gtk_list_store_new(2, G_TYPE_STRING, G_TYPE_STRING);
    const gchar *queue_signals[] = {"row-inserted", "row-changed", "row-deleted", "rows-reordered"};
    for (guint i = 0; i < G_N_ELEMENTS(queue_signals); ++i)
        g_signal_connect_swapped(playlist_store, queue_signals[i], G_CALLBACK(remote_queue_changed), NULL);
    playlist_filter = GTK_TREE_MODEL_FILTER(
        gtk_tree_model_filter_new(GTK_TREE_MODEL(playlist_store), NULL));
    gtk_tree_model_filter_set_visible_func(playlist_filter, playlist_row_matches, NULL, NULL);
    playlist_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(playlist_filter));
    gtk_tree_selection_set_mode(gtk_tree_view_get_selection(GTK_TREE_VIEW(playlist_view)),
                                GTK_SELECTION_MULTIPLE);
    g_signal_connect(playlist_view, "button-press-event",
                     G_CALLBACK(on_playlist_button_press), NULL);
    g_object_unref(playlist_filter); /* The view now owns the model. */

    GtkWidget *search_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(playlist_actions), search_row, TRUE, TRUE, 0);
    GtkWidget *search_entry = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(search_entry), "Search playlist…");

    gtk_entry_set_width_chars(GTK_ENTRY(search_entry), 12);
    gtk_entry_set_max_width_chars(GTK_ENTRY(search_entry), 24);
    gtk_box_pack_start(GTK_BOX(search_row), search_entry, TRUE, TRUE, 0);
    g_signal_connect(search_entry, "search-changed", G_CALLBACK(on_playlist_search_changed), NULL);

    GtkWidget *show_patterns =
        gtk_check_button_new_with_label("Patterns & scopes");

    gtk_widget_set_tooltip_text(show_patterns,
        "Show pattern view and channel scopes");

    gtk_box_pack_end(GTK_BOX(playlist_controls),
        show_patterns, FALSE, FALSE, 0);
    gtk_widget_set_name(playlist_view, "playlist-view");
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(playlist_view), FALSE);

    gtk_tree_view_set_tooltip_column(GTK_TREE_VIEW(playlist_view), 1);

    GtkCellRenderer *playlist_marker = gtk_cell_renderer_text_new();

    gtk_cell_renderer_set_fixed_size(playlist_marker, 24, -1);

    g_object_set(playlist_marker, "xalign", 0.5f, NULL);

    GtkCellRenderer *playlist_renderer = gtk_cell_renderer_text_new();

    g_object_set(playlist_renderer,
        "ellipsize", PANGO_ELLIPSIZE_END, NULL);

    GtkTreeViewColumn *playlist_column = gtk_tree_view_column_new();

    gtk_tree_view_column_set_title(playlist_column, "Track");

    gtk_tree_view_column_set_sizing(
        playlist_column, GTK_TREE_VIEW_COLUMN_FIXED);

    gtk_tree_view_column_set_fixed_width(playlist_column, 160);

    gtk_tree_view_column_set_expand(playlist_column, TRUE);

    gtk_tree_view_column_pack_start(
        playlist_column, playlist_marker, FALSE);

    gtk_tree_view_column_pack_start(
        playlist_column, playlist_renderer, TRUE);

    gtk_tree_view_column_set_cell_data_func(
        playlist_column, playlist_marker,
        playlist_track_cell_data, GINT_TO_POINTER(1), NULL);

    gtk_tree_view_column_set_cell_data_func(
        playlist_column, playlist_renderer,
        playlist_track_cell_data, NULL, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(playlist_view),
                                playlist_column);

    g_signal_connect(playlist_view, "row-activated",
                     G_CALLBACK(on_playlist_activate), NULL);

    GtkWidget *playlist_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(playlist_scroll),
                                   GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(playlist_scroll, -1, compact_ui ? 96 : 140);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(playlist_scroll), GTK_SHADOW_IN);
    gtk_container_add(GTK_CONTAINER(playlist_scroll), playlist_view);
    GtkWidget *content_pane = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
    gtk_paned_set_wide_handle(GTK_PANED(content_pane), TRUE);
    gtk_paned_pack1(GTK_PANED(content_pane), playlist_scroll, TRUE, TRUE);
    gtk_box_pack_start(GTK_BOX(outer), content_pane, TRUE, TRUE, 0);

    seek_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 100);
    gtk_scale_set_draw_value(GTK_SCALE(seek_scale), FALSE);
    g_signal_connect(seek_scale, "value-changed", G_CALLBACK(on_seek), NULL);
    GtkWidget *pattern_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(pattern_scroll),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(pattern_scroll, -1, 60);

    pattern_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(pattern_area, 900, 270);
    g_signal_connect(pattern_area, "draw", G_CALLBACK(draw_pattern), NULL);
    gtk_container_add(GTK_CONTAINER(pattern_scroll), pattern_area);

    GtkWidget *pattern_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);

    GtkWidget *pattern_heading = gtk_label_new("Pattern View");
    gtk_widget_set_halign(pattern_heading, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(pattern_box), pattern_heading,
                   FALSE, FALSE, 0);

gtk_box_pack_start(GTK_BOX(pattern_box), pattern_scroll,
                   TRUE, TRUE, 0);

    /* Put pattern view and scopes together below the playlist. */
    GtkWidget *lower_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);

    gtk_box_pack_start(GTK_BOX(lower_box), pattern_box,
                       TRUE, TRUE, 0);

    GtkWidget *scope_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scope_scroll),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scope_scroll, -1, 60);

    scope_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(scope_area, 620, 180);
    g_signal_connect(scope_area, "draw", G_CALLBACK(draw_scopes), NULL);
    gtk_container_add(GTK_CONTAINER(scope_scroll), scope_area);

    gtk_box_pack_start(GTK_BOX(lower_box), scope_scroll,
                       TRUE, TRUE, 0);

    /* One divider: playlist above, pattern and scopes below. */
    gtk_paned_pack2(GTK_PANED(content_pane), lower_box, TRUE, TRUE);
    gtk_widget_show_all(lower_box);
    gtk_widget_set_no_show_all(lower_box, TRUE);
    g_object_bind_property(show_patterns, "active", lower_box, "visible", G_BINDING_SYNC_CREATE);
    gtk_paned_set_position(GTK_PANED(content_pane), compact_ui ? 150 : 230);

    GtkWidget *player_footer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_name(player_footer, "modulez-footer");
    gtk_container_set_border_width(GTK_CONTAINER(player_footer), 4);
    gtk_box_pack_start(GTK_BOX(shell), player_footer, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(player_footer), seek_scale, FALSE, FALSE, 0);

    time_label = gtk_label_new("00:00 / 00:00");
    gtk_label_set_xalign(GTK_LABEL(time_label), 1);
    gtk_box_pack_start(GTK_BOX(player_footer), time_label, FALSE, FALSE, 0);

    GtkWidget *separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_box_pack_start(GTK_BOX(player_footer), separator, FALSE, FALSE, 0);

    details_label = gtk_label_new(NULL);
    gtk_widget_set_no_show_all(details_label, TRUE);
    gtk_label_set_xalign(GTK_LABEL(details_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(details_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(player_footer), details_label, FALSE, FALSE, 0);

    status_label = gtk_label_new("Ready");
    gtk_label_set_xalign(GTK_LABEL(status_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(player_footer), status_label, FALSE, FALSE, 0);

    GtkWidget *player_placeholder =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    gtk_notebook_append_page(
        GTK_NOTEBOOK(notebook), player_placeholder,
        gtk_label_new("Player"));

    GtkWidget *samples_page =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_name(samples_page, "samples-page");
    gtk_container_set_border_width(GTK_CONTAINER(samples_page), 12);

    GtkWidget *samples_heading = gtk_label_new("Module Samples");
    gtk_widget_set_halign(samples_heading, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(samples_page), samples_heading,
                       FALSE, FALSE, 0);

    sample_list = gtk_list_box_new();
    gtk_widget_set_name(sample_list, "sample-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(sample_list),
                                    GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(sample_list), FALSE);
    g_signal_connect(sample_list, "row-activated",
        G_CALLBACK(on_sample_activated), NULL);
    g_signal_connect(sample_list, "row-selected",
        G_CALLBACK(on_sample_selected), NULL);

    GtkWidget *sample_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_name(sample_scroll, "sample-scroll");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sample_scroll),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(sample_scroll, -1, compact_ui ? 160 : 220);
    gtk_container_add(GTK_CONTAINER(sample_scroll), sample_list);
    gtk_box_pack_start(GTK_BOX(samples_page), sample_scroll,
                       TRUE, TRUE, 0);

    sample_details_label = gtk_label_new("Load a module to inspect its samples.");
    gtk_widget_set_name(sample_details_label, "sample-details");
    gtk_label_set_xalign(GTK_LABEL(sample_details_label), 0);
    gtk_label_set_line_wrap(GTK_LABEL(sample_details_label), TRUE);
    gtk_box_pack_start(GTK_BOX(samples_page), sample_details_label,
                       FALSE, FALSE, 0);

    sample_waveform_area = gtk_drawing_area_new();
    gtk_widget_set_name(sample_waveform_area, "sample-waveform");
    gtk_widget_set_size_request(sample_waveform_area, -1, compact_ui ? 90 : 120);
    gtk_widget_set_hexpand(sample_waveform_area, TRUE);
    g_signal_connect(sample_waveform_area, "draw",
        G_CALLBACK(on_sample_waveform_draw), NULL);
    gtk_box_pack_start(GTK_BOX(samples_page), sample_waveform_area,
                       FALSE, FALSE, 0);

    sample_preview_button = gtk_button_new_with_label("▶ Play Sample");
    gtk_widget_set_halign(sample_preview_button, GTK_ALIGN_START);
    gtk_widget_set_sensitive(sample_preview_button, FALSE);
    g_signal_connect(sample_preview_button, "clicked",
                     G_CALLBACK(on_sample_preview), NULL);
    gtk_box_pack_start(GTK_BOX(samples_page), sample_preview_button, FALSE, FALSE, 0);

    GtkWidget *comments_heading = gtk_label_new("Module Notes / Comments");
    gtk_widget_set_halign(comments_heading, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(samples_page), comments_heading,
                       FALSE, FALSE, 0);

    module_comments_view = gtk_text_view_new();
    gtk_widget_set_name(module_comments_view, "module-comments");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(module_comments_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(module_comments_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(module_comments_view),
                                GTK_WRAP_WORD_CHAR);

    GtkWidget *comments_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(comments_scroll),
                                   GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(comments_scroll, -1, compact_ui ? 100 : 140);
    gtk_container_add(GTK_CONTAINER(comments_scroll), module_comments_view);
    gtk_box_pack_start(GTK_BOX(samples_page), comments_scroll,
                       TRUE, TRUE, 0);

    gtk_notebook_append_page(
        GTK_NOTEBOOK(notebook), samples_page,
        compact_tab_label("Samples", "Module samples and notes"));

    /* MIDI SoundFont library: persistent paths, startup default, live switching. */
    pattern_browser = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(pattern_browser), 12);
    GtkWidget *pattern_controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(pattern_browser), pattern_controls, FALSE, FALSE, 0);
    pattern_prev = make_button("‹", G_CALLBACK(step_browser_pattern));
    gtk_widget_set_tooltip_text(pattern_prev, "Previous pattern");
    gtk_widget_set_sensitive(pattern_prev, FALSE);
    gtk_box_pack_start(GTK_BOX(pattern_controls), pattern_prev, FALSE, FALSE, 0);
    pattern_choice = gtk_combo_box_text_new();
    gtk_box_pack_start(GTK_BOX(pattern_controls), pattern_choice, FALSE, FALSE, 0);
    pattern_next = make_button("›", G_CALLBACK(step_browser_pattern));
    gtk_widget_set_tooltip_text(pattern_next, "Next pattern");
    gtk_widget_set_sensitive(pattern_next, FALSE);
    gtk_box_pack_start(GTK_BOX(pattern_controls), pattern_next, FALSE, FALSE, 0);
    pattern_play = make_button("▶ Play Pattern", G_CALLBACK(play_browser_pattern));
    gtk_widget_set_sensitive(pattern_play, FALSE);
    gtk_box_pack_start(GTK_BOX(pattern_controls), pattern_play, FALSE, FALSE, 0);
    GtkWidget *pattern_loop_button = gtk_check_button_new_with_label("Loop");
    g_signal_connect(pattern_loop_button, "toggled", G_CALLBACK(on_pattern_loop), NULL);
    gtk_box_pack_start(GTK_BOX(pattern_controls), pattern_loop_button, FALSE, FALSE, 0);
    pattern_scroll_view = gtk_scrolled_window_new(NULL, NULL);
    pattern_grid = gtk_drawing_area_new();
    gtk_container_add(GTK_CONTAINER(pattern_scroll_view), pattern_grid);
    gtk_box_pack_start(GTK_BOX(pattern_browser), pattern_scroll_view, TRUE, TRUE, 0);
    g_signal_connect(pattern_grid, "draw", G_CALLBACK(draw_pattern), NULL);
    g_signal_connect(pattern_choice, "changed", G_CALLBACK(pattern_selection_changed), NULL);
    g_signal_connect(pattern_browser, "map", G_CALLBACK(on_pattern_map), NULL);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), pattern_browser,
        compact_tab_label("Pattern", "Browse and preview module patterns"));

    GtkWidget *soundfont_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_container_set_border_width(GTK_CONTAINER(soundfont_page),
                                   compact_ui ? 14 : 24);

    GtkWidget *soundfont_heading = gtk_label_new("MIDI SoundFonts");
    gtk_widget_set_halign(soundfont_heading, GTK_ALIGN_START);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(soundfont_heading), "module-title");
    gtk_box_pack_start(GTK_BOX(soundfont_page), soundfont_heading,
                       FALSE, FALSE, 0);

    GtkWidget *soundfont_description = gtk_label_new(
        "MIDI files contain musical instructions, not recorded audio.\n"
        "Add SF2/SF3 files or scan a folder to build your personal library.\n"
        "Double-click a SoundFont to use it; set a startup default if desired.");
    gtk_label_set_xalign(GTK_LABEL(soundfont_description), 0);
    gtk_label_set_line_wrap(GTK_LABEL(soundfont_description), TRUE);
    gtk_box_pack_start(GTK_BOX(soundfont_page), soundfont_description,
                       FALSE, FALSE, 0);

    soundfont_store = gtk_list_store_new(SF_COLUMNS, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    load_soundfont_library();
    soundfont_view = gtk_tree_view_new_with_model(
        GTK_TREE_MODEL(soundfont_store));
    gtk_widget_set_name(soundfont_view, "soundfont-view");
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(soundfont_view), TRUE);
    const char *sf_headers[] = {"Name", "Format", "File location", "Status"};
    const int sf_fields[] = {SF_NAME, SF_FORMAT, SF_PATH, SF_STATE};
    for (guint i = 0; i < G_N_ELEMENTS(sf_fields); ++i) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
        g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
            sf_headers[i], renderer, "text", sf_fields[i], NULL);
        gtk_tree_view_column_set_resizable(column, TRUE);
        gtk_tree_view_column_set_expand(column, i == 2);
        gtk_tree_view_append_column(GTK_TREE_VIEW(soundfont_view), column);
    }
    g_signal_connect(soundfont_view, "row-activated",
                     G_CALLBACK(on_soundfont_row_activated), NULL);
    GtkWidget *sf_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sf_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(sf_scroll, -1, compact_ui ? 170 : 280);
    gtk_container_add(GTK_CONTAINER(sf_scroll), soundfont_view);
    gtk_box_pack_start(GTK_BOX(soundfont_page), sf_scroll, TRUE, TRUE, 0);

    GtkWidget *sf_library_buttons =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(soundfont_page), sf_library_buttons,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sf_library_buttons),
        make_button("Add Files…", G_CALLBACK(on_choose_soundfont)),
        FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sf_library_buttons),
        make_button("Scan Folder…", G_CALLBACK(on_import_soundfont_folder)),
        FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sf_library_buttons),
        make_button("Use Selected", G_CALLBACK(on_activate_soundfont)),
        FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sf_library_buttons),
        make_button("Set / Clear Default", G_CALLBACK(on_favorite_soundfont)),
        FALSE, FALSE, 0);

    GtkWidget *sf_more_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(soundfont_page), sf_more_buttons,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sf_more_buttons),
        make_button("Remove from Library", G_CALLBACK(on_remove_soundfont)),
        FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(sf_more_buttons),
        make_button("Use System SoundFont", G_CALLBACK(on_system_soundfont)),
        FALSE, FALSE, 0);

    soundfont_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(soundfont_label), 0);
    gtk_label_set_line_wrap(GTK_LABEL(soundfont_label), TRUE);
    gtk_label_set_selectable(GTK_LABEL(soundfont_label), TRUE);
    gtk_box_pack_start(GTK_BOX(soundfont_page), soundfont_label,
                       FALSE, FALSE, 0);
    update_soundfont_label();
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), soundfont_page,
                             compact_tab_label("SF2/SF3", "MIDI SoundFont library"));

    /* A built-in, tabbed EQ rather than a second floating window. */
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), eq_create_page(compact_ui),
                             gtk_label_new("Equalizer"));


    /* High Voltage SID Collection */
    GtkWidget *hvsc_page =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_container_set_border_width(GTK_CONTAINER(hvsc_page), 24);

    GtkWidget *hvsc_title =
        gtk_label_new("High Voltage SID Collection");
    gtk_widget_set_halign(hvsc_title, GTK_ALIGN_START);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(hvsc_title), "title");
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_title,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_description = gtk_label_new(
        "Download or manage the High Voltage SID Collection (HVSC),\n"
        "an extensive archive of Commodore 64 SID music.");
    gtk_label_set_xalign(GTK_LABEL(hvsc_description), 0);
    gtk_label_set_line_wrap(GTK_LABEL(hvsc_description), TRUE);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_description,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_folder_label =
        gtk_label_new("Collection folder:");
    gtk_widget_set_halign(hvsc_folder_label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_folder_label,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_folder = gtk_file_chooser_button_new(
        "Choose HVSC Collection Folder",
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_folder,
                       FALSE, FALSE, 0);

    char *hvsc_settings_file = get_hvsc_folder_file();
    char *saved_hvsc_folder = NULL;

    if (g_file_get_contents(hvsc_settings_file,
                            &saved_hvsc_folder, NULL, NULL)) {
        g_strstrip(saved_hvsc_folder);
        if (g_file_test(saved_hvsc_folder, G_FILE_TEST_IS_DIR))
            gtk_file_chooser_set_filename(
                GTK_FILE_CHOOSER(hvsc_folder), saved_hvsc_folder);
    }

    g_free(saved_hvsc_folder);
    g_free(hvsc_settings_file);

    g_signal_connect(hvsc_folder, "file-set",
                     G_CALLBACK(on_hvsc_folder_changed), NULL);



    /* Separate installation destination: never use the existing
       collection selector as the download destination. */
    GtkWidget *hvsc_install_label = gtk_label_new(
        "Install a new HVSC collection into:");
    gtk_widget_set_halign(hvsc_install_label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_install_label,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_install_folder =
        gtk_file_chooser_button_new(
            "Choose Installation Parent Folder",
            GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER);

    char *hvsc_default_parent =
        g_build_filename(g_get_home_dir(), "Music", NULL);

    if (g_file_test(hvsc_default_parent, G_FILE_TEST_IS_DIR))
        gtk_file_chooser_set_filename(
            GTK_FILE_CHOOSER(hvsc_install_folder),
            hvsc_default_parent);
    else
        gtk_file_chooser_set_filename(
            GTK_FILE_CHOOSER(hvsc_install_folder),
            g_get_home_dir());

    g_free(hvsc_default_parent);

    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_install_folder,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_install_hint = gtk_label_new(
        "A new HVSC folder will be created inside the selected directory.\n"
        "Existing files and collections will never be overwritten.");
    gtk_label_set_xalign(GTK_LABEL(hvsc_install_hint), 0);
    gtk_label_set_line_wrap(GTK_LABEL(hvsc_install_hint), TRUE);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_install_hint,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_buttons =
        gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_buttons,
                       FALSE, FALSE, 0);

    GtkWidget *hvsc_download =
        gtk_button_new_with_label("Download HVSC");
    gtk_box_pack_start(GTK_BOX(hvsc_buttons), hvsc_download,
                       FALSE, FALSE, 0);

    gtk_button_set_label(
        GTK_BUTTON(hvsc_download), "Check Installation Destination");

    g_signal_connect(
        hvsc_download, "clicked",
        G_CALLBACK(on_hvsc_check_destination),
        hvsc_install_folder);

    GtkWidget *hvsc_open_folder =
        gtk_button_new_with_label("Open HVSC Folder");
    gtk_box_pack_start(GTK_BOX(hvsc_buttons), hvsc_open_folder,
                       FALSE, FALSE, 0);

    g_signal_connect(hvsc_open_folder, "clicked",
                     G_CALLBACK(on_hvsc_open_folder), hvsc_folder);


    GtkWidget *hvsc_progress = gtk_progress_bar_new();

    GtkWidget *hvsc_waveform = gtk_drawing_area_new();
    hvsc_waveform_area = hvsc_waveform;
    gtk_widget_set_size_request(hvsc_waveform, -1, 76);

    g_object_set_data(G_OBJECT(hvsc_waveform),
                      "progress", hvsc_progress);

    g_signal_connect(hvsc_waveform, "draw",
                     G_CALLBACK(hvsc_waveform_draw), NULL);


    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_waveform,
                       FALSE, FALSE, 0);

    /* Retain the progress object as our numeric progress state,
       but hide its ordinary GTK visual representation. */
    gtk_widget_set_no_show_all(hvsc_progress, TRUE);
    gtk_widget_hide(hvsc_progress);

    GtkWidget *hvsc_status =
        gtk_label_new("Ready to download or select an existing collection.");
    gtk_label_set_xalign(GTK_LABEL(hvsc_status), 0);
    gtk_box_pack_start(GTK_BOX(hvsc_page), hvsc_status,
                       FALSE, FALSE, 0);
    GtkWidget *hvsc_auto_button =
        gtk_button_new_with_label("Download & Install HVSC");

    gtk_box_pack_start(GTK_BOX(hvsc_buttons),
                       hvsc_auto_button, FALSE, FALSE, 0);

    HvscUI *hvsc_ui = g_new0(HvscUI, 1);
    hvsc_ui->button = hvsc_auto_button;
    hvsc_ui->progress = hvsc_progress;
    hvsc_ui->waveform = hvsc_waveform;
    hvsc_ui->status = hvsc_status;
    hvsc_ui->collection_folder = hvsc_folder;

    GtkWidget **hvsc_data = g_new0(GtkWidget *, 2);
    hvsc_data[0] = hvsc_install_folder;
    hvsc_data[1] = (GtkWidget *)hvsc_ui;

    g_signal_connect(hvsc_auto_button, "clicked",
                     G_CALLBACK(on_hvsc_download_clicked),
                     hvsc_data);


    gtk_notebook_append_page(
        GTK_NOTEBOOK(notebook), hvsc_page,
        gtk_label_new("HVSC"));

    /* Searchable station directory; use the existing themed GTK widgets. */
    GtkWidget *radio_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(radio_page), 12);
    GtkWidget *radio_heading = gtk_label_new("Internet Radio");
    gtk_style_context_add_class(gtk_widget_get_style_context(radio_heading), "module-title");
    gtk_box_pack_start(GTK_BOX(radio_page), radio_heading, FALSE, FALSE, 0);
    GtkWidget *radio_category = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(radio_category), "Demoscene / Retro");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(radio_category), "World Radio");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(radio_category), "Favorites");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(radio_category), "Custom Stations");
    gtk_combo_box_set_active(GTK_COMBO_BOX(radio_category), 0);
    gtk_box_pack_start(GTK_BOX(radio_page), radio_category, FALSE, FALSE, 0);
    GtkWidget *radio_categories = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(radio_categories), FALSE);
    gtk_box_pack_start(GTK_BOX(radio_page), radio_categories, TRUE, TRUE, 0);
    GtkWidget *radio_retro = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_stack_add_named(GTK_STACK(radio_categories), radio_retro, "retro");
    GtkWidget *radio_world = world_radio_page();
    gtk_stack_add_named(GTK_STACK(radio_categories), radio_world, "world");
    gtk_stack_add_named(GTK_STACK(radio_categories), saved_radio_page(0), "favorites");
    gtk_stack_add_named(GTK_STACK(radio_categories), saved_radio_page(1), "custom");
    saved_load();
    gtk_stack_set_visible_child_name(GTK_STACK(radio_categories), "retro");
    g_signal_connect(radio_category, "changed", G_CALLBACK(on_radio_category_changed), radio_categories);
    GtkWidget *radio_search = gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(radio_search), "Search stations, genres or formats…");
    gtk_box_pack_start(GTK_BOX(radio_retro), radio_search, FALSE, FALSE, 0);
    radio_store = gtk_list_store_new(RADIO_COLS, G_TYPE_UINT, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
    for (guint i = 0; i < G_N_ELEMENTS(radio_stations); ++i) {
        GtkTreeIter iter;
        gtk_list_store_append(radio_store, &iter);
        gtk_list_store_set(radio_store, &iter, RADIO_ID, i,
            RADIO_NAME, radio_stations[i].name, RADIO_GENRE, radio_stations[i].genre,
            RADIO_QUALITY, radio_stations[i].quality, RADIO_STATE, "", -1);
    }
    radio_filter = GTK_TREE_MODEL_FILTER(gtk_tree_model_filter_new(GTK_TREE_MODEL(radio_store), NULL));
    gtk_tree_model_filter_set_visible_func(radio_filter, radio_visible, NULL, NULL);
    radio_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(radio_filter));
    gtk_widget_set_name(radio_view, "radio-view");
    const char *radio_columns[] = {"Station", "Genre", "Quality", "Status"};
    for (guint i = 0; i < G_N_ELEMENTS(radio_columns); ++i) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
        g_object_set(renderer, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
            radio_columns[i], renderer, "text", RADIO_NAME + i, NULL);
        gtk_tree_view_column_set_resizable(column, TRUE);
        gtk_tree_view_column_set_min_width(column, 65);
        gtk_tree_view_column_set_expand(column, i < 2);
        gtk_tree_view_append_column(GTK_TREE_VIEW(radio_view), column);
    }
    GtkWidget *radio_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(radio_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(radio_scroll, -1, 120);
    gtk_container_add(GTK_CONTAINER(radio_scroll), radio_view);
    gtk_box_pack_start(GTK_BOX(radio_retro), radio_scroll, TRUE, TRUE, 0);
    GtkWidget *radio_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    radio_play_button = make_button("▶ Play Station", G_CALLBACK(on_radio_play));
    gtk_box_pack_start(GTK_BOX(radio_buttons), radio_play_button, FALSE, FALSE, 0);
    radio_website = gtk_link_button_new_with_label(radio_stations[0].website, "Station website");
    gtk_box_pack_start(GTK_BOX(radio_buttons), radio_website, FALSE, FALSE, 0);
    GtkWidget *retro_favorite = gtk_button_new_with_label("★ Favorite");
    gtk_box_pack_start(GTK_BOX(radio_buttons), retro_favorite, FALSE, FALSE, 0);
    g_signal_connect(retro_favorite, "clicked", G_CALLBACK(on_save_favorite), GINT_TO_POINTER(0));
    gtk_box_pack_start(GTK_BOX(radio_retro), radio_buttons, FALSE, FALSE, 0);
#ifdef ENABLE_WAV_EXPORT
    GtkWidget *radio_transport = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(radio_page), radio_transport, FALSE, FALSE, 0);
    record_button = make_button("Record WAV…", G_CALLBACK(on_record_radio));
    gtk_widget_set_sensitive(record_button, FALSE);
    gtk_box_pack_start(GTK_BOX(radio_transport), record_button, FALSE, FALSE, 0);
    record_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(record_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_box_pack_start(GTK_BOX(radio_transport), record_label, FALSE, TRUE, 0);
#endif
    radio_status_label = gtk_label_new("Stopped");
    radio_title_label = gtk_label_new("—");
    gtk_label_set_ellipsize(GTK_LABEL(radio_status_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_ellipsize(GTK_LABEL(radio_title_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_selectable(GTK_LABEL(radio_title_label), TRUE);
    gtk_box_pack_start(GTK_BOX(radio_page), radio_status_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(radio_page), radio_title_label, FALSE, FALSE, 0);
    GtkTreeSelection *radio_selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(radio_view));
    g_signal_connect(radio_selection, "changed", G_CALLBACK(on_radio_selection), NULL);
    g_signal_connect(radio_view, "row-activated", G_CALLBACK(on_radio_activated), NULL);
    g_signal_connect(radio_search, "changed", G_CALLBACK(on_radio_search), NULL);
    GtkTreePath *first_station = gtk_tree_path_new_first();
    gtk_tree_selection_select_path(radio_selection, first_station);
    gtk_tree_path_free(first_station);
    on_radio_selection(radio_selection, NULL);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), radio_page,
        compact_tab_label("Radio", "Live retro and worldwide radio streaming"));

    /* Classic IRC chat, using the same GTK notebook and dark theme. */
    xmp_irc_add_notebook_page(GTK_NOTEBOOK(notebook));

    modulez_visualizer_set_track_navigation(playlist_skip_track);
    GtkWidget *vis_page = modulez_visualizer_page_new();
    GtkWidget *vis_placeholder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook),
        vis_placeholder,
        compact_tab_label("Vis", "Wavescope visualization and projectM / MilkDrop"));

    /* General preferences. A missing preferences file defaults to hiding
     * the window on close, provided the desktop has a usable system tray. */
    GtkWidget *preferences_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_container_set_border_width(GTK_CONTAINER(preferences_page),
                                   compact_ui ? 14 : 24);

    GtkWidget *preferences_heading = gtk_label_new("General Preferences");
    gtk_widget_set_halign(preferences_heading, GTK_ALIGN_START);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(preferences_heading), "module-title");
    gtk_box_pack_start(GTK_BOX(preferences_page), preferences_heading,
                       FALSE, FALSE, 0);

    GtkWidget *minimize_check = gtk_check_button_new_with_label(
        "Minimize to tray when closing Modulez Player");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(minimize_check),
                                 minimize_to_tray);
    g_signal_connect(minimize_check, "toggled",
                     G_CALLBACK(on_minimize_to_tray_changed), NULL);
    gtk_box_pack_start(GTK_BOX(preferences_page), minimize_check,
                       FALSE, FALSE, 0);

    GtkWidget *tray_hint = gtk_label_new(
        "When enabled, the window's close button hides Modulez Player in the system "
        "tray while music keeps playing. Click the tray icon to reopen "
        "the player, or choose Quit Modulez Player in its menu to exit completely.\n\n"
        "If your desktop has no working system tray, closing Modulez Player exits "
        "normally instead.");
    gtk_label_set_line_wrap(GTK_LABEL(tray_hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(tray_hint), 0);
    gtk_widget_set_size_request(tray_hint, 300, -1);
    gtk_box_pack_start(GTK_BOX(preferences_page), tray_hint,
                       FALSE, FALSE, 0);

    GtkWidget *modern_check = gtk_check_button_new_with_label(
        "Use modern rounded window (requires restart)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(modern_check), modern_window);
    g_signal_connect(modern_check, "toggled",
                     G_CALLBACK(on_modern_window_changed), NULL);
    gtk_box_pack_start(GTK_BOX(preferences_page), modern_check, FALSE, FALSE, 0);
    GtkWidget *modern_hint = gtk_label_new(
        "Uncheck for the native desktop frame. Quit from the tray if necessary, "
        "then reopen the player. The native frame is also used when desktop "
        "compositing is unavailable.");
    gtk_label_set_line_wrap(GTK_LABEL(modern_hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(modern_hint), 0);
    gtk_box_pack_start(GTK_BOX(preferences_page), modern_hint, FALSE, FALSE, 0);

    GtkWidget *appearance_heading = gtk_label_new("Colors & Appearance");
    gtk_widget_set_halign(appearance_heading, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(appearance_heading),
                                "module-title");
    gtk_box_pack_start(GTK_BOX(preferences_page), appearance_heading,
                       FALSE, FALSE, 8);

    GtkWidget *theme_hue_label = gtk_label_new("Background Color");
    gtk_label_set_xalign(GTK_LABEL(theme_hue_label), 0);
    gtk_box_pack_start(GTK_BOX(preferences_page), theme_hue_label, FALSE, FALSE, 0);
    theme_hue_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 360, 1);
    gtk_scale_set_draw_value(GTK_SCALE(theme_hue_scale), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(theme_hue_scale),
                                "rainbow-hue");
    gtk_widget_set_size_request(theme_hue_scale, 320, -1);
    gtk_range_set_value(GTK_RANGE(theme_hue_scale), theme_hue);
    g_signal_connect(theme_hue_scale, "value-changed",
                     G_CALLBACK(on_theme_hue_changed), NULL);
    gtk_box_pack_start(GTK_BOX(preferences_page), theme_hue_scale, FALSE, FALSE, 0);

    GtkWidget *accent_hue_label = gtk_label_new("Highlight Color");
    gtk_label_set_xalign(GTK_LABEL(accent_hue_label), 0);
    gtk_box_pack_start(GTK_BOX(preferences_page), accent_hue_label, FALSE, FALSE, 0);
    accent_hue_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 360, 1);
    gtk_scale_set_draw_value(GTK_SCALE(accent_hue_scale), FALSE);
    gtk_style_context_add_class(gtk_widget_get_style_context(accent_hue_scale),
                                "rainbow-hue");
    gtk_widget_set_size_request(accent_hue_scale, 320, -1);
    gtk_range_set_value(GTK_RANGE(accent_hue_scale), accent_hue);
    g_signal_connect(accent_hue_scale, "value-changed",
                     G_CALLBACK(on_accent_hue_changed), NULL);
    gtk_box_pack_start(GTK_BOX(preferences_page), accent_hue_scale, FALSE, FALSE, 0);

    GtkWidget *brightness_label = gtk_label_new("Brightness");
    gtk_label_set_xalign(GTK_LABEL(brightness_label), 0);
    gtk_box_pack_start(GTK_BOX(preferences_page), brightness_label, FALSE, FALSE, 0);
    brightness_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(brightness_scale), FALSE);
    gtk_widget_set_size_request(brightness_scale, 320, -1);
    gtk_range_set_value(GTK_RANGE(brightness_scale), theme_brightness);
    g_signal_connect(brightness_scale, "value-changed",
                     G_CALLBACK(on_brightness_changed), NULL);
    gtk_box_pack_start(GTK_BOX(preferences_page), brightness_scale, FALSE, FALSE, 0);
    GtkWidget *brightness_ends = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(brightness_ends), gtk_label_new("Darker"), FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(brightness_ends), gtk_label_new("Brighter"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(preferences_page), brightness_ends, FALSE, FALSE, 0);

    GtkWidget *reset_charcoal = gtk_button_new_with_label("Restore Original Colors");
    g_signal_connect(reset_charcoal, "clicked", G_CALLBACK(on_reset_charcoal), NULL);
    gtk_widget_set_halign(reset_charcoal, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(preferences_page), reset_charcoal, FALSE, FALSE, 0);

    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), preferences_page,
                             compact_tab_label("Prefs", "General preferences"));

    /* About page */
    GtkWidget *about_page =
        gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_name(about_page, "about-page");
    gtk_container_set_border_width(GTK_CONTAINER(about_page), 10);
    gtk_widget_set_halign(about_page, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(about_page, GTK_ALIGN_CENTER);

    GdkPixbuf *about_small_icon = app_icon ?
        gdk_pixbuf_scale_simple(app_icon, 48, 48, GDK_INTERP_BILINEAR) : NULL;
    GtkWidget *about_icon = about_small_icon ?
        gtk_image_new_from_pixbuf(about_small_icon) : gtk_image_new();
    if (about_small_icon) g_object_unref(about_small_icon);
    gtk_widget_set_size_request(about_icon, 48, 48);
    gtk_box_pack_start(GTK_BOX(about_page), modulez_about_tribute_wrap_themed(about_icon, theme_dialog),
                       FALSE, FALSE, 0);

    GtkWidget *about_title = gtk_label_new("Modulez Player " MODULEZ_VERSION);
    gtk_widget_set_name(about_title, "about-title");
    GtkWidget *version_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_halign(version_row, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(version_row), about_title, FALSE, FALSE, 0);
    GtkWidget *updates = gtk_label_new(NULL);
    gtk_label_set_text(GTK_LABEL(updates), "Android remote preview");
    g_signal_connect(updates, "activate-link", G_CALLBACK(about_update_link), NULL);
    gtk_box_pack_start(GTK_BOX(version_row), updates, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(about_page), version_row, FALSE, FALSE, 0);

    GtkWidget *about_description = gtk_label_new(
        "A native Linux music player built with GTK3 and SDL2.\n"
        "Formerly XMP Module Player.\n"
        "Tracker modules powered by libxmp\n"
        "Additional Amiga formats powered by UADE\n"
        "libxmp takes priority for shared formats\n"
        "UADE playback seeking\n"
        "Commodore 64 SID music powered by libsidplayfp\n"
        "Beatnik RMF playback powered by NeoBAE\n"
        "Chiptune playback powered by ZXTune\n"
        "AdLib music powered by AdPlug\n"
        "Digital audio powered by FFmpeg\n"
        "MIDI powered by FluidSynth with a SoundFont library\n"
        "Built-in 10-band equalizer with presets and live spectrum\n"
        "MP3, WAV, M4A/AAC, Ogg Vorbis, Opus, FLAC and more\n"
        "WAV export and five-format playlist batch conversion\n"
        "Wavescope: 34 visualization modes (Signal Ridge Labs, MIT)\n"
        "MilkDrop presets rendered by projectM (LGPL-2.1)\n"
        "Fullscreen visualizers with playback and preset controls\n"
        "Customizable charcoal theme with rainbow color sliders\n"
        "Adjustable theme brightness and dual-color spectrum\n"
        "Vis tab with direct audio and saved preset importing\n"
        "Built-in IRC chat\n"
        "System tray playback controls\n"
        "Recursive music-folder importing\n"
        "Playlist repeat: Off, All, or One via right-click\n"
        "High Voltage SID Collection (HVSC) browsing\n"
        "and integrated collection downloader.");
    gtk_widget_set_name(about_description, "about-description");
    gtk_label_set_line_wrap(GTK_LABEL(about_description), TRUE);
    gtk_label_set_justify(GTK_LABEL(about_description), GTK_JUSTIFY_CENTER);
    gtk_widget_set_size_request(about_description, 420, -1);
    gtk_box_pack_start(GTK_BOX(about_page), about_description,
                       FALSE, FALSE, 0);

    GtkWidget *about_wavescope = gtk_link_button_new_with_label(
        "https://github.com/jasonulbright/wavescope",
        "Wavescope — Signal Ridge Labs (MIT)");
    gtk_box_pack_start(GTK_BOX(about_page), about_wavescope, FALSE, FALSE, 0);
    GtkWidget *about_projectm = gtk_link_button_new_with_label(
        "https://github.com/projectM-visualizer/projectm",
        "projectM / MilkDrop rendering (LGPL-2.1)");
    gtk_box_pack_start(GTK_BOX(about_page), about_projectm, FALSE, FALSE, 0);

    GtkWidget *about_tribute = gtk_link_button_new_with_label(
        "http://misc.yero.org/modulez/",
        "In memory of modulez.org (2000-2013)");
    gtk_widget_set_halign(about_tribute, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(about_page), about_tribute,
                       FALSE, FALSE, 0);

    GtkWidget *about_developer = gtk_label_new(
        "Developed by David (DaSteele) Harryman");
    gtk_box_pack_start(GTK_BOX(about_page), about_developer,
                       FALSE, FALSE, 0);

    GtkWidget *about_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(about_scroll),
                                    GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(about_scroll), about_page);
    gtk_notebook_append_page(
        GTK_NOTEBOOK(notebook), about_scroll,
        gtk_label_new("About"));

    GtkWidget *archive_placeholder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook), archive_placeholder,
                             gtk_label_new("Browse Music"));

    g_timeout_add(33, update_display, NULL);

    ModulezSidebar *nav = sidebar_create(body, GTK_NOTEBOOK(notebook));
    /* Contain the largest notebook page's size request within the body.
     * Header and footer stay outside this scrollable area. */
    GtkWidget *page_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(page_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(page_scroll), FALSE);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(page_scroll), FALSE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(page_scroll), 0);
    gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(page_scroll), 0);
    gtk_container_add(GTK_CONTAINER(page_scroll), notebook);
    GtkWidget *page_stack = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(page_stack), FALSE);
    gtk_stack_add_named(GTK_STACK(page_stack), player_page, "player");

    g_object_set_data(G_OBJECT(page_stack),
        "player-placeholder", player_placeholder);

    gtk_stack_add_named(GTK_STACK(page_stack), page_scroll, "pages");
    gtk_stack_add_named(GTK_STACK(page_stack), vis_page, "visualizer");
    GtkWidget *archives = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_stack_add_named(GTK_STACK(page_stack), archives, "archives");
    g_signal_connect(archives, "map", G_CALLBACK(build_archive_browser), NULL);
    g_object_set_data(G_OBJECT(page_stack), "archive-placeholder", archive_placeholder);
    remote_notebook=GTK_NOTEBOOK(notebook);
    remote_vis_page=vis_placeholder;
    g_object_set_data(G_OBJECT(page_stack), "vis-placeholder", vis_placeholder);
    g_signal_connect(notebook, "switch-page", G_CALLBACK(visualizer_page_switch), page_stack);
    gtk_box_pack_start(GTK_BOX(body), page_stack, TRUE, TRUE, 0);
    gtk_container_foreach(GTK_CONTAINER(window), route_child_drops, NULL);
    gtk_widget_show_all(window);
    sidebar_apply(nav);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook), 0);
    gtk_stack_set_visible_child_name(GTK_STACK(page_stack), "player");

    sidebar_page_changed(
        GTK_NOTEBOOK(notebook), player_placeholder, 0, nav);
    return 0;
}

static int on_launch(GApplication *app, GApplicationCommandLine *command, gpointer data)
{
    (void)data;
    if (!window) {
        g_autoptr(GError) error = NULL;
        if (!player_config_migrate(&error))
            g_warning("Could not migrate Modulez Player settings: %s", error->message);
        if (create_player() != 0)
            return 1;
        g_application_hold(app);
    }

    int argc;
    gchar **argv = g_application_command_line_get_arguments(command, &argc);
    if (argc > 1) {
        GFile *file = g_application_command_line_create_file_for_arg(command, argv[1]);
        gchar *path = g_file_get_path(file);
        g_object_unref(file);
        if (path) {
            open_playlist_file(path);
            g_free(path);
        }
    }
    g_strfreev(argv);
    on_tray_show(NULL);
    return 0;
}

static gboolean on_visualizer_shortcut(GtkWidget *widget, GdkEventKey *event,
                                       gpointer data)
{
    (void)widget; (void)data;
    if (event->keyval == GDK_KEY_F11)
        return modulez_visualizer_toggle_fullscreen();
    return FALSE;
}

int main(int argc, char **argv)
{
    /* libuade communicates with uadecore over pipes. A failed core must
     * report an I/O error instead of terminating the GUI with SIGPIPE. */
    signal(SIGPIPE, SIG_IGN);
    g_set_application_name("Modulez Player");
    gtk_init(&argc, &argv);

    GApplication *app = g_application_new("org.modulez.Player.RemotePreview",
                                          G_APPLICATION_HANDLES_COMMAND_LINE);
    g_signal_connect(app, "command-line", G_CALLBACK(on_launch), NULL);
    int status = g_application_run(app, argc, argv);
    g_object_unref(app);
    return restart_after_update ? RESTART_AFTER_UPDATE : status;
}
