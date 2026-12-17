package org.modulez.tv;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.SharedPreferences;
import android.widget.*;
import android.text.InputType;
import java.util.Locale;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.*;
import org.json.JSONObject;
import org.json.JSONArray;
import java.util.ArrayList;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.media.*;
import android.util.Base64;
import java.util.concurrent.atomic.AtomicReference;
import javax.net.ssl.HttpsURLConnection;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowManager;
import android.webkit.*;
import android.net.Uri;
import android.util.Log;
import java.io.*;

public class TvActivity extends Activity {
    private WebView web;

    private final Handler ui =
            new Handler(Looper.getMainLooper());

    private final ExecutorService audioWorker =
            Executors.newSingleThreadExecutor();

    private TvAudioReceiver tvAudio;
    private AudioManager audioManager;
    private boolean audioFocused;
    private boolean pcmBusy;

    private final AudioManager.OnAudioFocusChangeListener audioFocus =
            change -> {
                if (change < 0)
                    ui.post(this::stopTvAudio);
            };

    private final Runnable pcmPump = new Runnable() {
        @Override public void run() {
            TvAudioReceiver current = tvAudio;

            if (current == null || current.cancelled ||
                isDestroyed())
                return;

            if (!pcmBusy) {
                String pcm = current.latestPcm.getAndSet(null);

                if (pcm != null) {
                    pcmBusy = true;

                    web.evaluateJavascript(
                            "window.tvFeed?.('" + pcm + "')",
                            result -> pcmBusy = false);
                }
            }

            ui.postDelayed(this, 33);
        }
    };

    private final ExecutorService networkWorker =
            Executors.newSingleThreadExecutor();

    private SharedPreferences preferences;
    private TvNetwork.Session session;
    private String trackTitle = "Modulez Player";
    private boolean playing;
    private boolean connecting;

    private static final String ROOT =
            "https://appassets.androidplatform.net/";

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);

        audioManager = getSystemService(AudioManager.class);
        setVolumeControlStream(AudioManager.STREAM_MUSIC);

        getWindow().addFlags(
                WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_FULLSCREEN |
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION |
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);

        web = new WebView(this);
        web.setBackgroundColor(0xff000000);

        WebSettings settings = web.getSettings();
        settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setMixedContentMode(
                WebSettings.MIXED_CONTENT_NEVER_ALLOW);

        web.setWebChromeClient(new WebChromeClient() {
            @Override public boolean onConsoleMessage(ConsoleMessage m) {
                Log.d("ModulezTV", m.message());
                return true;
            }
        });

        web.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(
                    WebView view, WebResourceRequest request) {
                return true;
            }

            @Override public WebResourceResponse shouldInterceptRequest(
                    WebView view, WebResourceRequest request) {

                Uri uri = request.getUrl();
                String path = uri.getPath();

                if ("https".equals(uri.getScheme()) &&
                    "appassets.androidplatform.net".equals(uri.getHost()) &&
                    path != null && !path.contains("..")) {

                    try {
                        String file = path.substring(1);
                        String mime = "application/octet-stream";

                        if (file.endsWith(".html"))
                            mime = "text/html";
                        else if (file.endsWith(".js"))
                            mime = "text/javascript";
                        else if (file.endsWith(".json"))
                            mime = "application/json";
                        else if (file.endsWith(".wasm"))
                            mime = "application/wasm";

                        return new WebResourceResponse(
                                mime, null, getAssets().open(file));
                    } catch (IOException ignored) {}
                }

                return new WebResourceResponse(
                        "text/plain", "UTF-8",
                        new ByteArrayInputStream(new byte[0]));
            }
        });

        setContentView(web);
        web.loadUrl(ROOT + "index.html");

        preferences = getSharedPreferences("modulez-tv", MODE_PRIVATE);

        String host = preferences.getString("host", "");
        String pin = preferences.getString("pin", "");
        String token = preferences.getString("token", "");

        if (!host.isEmpty() && !pin.isEmpty() && !token.isEmpty())
            session = new TvNetwork.Session(host, pin, token);

        web.postDelayed(() -> {
            if (isDestroyed())
                return;

            tvAudioUiReady = true;

            if (session == null) {
                showPairing();
            } else {
                remoteCommand(null);
                startTvAudio();
            }
        }, 1200);
    }

    private boolean tvForeground;
    private boolean tvAudioUiReady;
    private boolean restartTvAudio;

    private void startTvAudio() {
        if (!tvForeground || !tvAudioUiReady ||
            session == null || isDestroyed())
            return;

        if (tvAudio != null) {
            if (tvAudio.cancelled)
                restartTvAudio = true;

            return;
        }

        restartTvAudio = false;

        int focus = audioManager.requestAudioFocus(
                audioFocus,
                AudioManager.STREAM_MUSIC,
                AudioManager.AUDIOFOCUS_GAIN);

        if (focus != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) {
            Toast.makeText(this,
                    "TV audio output is unavailable.",
                    Toast.LENGTH_LONG).show();
            return;
        }

        audioFocused = true;

        tvAudio = new TvAudioReceiver(session);

        Toast.makeText(this, "Connecting TV audio...",
                       Toast.LENGTH_SHORT).show();

        audioWorker.execute(tvAudio);
    }

    private void streamReady(TvAudioReceiver current) {
        if (tvAudio != current || current.cancelled ||
            isDestroyed())
            return;

        web.evaluateJavascript("window.tvSetLive?.(true)", null);

        ui.removeCallbacks(pcmPump);
        pcmBusy = false;
        ui.post(pcmPump);
    }

    private void stopTvAudio() {
        restartTvAudio = false;

        if (tvAudio != null)
            tvAudio.cancelled = true;

        ui.removeCallbacks(pcmPump);
    }

    private void releaseTvAudioFocus() {
        if (audioFocused) {
            audioFocused = false;
            audioManager.abandonAudioFocus(audioFocus);
        }
    }

    private void receiverFinished(TvAudioReceiver current,
                                  String error) {
        if (tvAudio != current)
            return;

        tvAudio = null;
        ui.removeCallbacks(pcmPump);

        releaseTvAudioFocus();

        if (!isDestroyed()) {
            web.evaluateJavascript(
                    "window.tvSetLive?.(false)", null);

            if (tvForeground && !current.cancelled) {
                Toast.makeText(this,
                        error == null ? "TV audio disconnected" : error,
                        Toast.LENGTH_LONG).show();
            }

            if (restartTvAudio && tvForeground &&
                session != null) {

                restartTvAudio = false;
                startTvAudio();
            }
        }
    }

    private void showPairing() {
        discoverPlayers();
    }

    private void discoverPlayers() {
        if (connecting || isDestroyed())
            return;

        connecting = true;

        AlertDialog scan = new AlertDialog.Builder(this)
            .setTitle("Find Modulez Player")
            .setMessage("Looking for computers on your local network...")
            .setNegativeButton("Cancel", null)
            .setNeutralButton("Manual pairing", (d, w) -> {
                connecting = false;
                showManualPairing();
            })
            .create();

        scan.setOnDismissListener(d -> connecting = false);
        scan.show();

        networkWorker.execute(() -> {
            try {
                List<TvNetwork.Player> players = TvNetwork.discover();

                runOnUiThread(() -> {
                    if (isDestroyed() || !scan.isShowing())
                        return;

                    scan.dismiss();
                    connecting = false;
                    showDiscoveredPlayers(players);
                });

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    if (isDestroyed() || !scan.isShowing())
                        return;

                    scan.dismiss();
                    connecting = false;

                    Toast.makeText(this, ex.getLocalizedMessage(),
                            Toast.LENGTH_LONG).show();

                    showManualPairing();
                });
            }
        });
    }

    private void showDiscoveredPlayers(
            List<TvNetwork.Player> players) {

        if (players.isEmpty()) {
            new AlertDialog.Builder(this)
                .setTitle("No players found")
                .setMessage("Open Pair remote on your computer, " +
                            "select Start pairing, then try again.")
                .setPositiveButton("Retry",
                        (d, w) -> discoverPlayers())
                .setNeutralButton("Manual pairing",
                        (d, w) -> showManualPairing())
                .setNegativeButton("Cancel", null)
                .show();

            return;
        }

        String[] names = new String[players.size()];

        for (int i = 0; i < players.size(); i++)
            names[i] = players.get(i).name +
                       "  (" + players.get(i).host + ")";

        new AlertDialog.Builder(this)
            .setTitle("Available Modulez players")
            .setItems(names, (d, index) ->
                    requestApproval(players.get(index)))
            .setNeutralButton("Manual pairing",
                    (d, w) -> showManualPairing())
            .setNegativeButton("Cancel", null)
            .show();
    }

    private void requestApproval(TvNetwork.Player player) {
        if (connecting || isDestroyed())
            return;

        connecting = true;

        final String key = TvNetwork.newPairingKey();
        final String code;

        try {
            code = TvNetwork.verificationCode(player.pin, key);
        } catch (Exception ex) {
            connecting = false;
            return;
        }

        final AtomicBoolean cancelled = new AtomicBoolean();

        AlertDialog approval = new AlertDialog.Builder(this)
            .setTitle("Confirm on your computer")
            .setMessage("Verification code:\\n\\n" + code +
                    "\\n\\nApprove the request on your computer " +
                    "only if the codes match.")
            .setNegativeButton("Cancel",
                    (d, w) -> cancelled.set(true))
            .create();

        approval.setOnCancelListener(
                d -> cancelled.set(true));

        approval.show();

        approval.getWindow().addFlags(
                android.view.WindowManager.LayoutParams
                    .FLAG_KEEP_SCREEN_ON);

        networkWorker.execute(() -> {
            try {
                TvNetwork.Session candidate =
                        new TvNetwork.Session(
                            player.host, player.pin, "");

                if (cancelled.get())
                    return;

                TvNetwork.call(candidate, "/tv/request",
                               "POST", key, -1, -1);

                long deadline = android.os.SystemClock
                        .elapsedRealtime() + 85000;

                while (!cancelled.get() &&
                       android.os.SystemClock.elapsedRealtime()
                            < deadline) {

                    Thread.sleep(1200);

                    if (cancelled.get())
                        return;

                    JSONObject result = TvNetwork.call(
                            candidate, "/tv/claim",
                            "POST", key, -1, -1);

                    if (result.optBoolean("approved")) {
                        TvNetwork.Session paired =
                                new TvNetwork.Session(
                                    player.host, player.pin,
                                    result.getString("token"));

                        runOnUiThread(() -> {
                            if (isDestroyed() || cancelled.get())
                                return;

                            session = paired;
                            startTvAudio();

                            preferences.edit()
                                .putString("host", paired.host)
                                .putString("pin", paired.pin)
                                .putString("token", paired.token)
                                .apply();

                            approval.dismiss();
                            connecting = false;

                            Toast.makeText(this,
                                    "Connected to Modulez Player",
                                    Toast.LENGTH_SHORT).show();

                            remoteCommand(null);
                        });

                        return;
                    }
                }

                if (!cancelled.get())
                    throw new java.io.IOException(
                            "Pairing approval timed out.");

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    if (isDestroyed() || cancelled.get())
                        return;

                    approval.dismiss();
                    connecting = false;

                    new AlertDialog.Builder(this)
                        .setTitle("Pairing not completed")
                        .setMessage(ex.getLocalizedMessage())
                        .setPositiveButton("Retry",
                                (d, w) -> discoverPlayers())
                        .setNegativeButton("Cancel", null)
                        .show();
                });
            } finally {
                if (cancelled.get())
                    runOnUiThread(() -> connecting = false);
            }
        });
    }

    private void showManualPairing() {
        if (connecting || isDestroyed())
            return;

        LinearLayout form = new LinearLayout(this);
        form.setOrientation(LinearLayout.VERTICAL);
        form.setPadding(28, 12, 28, 12);

        EditText host = new EditText(this);
        host.setSingleLine(true);
        host.setHint("Player IPv4 address");
        host.setInputType(InputType.TYPE_CLASS_TEXT |
                          InputType.TYPE_TEXT_VARIATION_URI);

        host.setText(preferences.getString("host", ""));

        EditText code = new EditText(this);
        code.setSingleLine(true);
        code.setHint("Complete pairing code");
        code.setInputType(InputType.TYPE_CLASS_TEXT);

        form.addView(host);
        form.addView(code);

        new AlertDialog.Builder(this)
            .setTitle("Pair Modulez TV")
            .setView(form)
            .setPositiveButton("Connect", (dialog, which) ->
                    pairPlayer(host.getText().toString().trim(),
                               code.getText().toString()))
            .setNegativeButton("Cancel", null)
            .show();
    }

    private void pairPlayer(String host, String entered) {
        String code = entered.toLowerCase(Locale.US)
                .replaceAll("[-\\s]", "");

        if (!android.util.Patterns.IP_ADDRESS.matcher(host).matches()
                || host.contains(":")
                || !code.matches("[0-9a-f]{14}")) {

            Toast.makeText(this,
                    "Enter the IPv4 address and full pairing code.",
                    Toast.LENGTH_LONG).show();

            showPairing();
            return;
        }

        connecting = true;

        networkWorker.execute(() -> {
            try {
                TvNetwork.Session candidate =
                        new TvNetwork.Session(
                            host, code.substring(0, 8), "");

                JSONObject reply = TvNetwork.call(
                        candidate, "/pair", "POST",
                        code.substring(8), -1, -1);

                TvNetwork.Session paired = new TvNetwork.Session(
                        host, reply.getString("pin"),
                        reply.getString("token"));

                runOnUiThread(() -> {
                    if (isDestroyed())
                        return;

                    connecting = false;
                    session = paired;
                    startTvAudio();

                    preferences.edit()
                        .putString("host", paired.host)
                        .putString("pin", paired.pin)
                        .putString("token", paired.token)
                        .apply();

                    remoteCommand(null);
                });

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    connecting = false;

                    if (isDestroyed())
                        return;

                    Toast.makeText(this,
                        "Pairing failed: " + ex.getLocalizedMessage(),
                        Toast.LENGTH_LONG).show();

                    showPairing();
                });
            }
        });
    }

    private interface MusicReply {
        void show(JSONObject result) throws Exception;
    }

    private void musicRequest(String path, String method,
                              MusicReply reply) {

        final TvNetwork.Session target = session;

        if (target == null || connecting || isDestroyed())
            return;

        connecting = true;

        networkWorker.execute(() -> {
            try {
                JSONObject result = TvNetwork.call(
                        target, path, method, null, -1, -1);

                runOnUiThread(() -> {
                    connecting = false;

                    if (target != session || isDestroyed() ||
                        isFinishing())
                        return;

                    try {
                        reply.show(result);
                    } catch (Exception ex) {
                        Toast.makeText(this,
                            "Could not read music folder.",
                            Toast.LENGTH_LONG).show();

                        showPlayerMenu();
                    }
                });

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    connecting = false;

                    if (target != session || isDestroyed())
                        return;

                    Toast.makeText(this,
                        "Music browser: " + ex.getLocalizedMessage(),
                        Toast.LENGTH_LONG).show();

                    showPlayerMenu();
                });
            }
        });
    }

    private String musicQuery(String rootId, String path) {
        return rootId == null ? "" :
                "?root=" + android.net.Uri.encode(rootId) +
                "&path=" + android.net.Uri.encode(path);
    }

    private void browseMusic(String rootId, String path,
                             String heading, int offset) {

        String query = musicQuery(rootId, path) +
                (rootId == null ? "?" : "&") + "offset=" + offset;

        musicRequest("/music" + query, "GET", data -> {
            JSONArray rows = data.getJSONArray("items");

            ArrayList<String> labels = new ArrayList<>();
            ArrayList<Integer> indices = new ArrayList<>();

            if (offset > 0) {
                labels.add("Previous page");
                indices.add(-1);
            }

            for (int i = 0; i < rows.length(); i++) {
                JSONObject row = rows.getJSONObject(i);

                labels.add(row.getString("name") +
                           (row.getBoolean("folder") ? "  /" : ""));

                indices.add(i);
            }

            if (data.optBoolean("more")) {
                labels.add("Next page");
                indices.add(-2);
            }

            AlertDialog.Builder box = new AlertDialog.Builder(this)
                .setTitle(heading)
                .setNegativeButton("Back to player",
                        (d, w) -> showPlayerMenu());

            if (rootId != null) {
                box.setNeutralButton("Up", (d, w) -> {
                    if (path.isEmpty()) {
                        browseMusic(null, "",
                                    "Shared music folders", 0);
                    } else {
                        int slash = path.lastIndexOf('/');

                        String parent = slash < 0 ? "" :
                                path.substring(0, slash);

                        browseMusic(rootId, parent,
                                parent.isEmpty()
                                    ? "Shared music folder"
                                    : parent, 0);
                    }
                });

                box.setPositiveButton("Add entire folder", (d, w) ->
                    new AlertDialog.Builder(this)
                        .setTitle("Add this folder to playlist?")
                        .setMessage("This includes supported music " +
                                    "in its subfolders.")
                        .setPositiveButton("Add", (a, b) ->
                            musicRequest(
                                "/music/folder" +
                                musicQuery(rootId, path),
                                "POST", done -> {

                                    Toast.makeText(this,
                                        "Folder import started",
                                        Toast.LENGTH_LONG).show();

                                    showPlayerMenu();
                                }))
                        .setNegativeButton("Cancel", (a, b) ->
                            browseMusic(rootId, path, heading, offset))
                        .show());
            }

            if (labels.isEmpty()) {
                box.setMessage(rootId == null
                    ? "Choose shared music folders in the PC pairing dialog."
                    : "No supported music or subfolders here.");
            } else {
                box.setItems(labels.toArray(new String[0]),
                    (d, selected) -> {

                        int index = indices.get(selected);

                        if (index == -1) {
                            browseMusic(rootId, path, heading,
                                        Math.max(0, offset - 150));
                            return;
                        }

                        if (index == -2) {
                            browseMusic(rootId, path, heading,
                                        offset + rows.length());
                            return;
                        }

                        JSONObject row = rows.optJSONObject(index);

                        if (row == null)
                            return;

                        String child = row.optString("key");
                        String name = row.optString("name");

                        if (rootId == null) {
                            browseMusic(child, "", name, 0);
                        } else if (row.optBoolean("folder")) {
                            browseMusic(rootId, child, name, 0);
                        } else {
                            musicRequest(
                                "/music/add" +
                                musicQuery(rootId, child),
                                "POST", added -> {

                                    Toast.makeText(this,
                                        "Added " + name,
                                        Toast.LENGTH_SHORT).show();

                                    browseMusic(rootId, path,
                                                heading, offset);
                                });
                        }
                    });
            }

            box.show();
        });
    }

    private void showPlaylist(int offset) {
        final TvNetwork.Session target = session;

        if (target == null || connecting || isDestroyed())
            return;

        connecting = true;

        networkWorker.execute(() -> {
            try {
                JSONObject result = TvNetwork.call(
                        target, "/playlist?offset=" + offset,
                        "GET", null, -1, -1);

                JSONArray tracks = result.getJSONArray("tracks");

                final int start = result.optInt("offset");
                final int total = result.optInt("total");
                final long revision = result.getLong("revision");

                ArrayList<String> labels = new ArrayList<>();
                ArrayList<Integer> indices = new ArrayList<>();

                if (start > 0) {
                    labels.add("Previous page");
                    indices.add(-1);
                }

                for (int i = 0; i < tracks.length(); i++) {
                    labels.add((start + i + 1) + ". " +
                               tracks.optString(i));
                    indices.add(start + i);
                }

                if (start + tracks.length() < total) {
                    labels.add("Next page");
                    indices.add(-2);
                }

                runOnUiThread(() -> {
                    connecting = false;

                    if (isDestroyed() || target != session)
                        return;

                    if (total == 0) {
                        new AlertDialog.Builder(this)
                            .setTitle("Playlist is empty")
                            .setMessage("Add music in Modulez Player.")
                            .setPositiveButton("Back",
                                (d, w) -> showPlayerMenu())
                            .show();
                        return;
                    }

                    String heading = "Playlist · " +
                        (start + 1) + "–" +
                        (start + tracks.length()) +
                        " of " + total;

                    new AlertDialog.Builder(this)
                        .setTitle(heading)
                        .setItems(
                            labels.toArray(new String[0]),
                            (d, selected) -> {
                                int index = indices.get(selected);

                                if (index == -1)
                                    showPlaylist(Math.max(0, start - 150));
                                else if (index == -2)
                                    showPlaylist(start + tracks.length());
                                else
                                    selectTrack(index, revision, start);
                            })
                        .setNegativeButton("Back",
                                (d, w) -> showPlayerMenu())
                        .show();
                });

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    connecting = false;

                    if (!isDestroyed()) {
                        Toast.makeText(this,
                                "Playlist unavailable: " +
                                ex.getLocalizedMessage(),
                                Toast.LENGTH_LONG).show();

                        showPlayerMenu();
                    }
                });
            }
        });
    }

    private void selectTrack(int index, long revision, int page) {
        final TvNetwork.Session target = session;

        if (target == null || connecting || isDestroyed())
            return;

        connecting = true;

        networkWorker.execute(() -> {
            try {
                TvNetwork.call(target, "/select",
                        "POST", null, index, revision);

                runOnUiThread(() -> {
                    connecting = false;

                    if (!isDestroyed() && target == session)
                        remoteCommand(null);
                });

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    connecting = false;

                    if (!isDestroyed() && target == session) {
                        Toast.makeText(this,
                            "Playlist changed or connection failed. " +
                            "Refreshing playlist...",
                            Toast.LENGTH_LONG).show();

                        showPlaylist(page);
                    }
                });
            }
        });
    }

    private void showVisualizationEngine() {
        String[] engines = {
            "WaveScope - Standard visualizers",
            "projectM / MilkDrop"
        };

        new AlertDialog.Builder(this)
            .setTitle("Visualization engine")
            .setItems(engines, (dialog, selected) -> {
                String engine = selected == 0
                    ? "wavescope" : "projectm";

                web.evaluateJavascript(
                    "window.tvSelectEngine('" + engine + "')",
                    null);
            })
            .setNegativeButton("Cancel", null)
            .show();
    }

    private void showPlayerMenu() {
        if (isDestroyed())
            return;

        if (session == null) {
            showPairing();
            return;
        }

        String[] choices = {
            "Previous track",
            playing ? "Pause" : "Play",
            "Next track",
            "Refresh track information",
            "Forget pairing",
            "Browse playlist",
            "Browse music folders",
            "Visualization engine",
            "Return to visualizer"
        };

        new AlertDialog.Builder(this)
            .setTitle(trackTitle)
            .setItems(choices, (dialog, selected) -> {
                switch (selected) {
                    case 0:
                        remoteCommand("/previous");
                        break;
                    case 1:
                        remoteCommand("/toggle");
                        break;
                    case 2:
                        remoteCommand("/next");
                        break;
                    case 3:
                        remoteCommand(null);
                        startTvAudio();
                        break;
                    case 4:
                        stopTvAudio();
                        session = null;
                        preferences.edit()
                            .remove("pin")
                            .remove("token")
                            .apply();
                        showPairing();
                        break;
                    case 5:
                        showPlaylist(0);
                        break;
                    case 6:
                        browseMusic(null, "",
                                    "Shared music folders", 0);
                        break;
                    case 7:
                        showVisualizationEngine();
                        break;
                }
            })
            .show();
    }

    private void remoteCommand(String command) {
        final TvNetwork.Session target = session;

        if (target == null || connecting || isDestroyed())
            return;

        connecting = true;

        networkWorker.execute(() -> {
            try {
                if (command != null)
                    TvNetwork.call(target, command,
                                    "POST", null, -1, -1);

                JSONObject state = TvNetwork.call(
                        target, "/state", "GET", null, -1, -1);

                runOnUiThread(() -> {
                    connecting = false;

                    if (isDestroyed() || session != target)
                        return;

                    trackTitle = state.optString(
                            "title", "Modulez Player");

                    if (trackTitle.isEmpty())
                        trackTitle = "Modulez Player";

                    playing = state.optBoolean("playing");

                    showPlayerMenu();
                });

            } catch (Exception ex) {
                runOnUiThread(() -> {
                    connecting = false;

                    if (isDestroyed())
                        return;

                    Toast.makeText(this,
                            "Connection issue: " +
                            ex.getLocalizedMessage(),
                            Toast.LENGTH_LONG).show();

                    showPlayerMenu();
                });
            }
        });
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int key = event.getKeyCode();

        if (key == KeyEvent.KEYCODE_DPAD_CENTER ||
            key == KeyEvent.KEYCODE_ENTER) {

            if (event.getAction() == KeyEvent.ACTION_UP) {
                long held = event.getEventTime() - event.getDownTime();

                if (held >= 600)
                    web.evaluateJavascript(
                        "window.tvCommand?.('overlay')", null);
                else
                    showPlayerMenu();
            }
            return true;
        }

        if (key == KeyEvent.KEYCODE_MENU) {
            if (event.getAction() == KeyEvent.ACTION_UP)
                showPlayerMenu();
            return true;
        }

        if (connecting)
            return super.dispatchKeyEvent(event);

        if (event.getAction() == KeyEvent.ACTION_DOWN &&
            event.getRepeatCount() == 0) {

            String command = null;

            switch (event.getKeyCode()) {
                case KeyEvent.KEYCODE_DPAD_LEFT:
                    command = "previous";
                    break;

                case KeyEvent.KEYCODE_DPAD_RIGHT:
                    command = "next";
                    break;

                case KeyEvent.KEYCODE_DPAD_UP:
                    command = "collection";
                    break;

                case KeyEvent.KEYCODE_DPAD_DOWN:
                    command = "random";
                    break;

                case KeyEvent.KEYCODE_DPAD_CENTER:
                case KeyEvent.KEYCODE_ENTER:
                    command = "overlay";
                    break;
            }

            if (command != null) {
                web.evaluateJavascript(
                    "window.tvCommand?.('" + command + "')", null);
                return true;
            }
        }

        return super.dispatchKeyEvent(event);
    }

    @Override protected void onPause() {
        web.onPause();
        super.onPause();
    }

    @Override protected void onResume() {
        super.onResume();
        web.onResume();
        tvForeground = true;
        startTvAudio();
    }

    @Override protected void onStop() {
        tvForeground = false;
        stopTvAudio();
        super.onStop();
    }

    @Override protected void onDestroy() {
        tvForeground = false;
        stopTvAudio();
        tvAudio = null;
        releaseTvAudioFocus();
        audioWorker.shutdownNow();
        networkWorker.shutdownNow();
        web.destroy();
        super.onDestroy();
    }

    private final class TvAudioReceiver implements Runnable {
        final TvNetwork.Session target;
        volatile boolean cancelled;

        final AtomicReference<String> latestPcm =
                new AtomicReference<>();

        TvAudioReceiver(TvNetwork.Session session) {
            target = session;
        }

        public void run() {
            HttpsURLConnection connection = null;
            AudioTrack audio = null;
            String failure = null;

            try {
                if (cancelled)
                    return;

                connection = TvNetwork.audioConnection(target);

                int response = connection.getResponseCode();

                if (response != 200)
                    throw new TvNetwork.HttpError(response);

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

                        if (complete > 0 && !cancelled)
                            latestPcm.set(Base64.encodeToString(
                                bytes, 0, complete, Base64.NO_WRAP));

                        carry = total - complete;

                        if (carry > 0)
                            System.arraycopy(
                                    bytes, complete, bytes, 0, carry);
                    }
                }

            } catch (Exception ex) {
                if (!cancelled)
                    failure = ex.getLocalizedMessage();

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
