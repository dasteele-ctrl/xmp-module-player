
(function () {
    'use strict';

    const {MODES, DEFAULT_MODE} = wsRequire('modes/index');
    const {PALETTES} = wsRequire('palettes');
    const {analyzeFrame, newAnalysisState} = wsRequire('analyze');

    const canvas = document.getElementById('scope');
    const ctx = canvas.getContext('2d');

    const aqua = {
        id: 'aqua',
        name: 'Aqua',
        bg: '#0b0d0c',
        color: (pos, alpha = 1) =>
            `hsla(180,65%,${30 + pos * 50}%,${alpha})`
    };

    const palettes = [aqua, ...PALETTES];

    let modeIndex = Math.max(0, MODES.indexOf(DEFAULT_MODE));
    let paletteIndex = 0;
    function readSettings() {
        try {
            return JSON.parse(
                localStorage.getItem('modulez-tv-wavescope')
                || '{}') || {};
        } catch (_) {
            return {};
        }
    }

    const saved = readSettings();

    const savedMode = MODES.findIndex(
        mode => mode.id === saved.mode);

    const savedPalette = palettes.findIndex(
        palette => palette.id === saved.palette);

    if (savedMode >= 0)
        modeIndex = savedMode;

    if (savedPalette >= 0)
        paletteIndex = savedPalette;

    let mode = MODES[modeIndex];
    let palette = palettes[paletteIndex];

    function rememberSettings() {
        try {
            localStorage.setItem(
                'modulez-tv-wavescope',
                JSON.stringify({
                    mode: mode.id,
                    palette: palette.id
                })
            );
        } catch (_) {
            // Storage failure must not stop rendering.
        }
    }

    let state = {};
    let analysis = newAnalysisState();
    let lastPaint = 0;

    const N = 2048;
    const ring = new Float32Array(N);
    const re = new Float64Array(N);
    const im = new Float64Array(N);
    const fft = new Uint8Array(N / 2);
    const wave = new Uint8Array(N);
    const smoothed = new Float64Array(N / 2);

    let write = 0;

    function feed(samples, count) {
        for (let i = 0; i < count; i++) {
            ring[write] =
                (samples[i * 2] + samples[i * 2 + 1]) / 2;

            write = (write + 1) % N;
        }
    }

    function clear() {
        ring.fill(0);
        smoothed.fill(0);
        write = 0;
        analysis = newAnalysisState();
    }

    function reset() {
        state = {};
        ctx.fillStyle = palette.bg;
        ctx.fillRect(0, 0, canvas.width, canvas.height);
    }

    function resize(w, h) {
        if (canvas.width !== w || canvas.height !== h) {
            canvas.width = w;
            canvas.height = h;
            reset();
        }
    }
function spectrum(){
 for(let i=0;i<N;i++){
  const sample=ring[(write+i)%N];wave[i]=Math.max(0,Math.min(255,Math.round(128+sample*127)));
  re[i]=sample*(.5-.5*Math.cos(2*Math.PI*i/(N-1)));im[i]=0;
 }
 // Iterative radix-2 FFT; the source is PCM, no capture/audio API is involved.
 for(let i=1,j=0;i<N;i++){let bit=N>>1;for(;j&bit;bit>>=1)j^=bit;j^=bit;if(i<j){const v=re[i];re[i]=re[j];re[j]=v;}}
 for(let len=2;len<=N;len<<=1){const a=-2*Math.PI/len,cr=Math.cos(a),ci=Math.sin(a);
  for(let i=0;i<N;i+=len){let wr=1,wi=0;for(let j=0;j<len/2;j++){
   const u=i+j,v=u+len/2,tr=re[v]*wr-im[v]*wi,ti=re[v]*wi+im[v]*wr;
   re[v]=re[u]-tr;im[v]=im[u]-ti;re[u]+=tr;im[u]+=ti;
   const next=wr*cr-wi*ci;wi=wr*ci+wi*cr;wr=next;
  }}
 }
 for(let i=0;i<N/2;i++){
  const magnitude=Math.hypot(re[i],im[i])/(N/2);
  smoothed[i]=.8*smoothed[i]+.2*magnitude;
  const db=20*Math.log10(Math.max(1e-8,smoothed[i]));
  fft[i]=Math.max(0,Math.min(255,Math.round((db+100)*255/70)));
 }
}

    function describe() {
        return mode.name + ' · ' + palette.name;
    }

    function step(direction) {
        modeIndex =
            (modeIndex + direction + MODES.length) % MODES.length;

        mode = MODES[modeIndex];
        rememberSettings();
        reset();

        return describe();
    }

    function random() {
        if (MODES.length > 1)
            return step(1 + Math.floor(
                Math.random() * (MODES.length - 1)));

        return describe();
    }

    function nextPalette() {
        paletteIndex = (paletteIndex + 1) % palettes.length;
        palette = palettes[paletteIndex];
        rememberSettings();
        reset();

        return describe();
    }

    function render(now) {
        const dt = Math.min(
            0.1, Math.max(0.001, (now - lastPaint) / 1000));

        lastPaint = now;

        spectrum();

        const f = analyzeFrame(
            fft, wave, 44100, now / 1000, dt, analysis);

        const w = canvas.width;
        const h = canvas.height;

        ctx.save();
        ctx.globalAlpha = mode.fade ?? 1;
        ctx.fillStyle = palette.bg;
        ctx.fillRect(0, 0, w, h);
        ctx.restore();

        ctx.save();

        try {
            mode.draw({
                ctx, w, h, f,
                p: palette,
                state,
                pointer: null
            });
        } finally {
            ctx.restore();
        }
    }

    window.tvWavescope = {
        feed, clear, reset, resize,
        step, random, nextPalette,
        describe, render
    };
})();
