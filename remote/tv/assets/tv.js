import createProjectM from './projectm/projectm.js';

const canvas = document.getElementById('canvas');
const overlay = document.getElementById('overlay');
const status = document.getElementById('status');
const presetLabel = document.getElementById('preset');
const fpsLabel = document.getElementById('fps');

let engine, api, pointer, limit;
let presets = [];
let index = 0;
let folders = [];
let collection = -1;
let pack;
let time = 0;
let frames = 0;
let lastFrame = 0;
let working = false;
let liveAudio = false;
let lastLivePcm = 0;
let visualEngine = 'projectm';
let projectReady = false;

function readPreference(key, fallback) {
    try {
        const value = localStorage.getItem(
            'modulez-tv-visual-' + key);

        return value === null
            ? fallback : JSON.parse(value);
    } catch (_) {
        return fallback;
    }
}

function savePreference(key, value) {
    try {
        localStorage.setItem(
            'modulez-tv-visual-' + key,
            JSON.stringify(value));
    } catch (_) {
        // Visualization remains usable without storage.
    }
}

function rememberProjectM() {
    if (!presets[index])
        return;

    savePreference('projectm', {
        collection,
        preset: presets[index][0]
    });
}

const scope = document.getElementById('scope');
const help = document.getElementById('help');

function audioDescription() {
    return liveAudio
        ? 'Live PCM from Modulez Player'
        : 'Waiting for TV audio';
}

function deliverPcm(samples, count) {
    if (visualEngine === 'wavescope') {
        window.tvWavescope.feed(samples, count);
    } else if (projectReady && pointer) {
        engine.HEAPF32.set(samples, pointer >> 2);
        api.add(pointer, count, 2);
    }
}

window.tvSelectEngine = function(name, remember = true) {
    if (working)
        return;

    if (name === 'projectm' && !projectReady) {
        status.textContent = 'projectM is not ready.';
        overlay.hidden = false;
        return;
    }

    if (name !== 'projectm' && name !== 'wavescope')
        return;

    visualEngine = name;

    if (remember)
        savePreference('engine', name);

    canvas.hidden = name !== 'projectm';
    scope.hidden = name !== 'wavescope';

    window.tvWavescope.clear();
    window.tvWavescope.reset();

    if (projectReady && pointer) {
        engine.HEAPF32.fill(
            0, pointer >> 2, (pointer >> 2) + limit * 2);
        api.add(pointer, limit, 2);
    }

    status.textContent =
        (name === 'wavescope' ? 'WaveScope' : 'projectM') +
        ' · ' + audioDescription();

    if (name === 'wavescope') {
        presetLabel.textContent =
            window.tvWavescope.describe();

        help.textContent =
            'Left / Right: Visualizer · Up: Colors · ' +
            'Down: Random · OK: Playback menu · Hold OK: Hide information';
    } else {
        presetLabel.textContent =
            presets.length ? presets[index][0] : '';

        help.textContent =
            'Left / Right: Preset · Up: Collection · ' +
            'Down: Random · OK: Playback menu · Hold OK: Hide information';
    }

    resize();
};

window.tvSetLive = function(active) {
    liveAudio = !!active;
    lastLivePcm = 0;

    status.textContent = liveAudio
        ? 'Live PCM from Modulez Player'
        : 'Waiting for TV audio';

    window.tvWavescope.clear();

    if (projectReady && pointer) {
        engine.HEAPF32.fill(
            0, pointer >> 2, (pointer >> 2) + limit * 2);
        api.add(pointer, limit, 2);
    }
};

window.tvFeed = function(encoded) {
    if (!liveAudio)
        window.tvSetLive(true);

    const raw = atob(encoded);
    const frames = Math.floor(raw.length / 4);

    const chunkSize = limit || 512;

    for (let offset = 0; offset < frames; offset += chunkSize) {
        const count = Math.min(chunkSize, frames - offset);
        const values = new Float32Array(count * 2);

        for (let i = 0; i < count * 2; i++) {
            const pos = offset * 4 + i * 2;

            let sample = raw.charCodeAt(pos) |
                         (raw.charCodeAt(pos + 1) << 8);

            if (sample >= 32768)
                sample -= 65536;

            values[i] = sample / 32768;
        }

        deliverPcm(values, count);
    }

    lastLivePcm = performance.now();
};

function resize() {
    const scale = Math.min(1, 960 / innerWidth);
    canvas.width = Math.max(1, Math.round(innerWidth * scale));
    canvas.height = Math.max(1, Math.round(innerHeight * scale));

    window.tvWavescope.resize(canvas.width, canvas.height);

    if (projectReady)
        api.resize(canvas.width, canvas.height);
}

function loadPreset(blend = 1.5) {
    if (!presets.length)
        return;

    const [name, text] = presets[index];

    if (api.load(text, blend) !== 0)
        throw Error(api.error() || 'Preset rejected');

    if (visualEngine === 'projectm')
        presetLabel.textContent = name;
}

async function changeCollection(
        targetCollection = null, targetPreset = null) {
    const oldPresets = presets;
    const oldIndex = index;
    const oldCollection = collection;

    try {
        if (!folders.length) {
            const response = await fetch('./collections/index.json');

            if (!response.ok)
                throw Error('Cannot read preset collection index');

            folders = await response.json();
        }

        const next = targetCollection === null
            ? (collection + 1) % folders.length
            : targetCollection;

        if (!Number.isInteger(next) ||
            next < 0 || next >= folders.length)
            throw Error('Saved collection no longer exists.');
        const folder = folders[next];

        if (visualEngine === 'projectm')
            status.textContent = 'Opening ' + folder.name;

        const response = await fetch('./collections/' + folder.file);

        if (!response.ok)
            throw Error('Cannot read preset collection');

        const entries = await response.json();

        if (!entries.length)
            throw Error('Empty preset collection');

        presets = entries;

        const restoredIndex = targetPreset === null
            ? -1 : entries.findIndex(
                entry => entry[0] === targetPreset);

        index = Math.max(0, restoredIndex);

        loadPreset(0);

        collection = next;

        if (visualEngine === 'projectm')
            status.textContent =
                'Cream of the Crop · ' + folder.name +
                ' · ' + presets.length + ' presets';

    } catch (error) {
        presets = oldPresets;
        index = oldIndex;
        collection = oldCollection;
        throw error;
    }
}

window.tvCommand = async function(command) {
    if (command === 'overlay') {
        overlay.hidden = !overlay.hidden;
        savePreference('overlayHidden', overlay.hidden);
        return;
    }

    if (visualEngine === 'wavescope') {
        try {
            if (command === 'next')
                presetLabel.textContent =
                    window.tvWavescope.step(1);
            else if (command === 'previous')
                presetLabel.textContent =
                    window.tvWavescope.step(-1);
            else if (command === 'random')
                presetLabel.textContent =
                    window.tvWavescope.random();
            else if (command === 'collection')
                presetLabel.textContent =
                    window.tvWavescope.nextPalette();
        } catch (error) {
            status.textContent = error.message;
            overlay.hidden = false;
        }
        return;
    }

    if (!projectReady || !presets.length || working)
        return;

    working = true;

    try {
        if (command === 'collection') {
            await changeCollection();
        } else {
            if (command === 'next')
                index = (index + 1) % presets.length;
            else if (command === 'previous')
                index = (index + presets.length - 1) % presets.length;
            else if (command === 'random')
                index = Math.floor(Math.random() * presets.length);

            loadPreset();
        }

        rememberProjectM();

    } catch (error) {
        status.textContent = error.message;
        overlay.hidden = false;
    } finally {
        working = false;
    }
};

function feedTestSignal() {
    let remaining = 1470;

    while (remaining > 0) {
        const n = Math.min(limit || 512, remaining);
        const samples = new Float32Array(n * 2);

        for (let i = 0; i < n; i++) {
            const t = time++ / 44100;

            const beat = 0.35 + 0.3 * Math.sin(t * 8);
            const low = beat * Math.sin(t * 2 * Math.PI * 65);
            const high = 0.12 * Math.sin(t * 2 * Math.PI * 440);

            samples[i * 2] = low + high;
            samples[i * 2 + 1] = low - high;
        }

        deliverPcm(samples, n);

        remaining -= n;
    }
}


function render(now) {
    requestAnimationFrame(render);

    if (now - lastFrame < 30)
        return;

    lastFrame = now;

    if (visualEngine === 'projectm' && !projectReady)
        return;

    try {
        if (!liveAudio || now - lastLivePcm > 180) {
            if (visualEngine === 'wavescope') {
                window.tvWavescope.clear();
            } else {
                engine.HEAPF32.fill(
                    0, pointer >> 2,
                    (pointer >> 2) + limit * 2);

                api.add(pointer, limit, 2);
            }
        }

        if (visualEngine === 'wavescope')
            window.tvWavescope.render(now);
        else
            api.render();

        frames++;

    } catch (error) {
        status.textContent =
            'Rendering failed: ' + error.message;

        overlay.hidden = false;

        if (visualEngine === 'projectm') {
            projectReady = false;
            window.tvSelectEngine('wavescope', false);
        }
    }
}

async function initialize() {
    const probe = document.createElement('canvas');
    const gl = probe.getContext('webgl2');

    if (!gl)
        throw Error('WebGL 2 is unavailable on this device.');

    gl.getExtension('WEBGL_lose_context')?.loseContext();

    if (!window.WebAssembly)
        throw Error('WebAssembly is unavailable.');

    resize();

    engine = await createProjectM({
        canvas,
        noInitialRun: true,
        locateFile: name =>
            new URL('./projectm/' + name, location.href).href
    });

    const wrap = (name, ret, args) =>
        engine.cwrap(name, ret, args);

    api = {
        init: wrap('sv_init', 'number',
                  ['number','number','number','number']),
        resize: wrap('sv_resize', null, ['number','number']),
        load: wrap('sv_load_preset_data', 'number',
                  ['string','number']),
        error: wrap('sv_last_error', 'string', []),
        add: wrap('sv_add_pcm_float', null,
                 ['number','number','number']),
        maximum: wrap('sv_max_samples', 'number', []),
        render: wrap('sv_render', null, [])
    };

    const rc = api.init(canvas.width, canvas.height, 32, 24);

    if (rc !== 0)
        throw Error('projectM initialization error: ' + rc);

    limit = Math.max(1, Math.min(8192, api.maximum() || 512));
    pointer = engine._malloc(limit * 2 * 4);

    if (!pointer)
        throw Error('PCM buffer allocation failed.');

    presets = Object.entries(
        await (await fetch('./starter-presets.json')).json()
    );

    const saved = readPreference('projectm', null);

    if (saved && Number.isInteger(saved.collection)) {
        if (saved.collection >= 0) {
            try {
                await changeCollection(
                    saved.collection, saved.preset);
            } catch (_) {
                index = 0;
                collection = -1;
                loadPreset(0);
            }
        } else {
            index = Math.max(0, presets.findIndex(
                preset => preset[0] === saved.preset));

            loadPreset(0);
        }
    } else {
        loadPreset();
    }

    projectReady = true;

    if (visualEngine === 'projectm')
        status.textContent =
            'projectM ready · ' + audioDescription();

}

window.addEventListener('resize', resize);
resize();

if (readPreference('engine', 'projectm') === 'wavescope')
    window.tvSelectEngine('wavescope', false);

overlay.hidden =
    readPreference('overlayHidden', false) === true;

setInterval(() => {
    fpsLabel.textContent = frames + ' rendered frames/sec';
    frames = 0;
}, 1000);

requestAnimationFrame(render);

initialize().catch(error => {
    projectReady = false;
    window.tvSelectEngine('wavescope', false);
    status.textContent =
        'WaveScope fallback · projectM unavailable';
    overlay.hidden = false;
    console.error(error);
});
