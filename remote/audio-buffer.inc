
/* Single producer: SDL audio callback.
 * Single consumer: GTK HTTPS streaming server. */
#include <stdatomic.h>

#define REMOTE_PCM_FRAMES 1024u
#define REMOTE_PCM_SLOTS 8u

_Static_assert(ATOMIC_INT_LOCK_FREE == 2,
               "Remote PCM requires lock-free integer atomics");

_Static_assert(ATOMIC_BOOL_LOCK_FREE == 2,
               "Remote PCM requires lock-free boolean atomics");

static struct {
    size_t frames;
    int16_t samples[REMOTE_PCM_FRAMES * 2];
} remote_pcm_slots[REMOTE_PCM_SLOTS];

static atomic_uint remote_pcm_written;
static atomic_uint remote_pcm_consumed;
static atomic_bool remote_pcm_enabled;

static void remote_pcm_start(void)
{
    if (audio_device)
        SDL_LockAudioDevice(audio_device);

    atomic_store(&remote_pcm_written, 0);
    atomic_store(&remote_pcm_consumed, 0);
    atomic_store(&remote_pcm_enabled, true);

    if (audio_device)
        SDL_UnlockAudioDevice(audio_device);
}

static void remote_pcm_stop(void)
{
    atomic_store_explicit(&remote_pcm_enabled,
                          false, memory_order_release);
}

static void remote_pcm_push(const int16_t *samples, size_t frames)
{
    if (!samples ||
        !atomic_load_explicit(&remote_pcm_enabled,
                              memory_order_acquire))
        return;

    while (frames) {
        unsigned w = atomic_load_explicit(
            &remote_pcm_written, memory_order_relaxed);

        unsigned r = atomic_load_explicit(
            &remote_pcm_consumed, memory_order_acquire);

        /* Never block the audio callback for a slow client. */
        if (w - r >= REMOTE_PCM_SLOTS)
            return;

        size_t count = MIN(frames, REMOTE_PCM_FRAMES);

        remote_pcm_slots[w % REMOTE_PCM_SLOTS].frames = count;

        memcpy(remote_pcm_slots[w % REMOTE_PCM_SLOTS].samples,
               samples, count * 2 * sizeof(int16_t));

        atomic_store_explicit(&remote_pcm_written,
                              w + 1, memory_order_release);

        samples += count * 2;
        frames -= count;
    }
}

static size_t remote_pcm_pop(int16_t *samples)
{
    unsigned r = atomic_load_explicit(
        &remote_pcm_consumed, memory_order_relaxed);

    unsigned w = atomic_load_explicit(
        &remote_pcm_written, memory_order_acquire);

    if (r == w)
        return 0;

    size_t count = remote_pcm_slots[r % REMOTE_PCM_SLOTS].frames;

    memcpy(samples,
           remote_pcm_slots[r % REMOTE_PCM_SLOTS].samples,
           count * 2 * sizeof(int16_t));

    atomic_store_explicit(&remote_pcm_consumed,
                          r + 1, memory_order_release);

    return count;
}
