package org.modulez.remote.preview;

import android.app.*;
import android.content.*;
import android.media.*;
import android.media.session.*;
import android.os.*;

import org.json.JSONObject;
import java.io.*;
import java.util.concurrent.*;
import javax.net.ssl.HttpsURLConnection;

import org.modulez.remote.preview.RemoteActivity.Session;

public class AudioPlaybackService extends Service {
    private static final String CHANNEL = "modulez_audio";
    private static final String START = "org.modulez.remote.START_AUDIO";
    private static final String STOP = "org.modulez.remote.STOP_AUDIO";
    private static final int NOTIFICATION_ID = 240;

    private static AudioPlaybackService instance;
    private static Runnable listener;
    private static String lastError;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService worker =
            Executors.newSingleThreadExecutor();

    private PhoneAudioReceiver receiver;
    private MediaSession mediaSession;
    private PowerManager.WakeLock wakeLock;
    private AudioManager audioManager;
    private AudioFocusRequest focusRequest;
    private boolean hasFocus;
    private boolean stopping;
    private boolean desktopPlaying;
    private String trackTitle = "Modulez Remote";
    private String trackFormat = "";

    private static final String PREVIOUS =
            "org.modulez.remote.PREVIOUS";
    private static final String NEXT =
            "org.modulez.remote.NEXT";
    private static final String TOGGLE =
            "org.modulez.remote.TOGGLE";

    private final ScheduledExecutorService controls =
            Executors.newSingleThreadScheduledExecutor();

    private final AudioManager.OnAudioFocusChangeListener focusListener =
            change -> {
                if (change < 0)
                    ui.post(this::cancelPlayback);
            };

    static boolean isActive() {
        return instance != null && instance.receiver != null;
    }

    static void setListener(Runnable callback) {
        listener = callback;
    }

    static void clearListener(Runnable callback) {
        if (listener == callback)
            listener = null;
    }

    static String takeError() {
        String result = lastError;
        lastError = null;
        return result;
    }

    private static void notifyActivity() {
        if (listener != null)
            listener.run();
    }

    static void requestStop() {
        if (instance != null)
            instance.cancelPlayback();
    }

    static void start(Context context, Session session) {
        Intent intent = new Intent(context, AudioPlaybackService.class);
        intent.setAction(START);
        intent.putExtra("host", session.host);
        intent.putExtra("pin", session.pin);
        intent.putExtra("token", session.token);

        if (Build.VERSION.SDK_INT >= 26)
            context.startForegroundService(intent);
        else
            context.startService(intent);
    }

    @Override public void onCreate() {
        super.onCreate();
        instance = this;

        audioManager = getSystemService(AudioManager.class);

        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel channel = new NotificationChannel(
                    CHANNEL, "Modulez audio playback",
                    NotificationManager.IMPORTANCE_LOW);

            getSystemService(NotificationManager.class)
                    .createNotificationChannel(channel);
        }

        mediaSession = new MediaSession(this, "Modulez Remote");

        mediaSession.setCallback(new MediaSession.Callback() {
            @Override public void onStop() {
                cancelPlayback();
            }

            @Override public void onPlay() {
                requestControl("/toggle", Boolean.TRUE);
            }

            @Override public void onPause() {
                requestControl("/toggle", Boolean.FALSE);
            }

            @Override public void onSkipToPrevious() {
                requestControl("/previous", null);
            }

            @Override public void onSkipToNext() {
                requestControl("/next", null);
            }

            @Override public void onCustomAction(
                    String action, Bundle extras) {
                if (STOP.equals(action))
                    cancelPlayback();
            }
        }, ui);

        mediaSession.setMetadata(new MediaMetadata.Builder()
                .putString(MediaMetadata.METADATA_KEY_TITLE,
                           "Modulez Remote")
                .build());

        updateMediaState(PlaybackState.STATE_BUFFERING);
        mediaSession.setActive(true);
    }

    private void updateMediaState(int state) {
        mediaSession.setPlaybackState(new PlaybackState.Builder()
                .setActions(PlaybackState.ACTION_STOP |
                            PlaybackState.ACTION_PLAY |
                            PlaybackState.ACTION_PAUSE |
                            PlaybackState.ACTION_PLAY_PAUSE |
                            PlaybackState.ACTION_SKIP_TO_PREVIOUS |
                            PlaybackState.ACTION_SKIP_TO_NEXT)
                .addCustomAction(new PlaybackState.CustomAction.Builder(
                        STOP, "Stop phone audio",
                        android.R.drawable.ic_menu_close_clear_cancel)
                        .build())
                .setState(state, PlaybackState.PLAYBACK_POSITION_UNKNOWN,
                          state == PlaybackState.STATE_PLAYING ? 1f : 0f)
                .build());
    }

    private PendingIntent commandIntent(String action, int id) {
        Intent intent = new Intent(this, AudioPlaybackService.class);
        intent.setAction(action);

        return PendingIntent.getService(this, id, intent,
                PendingIntent.FLAG_UPDATE_CURRENT |
                PendingIntent.FLAG_IMMUTABLE);
    }

    private Notification notification(String text) {
        Intent open = new Intent(this, RemoteActivity.class);
        open.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP |
                      Intent.FLAG_ACTIVITY_CLEAR_TOP);

        PendingIntent openApp = PendingIntent.getActivity(
                this, 1, open,
                PendingIntent.FLAG_UPDATE_CURRENT |
                PendingIntent.FLAG_IMMUTABLE);

        Intent stop = new Intent(this, AudioPlaybackService.class);
        stop.setAction(STOP);

        PendingIntent stopAudio = PendingIntent.getService(
                this, 2, stop,
                PendingIntent.FLAG_UPDATE_CURRENT |
                PendingIntent.FLAG_IMMUTABLE);

        Notification.Builder builder = Build.VERSION.SDK_INT >= 26
                ? new Notification.Builder(this, CHANNEL)
                : new Notification.Builder(this);

        return builder
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentTitle(trackTitle)
                .setContentText(text)
                .setContentIntent(openApp)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .setOnlyAlertOnce(true)
                .setOngoing(true)
                .addAction(new Notification.Action.Builder(
                        android.R.drawable.ic_media_previous,
                        "Previous", commandIntent(PREVIOUS, 3)).build())
                .addAction(new Notification.Action.Builder(
                        desktopPlaying
                            ? android.R.drawable.ic_media_pause
                            : android.R.drawable.ic_media_play,
                        desktopPlaying ? "Pause" : "Play",
                        commandIntent(TOGGLE, 4)).build())
                .addAction(new Notification.Action.Builder(
                        android.R.drawable.ic_media_next,
                        "Next", commandIntent(NEXT, 5)).build())
                .addAction(new Notification.Action.Builder(
                        android.R.drawable.ic_menu_close_clear_cancel,
                        "Stop streaming", stopAudio).build())
                .setStyle(new Notification.MediaStyle()
                        .setMediaSession(mediaSession.getSessionToken())
                        .setShowActionsInCompactView(0, 1, 2))
                .build();
    }

    private boolean acquireAudioFocus() {
        int result;

        if (Build.VERSION.SDK_INT >= 26) {
            focusRequest = new AudioFocusRequest.Builder(
                    AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                            .build())
                    .setOnAudioFocusChangeListener(focusListener, ui)
                    .build();

            result = audioManager.requestAudioFocus(focusRequest);
        } else {
            result = audioManager.requestAudioFocus(
                    focusListener,
                    AudioManager.STREAM_MUSIC,
                    AudioManager.AUDIOFOCUS_GAIN);
        }

        hasFocus = result == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
        return hasFocus;
    }

    @Override public int onStartCommand(Intent intent, int flags,
                                        int startId) {
        if (intent == null) {
            stopSelf();
            return START_NOT_STICKY;
        }

        if (STOP.equals(intent.getAction())) {
            cancelPlayback();
            return START_NOT_STICKY;
        }

        if (PREVIOUS.equals(intent.getAction())) {
            requestControl("/previous", null);
            return START_NOT_STICKY;
        }

        if (NEXT.equals(intent.getAction())) {
            requestControl("/next", null);
            return START_NOT_STICKY;
        }

        if (TOGGLE.equals(intent.getAction())) {
            requestControl("/toggle", null);
            return START_NOT_STICKY;
        }

        if (!START.equals(intent.getAction()) || receiver != null)
            return START_NOT_STICKY;

        String host = intent.getStringExtra("host");
        String pin = intent.getStringExtra("pin");
        String token = intent.getStringExtra("token");

        if (host == null || pin == null || token == null) {
            stopSelf();
            return START_NOT_STICKY;
        }

        startForeground(NOTIFICATION_ID,
                        notification("Connecting to your computer..."));

        lastError = null;

        if (!acquireAudioFocus()) {
            lastError = "Phone audio is currently unavailable.";
            notifyActivity();
            stopSelf();
            return START_NOT_STICKY;
        }

        PowerManager power = getSystemService(PowerManager.class);
        wakeLock = power.newWakeLock(
                PowerManager.PARTIAL_WAKE_LOCK, "Modulez:Playback");
        wakeLock.acquire();

        receiver = new PhoneAudioReceiver(
                new Session(host, pin, token));

        notifyActivity();
        worker.execute(receiver);

        return START_NOT_STICKY;
    }

    private void streamReady(PhoneAudioReceiver current) {
        if (receiver != current || stopping)
            return;

        controls.scheduleWithFixedDelay(
                () -> refreshMediaState(current),
                0, 2, TimeUnit.SECONDS);
    }

    private void refreshMediaState(PhoneAudioReceiver current) {
        if (current.cancelled)
            return;

        try {
            JSONObject state = RemoteActivity.call(
                    current.target, "/state", "GET", null, -1, -1);

            ui.post(() -> applyMediaState(current, state));
        } catch (Exception ignored) {
            // The audio receiver handles stream failure.
        }
    }

    private void applyMediaState(PhoneAudioReceiver current,
                                 JSONObject state) {
        if (receiver != current || stopping)
            return;

        String title = state.optString("title", "").trim();
        String format = state.optString("format", "");
        boolean playing = state.optBoolean("playing");

        if (title.isEmpty())
            title = "Modulez Remote";

        trackTitle = title;
        trackFormat = format;
        desktopPlaying = playing;

        mediaSession.setMetadata(new MediaMetadata.Builder()
                .putString(MediaMetadata.METADATA_KEY_TITLE, trackTitle)
                .putString(MediaMetadata.METADATA_KEY_DISPLAY_SUBTITLE,
                           trackFormat)
                .build());

        updateMediaState(playing
                ? PlaybackState.STATE_PLAYING
                : PlaybackState.STATE_PAUSED);

        getSystemService(NotificationManager.class).notify(
                NOTIFICATION_ID,
                notification(trackFormat.isEmpty()
                        ? "Streaming from Modulez Player"
                        : trackFormat));
    }

    private void requestControl(String action, Boolean desiredPlaying) {
        final PhoneAudioReceiver current = receiver;

        if (current == null || stopping)
            return;

        controls.execute(() -> {
            if (current.cancelled)
                return;

            try {
                if (desiredPlaying != null) {
                    JSONObject state = RemoteActivity.call(
                            current.target, "/state", "GET",
                            null, -1, -1);

                    if (state.optBoolean("playing") != desiredPlaying)
                        RemoteActivity.call(
                                current.target, action, "POST",
                                null, -1, -1);
                } else {
                    RemoteActivity.call(
                            current.target, action, "POST",
                            null, -1, -1);
                }

                refreshMediaState(current);

            } catch (Exception ex) {
                ui.post(() -> {
                    if (receiver != current)
                        return;

                    lastError = RemoteActivity.message(ex);
                    notifyActivity();
                });
            }
        });
    }

    private void cancelPlayback() {
        if (receiver == null) {
            stopSelf();
            return;
        }

        stopping = true;
        receiver.cancelled = true;
    }

    private void receiverFinished(PhoneAudioReceiver current,
                                  String error) {
        if (receiver != current)
            return;

        receiver = null;
        lastError = error;
        notifyActivity();
        stopSelf();
    }

    @Override public IBinder onBind(Intent intent) {
        return null;
    }

    @Override public void onDestroy() {
        if (receiver != null)
            receiver.cancelled = true;

        receiver = null;
        controls.shutdownNow();
        worker.shutdownNow();

        if (hasFocus) {
            if (Build.VERSION.SDK_INT >= 26)
                audioManager.abandonAudioFocusRequest(focusRequest);
            else
                audioManager.abandonAudioFocus(focusListener);
        }

        if (wakeLock != null && wakeLock.isHeld())
            wakeLock.release();

        if (mediaSession != null) {
            mediaSession.setActive(false);
            mediaSession.release();
        }

        stopForeground(STOP_FOREGROUND_REMOVE);

        if (instance == this)
            instance = null;

        notifyActivity();
        super.onDestroy();
    }

    private final class PhoneAudioReceiver implements Runnable {
        final Session target;
        volatile boolean cancelled;

        PhoneAudioReceiver(Session session) {
            target = session;
        }

        public void run() {
            HttpsURLConnection connection = null;
            AudioTrack audio = null;
            String failure = null;

            try {
                if (cancelled)
                    return;

                connection = RemoteActivity.audioConnection(target);

                int response = connection.getResponseCode();

                if (response != 200)
                    throw new RemoteActivity.HttpError(response);

                if (!"s16le".equals(connection.getHeaderField("X-Audio-Format"))
                        || !"44100".equals(connection.getHeaderField("X-Audio-Rate"))
                        || !"2".equals(connection.getHeaderField("X-Audio-Channels"))) {

                    throw new IOException("Unsupported audio stream format.");
                }

                if (cancelled)
                    return;

                int minimum = AudioTrack.getMinBufferSize(
                        44100,
                        AudioFormat.CHANNEL_OUT_STEREO,
                        AudioFormat.ENCODING_PCM_16BIT);

                if (minimum <= 0)
                    throw new IOException("Android audio initialization failed.");

                AudioAttributes attributes =
                        new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                            .build();

                AudioFormat audioFormat =
                        new AudioFormat.Builder()
                            .setSampleRate(44100)
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                            .build();

                audio = new AudioTrack(
                        attributes,
                        audioFormat,
                        Math.max(minimum * 2, 32768),
                        AudioTrack.MODE_STREAM,
                        AudioManager.AUDIO_SESSION_ID_GENERATE);

                if (audio.getState() != AudioTrack.STATE_INITIALIZED)
                    throw new IOException("Unable to initialize phone audio.");

                audio.play();
                ui.post(() -> streamReady(this));

                byte[] bytes = new byte[8196];
                short[] samples = new short[4098];

                int carry = 0;

                try (InputStream input = connection.getInputStream()) {

                    while (!cancelled) {

                        int n = input.read(bytes, carry, 8192);

                        if (n < 0) {
                            if (!cancelled)
                                throw new EOFException("Audio stream ended.");
                            break;
                        }

                        int total = n + carry;
                        int complete = total & ~3;
                        int count = complete / 2;

                        // Stereo frames contain two little-endian
                        // signed 16-bit samples.
                        for (int i = 0; i < count; ++i) {
                            int lo = bytes[i * 2] & 255;
                            int hi = bytes[i * 2 + 1] & 255;

                            samples[i] = (short)(lo | (hi << 8));
                        }

                        int offset = 0;

                        while (offset < count && !cancelled) {
                            int written = audio.write(
                                    samples, offset,
                                    count - offset,
                                    AudioTrack.WRITE_BLOCKING);

                            if (written <= 0)
                                throw new IOException(
                                        "Phone audio output error: " + written);

                            offset += written;
                        }

                        carry = total - complete;

                        if (carry > 0)
                            System.arraycopy(
                                    bytes, complete, bytes, 0, carry);
                    }
                }

            } catch (Exception ex) {
                if (!cancelled)
                    failure = RemoteActivity.message(ex);

            } finally {
                if (audio != null) {
                    try {
                        audio.pause();
                        audio.flush();
                    } catch (IllegalStateException ignored) {}

                    audio.release();
                }

                if (connection != null)
                    connection.disconnect();

                final String error = failure;
                ui.post(() -> receiverFinished(this, error));
            }
        }
    }
}
