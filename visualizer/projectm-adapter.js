import createProjectM from './projectm/projectm.js';
const engineSelect=document.getElementById('engine'),presetSelect=document.getElementById('preset');
const engineStatus=document.getElementById('engineStatus'),scope=document.getElementById('scope');
const glCanvas=document.getElementById('canvas'),modeLabel=document.getElementById('modeLabel');
const presetLabel=document.getElementById('presetLabel');
const toneButton=document.getElementById('tone'),paletteControl=document.getElementById('palette');
const MILK_PRESETS = {"tunnel":"[preset00]\nfRating=5.0\nfGammaAdj=1.8\nfDecay=0.96\nfVideoEchoZoom=1.0\nfVideoEchoAlpha=0.0\nnWaveMode=2\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.2\nfWaveScale=1.4\nfWaveSmoothing=0.7\nnMotionVectorsX=0\nnMotionVectorsY=0\nzoom=1.0\nrot=0.0\nwarp=1.0\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.06*bass_att - 0.015;\nper_frame_2=rot = rot + 0.015*sin(time*0.31) + 0.02*treb_att;\nper_frame_3=warp = 0.4 + bass_att*0.6;\nper_frame_4=decay = 0.93 + 0.05*treb_att;\nper_frame_5=wave_r = 0.5 + 0.45*sin(time*1.13);\nper_frame_6=wave_g = 0.5 + 0.45*sin(time*1.37 + 2.1);\nper_frame_7=wave_b = 0.5 + 0.45*sin(time*1.79 + 4.2);\nper_frame_8=cx = 0.5 + 0.06*sin(time*0.23);\nper_frame_9=cy = 0.5 + 0.06*cos(time*0.19);\nper_pixel_1=zoom = zoom + 0.028*sin(ang*3 + time)*rad;\nper_pixel_2=rot = rot + 0.02*rad*bass;\n","bloom":"[preset00]\nfRating=5.0\nfGammaAdj=2.0\nfDecay=0.98\nfVideoEchoZoom=1.005\nfVideoEchoAlpha=0.4\nnVideoEchoOrientation=3\nnWaveMode=7\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.0\nfWaveScale=1.8\nfWaveSmoothing=0.75\nzoom=1.0\nrot=0.0\nwarp=0.8\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.03*sin(time*0.7) + 0.04*bass_att;\nper_frame_2=rot = 0.02*sin(time*0.13);\nper_frame_3=warp = 0.6 + 0.4*mid_att;\nper_frame_4=decay = 0.965 + 0.02*bass_att;\nper_frame_5=wave_r = 0.5 + 0.5*sin(time*0.41);\nper_frame_6=wave_g = 0.5 + 0.5*sin(time*0.53 + 2);\nper_frame_7=wave_b = 0.5 + 0.5*sin(time*0.67 + 4);\nper_frame_8=wave_x = 0.5 + 0.12*sin(time*0.9);\nper_frame_9=wave_y = 0.5 + 0.12*cos(time*1.1);\nper_pixel_1=warp = warp + 0.05*sin(rad*8 - time*2);\nper_pixel_2=rot = rot + 0.03*(0.5 - rad)*treb;\n","spiral":"[preset00]\nfRating=5.0\nfGammaAdj=1.7\nfDecay=0.97\nfVideoEchoZoom=1.0\nfVideoEchoAlpha=0.0\nnWaveMode=1\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.1\nfWaveScale=1.3\nfWaveSmoothing=0.72\nzoom=1.0\nrot=0.0\nwarp=1.0\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.02*sin(time*0.5) + 0.03*bass_att;\nper_frame_2=rot = rot + 0.03 + 0.02*mid_att;\nper_frame_3=warp = 0.5 + 0.5*treb_att;\nper_frame_4=decay = 0.95 + 0.03*bass_att;\nper_frame_5=wave_r = 0.5 + 0.45*sin(time*0.9);\nper_frame_6=wave_g = 0.5 + 0.45*sin(time*1.1 + 2.0);\nper_frame_7=wave_b = 0.5 + 0.45*sin(time*1.3 + 4.0);\nper_pixel_1=rot = rot + 0.04*rad*sin(ang*2 + time);\nper_pixel_2=zoom = zoom + 0.02*sin(rad*10 - time*2)*bass;\n","nebula":"[preset00]\nfRating=5.0\nfGammaAdj=2.1\nfDecay=0.99\nfVideoEchoZoom=1.01\nfVideoEchoAlpha=0.5\nnVideoEchoOrientation=1\nnWaveMode=6\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=0.8\nfWaveScale=2.0\nfWaveSmoothing=0.8\nzoom=1.0\nrot=0.0\nwarp=0.6\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.015*sin(time*0.3);\nper_frame_2=rot = 0.01*sin(time*0.11);\nper_frame_3=warp = 0.4 + 0.5*mid_att;\nper_frame_4=decay = 0.98 + 0.01*bass_att;\nper_frame_5=wave_r = 0.4 + 0.4*sin(time*0.27);\nper_frame_6=wave_g = 0.4 + 0.4*sin(time*0.31 + 2.0);\nper_frame_7=wave_b = 0.5 + 0.4*sin(time*0.19 + 4.0);\nper_frame_8=cx = 0.5 + 0.08*sin(time*0.17);\nper_frame_9=cy = 0.5 + 0.08*cos(time*0.21);\nper_pixel_1=warp = warp + 0.04*sin(rad*6 - time*1.5);\n","pulse":"[preset00]\nfRating=5.0\nfGammaAdj=1.6\nfDecay=0.94\nnWaveMode=3\nbAdditiveWaves=1\nbWaveDots=1\nfWaveAlpha=1.4\nfWaveScale=1.6\nfWaveSmoothing=0.6\nzoom=1.0\nrot=0.0\nwarp=1.2\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.10*bass_att - 0.02;\nper_frame_2=rot = rot + 0.01*sin(time*0.4);\nper_frame_3=warp = 0.6 + 0.8*bass_att;\nper_frame_4=decay = 0.9 + 0.06*treb_att;\nper_frame_5=wave_r = 0.6 + 0.4*sin(time*1.7);\nper_frame_6=wave_g = 0.5 + 0.4*sin(time*2.1 + 1.5);\nper_frame_7=wave_b = 0.4 + 0.4*sin(time*1.3 + 3.0);\nper_pixel_1=zoom = zoom + 0.05*bass*(1 - rad);\n","lattice":"[preset00]\nfRating=5.0\nfGammaAdj=1.8\nfDecay=0.96\nnWaveMode=2\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.0\nfWaveScale=1.2\nfWaveSmoothing=0.7\nnMotionVectorsX=32\nnMotionVectorsY=24\nzoom=1.0\nrot=0.0\nwarp=0.9\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.02*sin(time*0.6) + 0.02*bass_att;\nper_frame_2=rot = 0.015*sin(time*0.2) + 0.02*treb_att;\nper_frame_3=warp = 0.4 + 0.4*sin(time*0.5)*mid_att;\nper_frame_4=decay = 0.95;\nper_frame_5=wave_r = 0.5 + 0.45*sin(time*0.7);\nper_frame_6=wave_g = 0.5 + 0.45*sin(time*0.9 + 2.0);\nper_frame_7=wave_b = 0.5 + 0.45*sin(time*1.1 + 4.0);\nper_pixel_1=rot = rot + 0.03*sin(ang*4 + time)*rad;\n","ember":"[preset00]\nfRating=5.0\nfGammaAdj=1.9\nfDecay=0.97\nfVideoEchoZoom=0.998\nfVideoEchoAlpha=0.3\nnVideoEchoOrientation=0\nnWaveMode=0\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.1\nfWaveScale=1.5\nfWaveSmoothing=0.75\nzoom=1.0\nrot=0.0\nwarp=0.7\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.03*sin(time*0.4) + 0.03*bass_att;\nper_frame_2=rot = 0.005*sin(time*0.09);\nper_frame_3=warp = 0.5 + 0.4*mid_att;\nper_frame_4=decay = 0.96 + 0.02*bass_att;\nper_frame_5=wave_r = 0.85 + 0.15*sin(time*0.5);\nper_frame_6=wave_g = 0.4 + 0.3*sin(time*0.6 + 1.0);\nper_frame_7=wave_b = 0.12 + 0.12*sin(time*0.7 + 2.0);\nper_pixel_1=zoom = zoom + 0.02*sin(rad*8 - time)*rad;\n","kaleido":"[preset00]\nfRating=5.0\nfGammaAdj=1.8\nfDecay=0.95\nnWaveMode=5\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.2\nfWaveScale=1.7\nfWaveSmoothing=0.65\nzoom=1.0\nrot=0.0\nwarp=1.0\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.04*sin(time*0.6)*bass_att - 0.01;\nper_frame_2=rot = rot + 0.02 + 0.03*treb_att;\nper_frame_3=warp = 0.8 + 0.6*sin(time*0.3);\nper_frame_4=decay = 0.94 + 0.03*mid_att;\nper_frame_5=wave_r = 0.5 + 0.5*sin(time*1.0);\nper_frame_6=wave_g = 0.5 + 0.5*sin(time*1.2 + 2.09);\nper_frame_7=wave_b = 0.5 + 0.5*sin(time*1.4 + 4.19);\nper_pixel_1=rot = rot + 0.05*rad*bass;\nper_pixel_2=warp = warp + 0.04*sin(ang*3 - time*2);\n","vortex":"[preset00]\nfRating=5.0\nfGammaAdj=1.8\nfDecay=0.96\nnWaveMode=2\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.2\nfWaveScale=1.4\nfWaveSmoothing=0.7\nzoom=1.02\nrot=0.05\nwarp=0.5\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.015 + 0.05*bass_att;\nper_frame_2=rot = 0.06 + 0.10*bass_att + 0.02*sin(time*0.4);\nper_frame_3=warp = 0.3 + 0.4*mid_att;\nper_frame_4=decay = 0.95 + 0.03*treb_att;\nper_frame_5=wave_r = 0.5 + 0.45*sin(time*0.8);\nper_frame_6=wave_g = 0.5 + 0.45*sin(time*1.0 + 2.1);\nper_frame_7=wave_b = 0.5 + 0.45*sin(time*1.2 + 4.2);\nper_pixel_1=rot = rot + 0.12*rad;\nper_pixel_2=zoom = zoom - 0.02*rad*bass;\n","tide":"[preset00]\nfRating=5.0\nfGammaAdj=1.9\nfDecay=0.98\nfVideoEchoZoom=1.0\nfVideoEchoAlpha=0.0\nnWaveMode=6\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.0\nfWaveScale=1.6\nfWaveSmoothing=0.8\nzoom=1.0\nrot=0.0\nwarp=0.4\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.01*sin(time*0.3);\nper_frame_2=warp = 0.3 + 0.4*mid_att;\nper_frame_3=decay = 0.97 + 0.015*bass_att;\nper_frame_4=wave_r = 0.3 + 0.3*sin(time*0.5);\nper_frame_5=wave_g = 0.5 + 0.35*sin(time*0.6 + 2.0);\nper_frame_6=wave_b = 0.7 + 0.3*sin(time*0.4 + 4.0);\nper_frame_7=wave_y = 0.5 + 0.2*sin(time*0.25);\nper_pixel_1=dx = 0.012*sin(y*9.42 + time*1.2)*bass;\nper_pixel_2=dy = 0.004*sin(x*6.28 - time*0.8)*mid;\n","prism":"[preset00]\nfRating=5.0\nfGammaAdj=2.0\nfDecay=0.975\nfVideoEchoZoom=1.02\nfVideoEchoAlpha=0.5\nnVideoEchoOrientation=2\nnWaveMode=7\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.3\nfWaveScale=1.7\nfWaveSmoothing=0.7\nzoom=0.995\nrot=0.0\nwarp=0.7\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 0.994 + 0.03*bass_att;\nper_frame_2=rot = 0.01*sin(time*0.7);\nper_frame_3=warp = 0.5 + 0.5*treb_att;\nper_frame_4=wave_r = 0.5 + 0.5*sin(time*3.1);\nper_frame_5=wave_g = 0.5 + 0.5*sin(time*3.7 + 2.09);\nper_frame_6=wave_b = 0.5 + 0.5*sin(time*4.3 + 4.19);\nper_frame_7=wave_x = 0.5 + 0.1*sin(time*1.3);\nper_frame_8=wave_y = 0.5 + 0.1*cos(time*1.7);\nper_pixel_1=warp = warp + 0.06*sin(ang*4 + time*2)*rad;\n","comet":"[preset00]\nfRating=5.0\nfGammaAdj=1.8\nfDecay=0.99\nnWaveMode=3\nbAdditiveWaves=1\nbWaveDots=1\nfWaveAlpha=1.5\nfWaveScale=1.5\nfWaveSmoothing=0.5\nzoom=1.0\nrot=0.0\nwarp=0.2\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.008*sin(time*0.4);\nper_frame_2=warp = 0.15 + 0.2*mid_att;\nper_frame_3=decay = 0.985 + 0.008*bass_att;\nper_frame_4=wave_r = 0.7 + 0.3*sin(time*0.9);\nper_frame_5=wave_g = 0.55 + 0.35*sin(time*1.1 + 1.5);\nper_frame_6=wave_b = 0.35 + 0.3*sin(time*0.7 + 3.0);\nper_frame_7=wave_x = 0.5 + 0.25*sin(time*0.33);\nper_frame_8=wave_y = 0.35 + 0.15*sin(time*0.21);\nper_pixel_1=dy = 0.006 + 0.012*bass*(1 - rad);\nper_pixel_2=dx = 0.004*sin(time*0.5 + y*3.14);\n","ripple":"[preset00]\nfRating=5.0\nfGammaAdj=1.9\nfDecay=0.965\nnWaveMode=0\nbAdditiveWaves=1\nbWaveDots=0\nfWaveAlpha=1.1\nfWaveScale=1.5\nfWaveSmoothing=0.75\nzoom=1.0\nrot=0.0\nwarp=0.3\ncx=0.5\ncy=0.5\nper_frame_1=zoom = 1.0 + 0.02*bass_att;\nper_frame_2=rot = 0.008*sin(time*0.23);\nper_frame_3=warp = 0.2 + 0.3*mid_att;\nper_frame_4=decay = 0.955 + 0.02*treb_att;\nper_frame_5=wave_r = 0.4 + 0.4*sin(time*0.61);\nper_frame_6=wave_g = 0.55 + 0.4*sin(time*0.83 + 2.0);\nper_frame_7=wave_b = 0.7 + 0.3*sin(time*0.47 + 4.0);\nper_frame_8=cx = 0.5 + 0.05*sin(time*0.19);\nper_frame_9=cy = 0.5 + 0.05*cos(time*0.29);\nper_pixel_1=zoom = zoom + 0.035*sin(rad*22 - time*3.5)*bass;\nper_pixel_2=rot = rot + 0.01*sin(rad*14 - time*2)*treb;\n"};

let library = new Map(Object.entries(MILK_PRESETS).map(([id,text])=>[id,{name:'WaveScope '+id[0].toUpperCase()+id.slice(1),text}]));
const groups = document.getElementById('presetCollection');
const builtins = library;
const folderNames = ["! Transition", "Dancer/Aurora", "Dancer/Blobby", "Dancer/Blobby Mirror", "Dancer/Comet", "Dancer/Comet Mirror", "Dancer/Glowsticks", "Dancer/Glowsticks Fast", "Dancer/Glowsticks Mirror", "Dancer/Hatches", "Dancer/Hatches Mirror", "Dancer/Infect", "Dancer/Infect Mirror", "Dancer/Jello Mirror", "Dancer/Lasers", "Dancer/Murky", "Dancer/Murky Mirror", "Dancer/Nexus Mirror", "Dancer/Orbit", "Dancer/Orbit Mirror", "Dancer/Petals", "Dancer/Serpent", "Dancer/Shapes", "Dancer/Spinner", "Dancer/Spinner Mirror", "Dancer/Streamers", "Dancer/Swarm", "Dancer/Tree Branch", "Dancer/Wake", "Dancer/Wake Mirror", "Dancer/Whirl", "Dancer/Whirl Mirror", "Dancer/Wire", "Drawing/Dunes", "Drawing/Dunes Mirror", "Drawing/Explosions", "Drawing/Explosions Mirror", "Drawing/Feedback", "Drawing/Fractal", "Drawing/Fractal Mirror", "Drawing/Glimmer Mirror", "Drawing/Growth", "Drawing/Growth Mirror", "Drawing/Lasers", "Drawing/Liquid", "Drawing/Liquid Mirror", "Drawing/Maze", "Drawing/Rorschach", "Drawing/Rorschach Mirror", "Drawing/Trails", "Drawing/Trails Mirror", "Drawing/Viscera", "Drawing/Whirlpools", "Drawing/Whirlpools Mirror", "Fractal/Blobby", "Fractal/Core", "Fractal/Core Mirror", "Fractal/Core Tunnel", "Fractal/Horizon Mirror", "Fractal/Lattice", "Fractal/Lattice Mirror", "Fractal/Loops", "Fractal/Mandelbox", "Fractal/Nested Circle", "Fractal/Nested Dancer", "Fractal/Nested Ellipse", "Fractal/Nested Hexagon", "Fractal/Nested Pyramid", "Fractal/Nested Spiral", "Fractal/Nested Spiral Multiple", "Fractal/Nested Square", "Fractal/Nested Triangle", "Fractal/Pointy", "Fractal/Radial", "Fractal/Shine", "Fractal/Sierpinski", "Fractal/Trees", "Fractal/Wave Interference", "Fractal/Wings", "Fractal/Womb", "Geometric/Cathedral", "Geometric/Circles Nested", "Geometric/City", "Geometric/Cube", "Geometric/Cube Array", "Geometric/Cube Fly", "Geometric/Dots", "Geometric/Gears", "Geometric/Honeycomb", "Geometric/Landscape", "Geometric/Monster", "Geometric/Pyramids", "Geometric/Snowflakes", "Geometric/Sphere Array", "Geometric/Sphere Particles", "Geometric/Sphere Wild", "Geometric/Spiral Bounce", "Geometric/Squares", "Geometric/Squares Glass", "Geometric/Stripes", "Geometric/Stripes Circle", "Geometric/Stripes Dance", "Geometric/Stripes Liquid", "Geometric/Symbols", "Geometric/Triangles Solo", "Geometric/Tunnel Fans", "Geometric/Tunnel Morph", "Geometric/Tunnel Spheres", "Geometric/Wire Circles", "Geometric/Wire Cube Trace", "Geometric/Wire Flower", "Geometric/Wire Grid", "Geometric/Wire Morph", "Geometric/Wire Orbits", "Geometric/Wire Parallel", "Geometric/Wire Sphere", "Geometric/Wire Spiral", "Geometric/Wire Spiral Flower", "Geometric/Wire Torus", "Geometric/Wire Trace", "Geometric/Wire Trace Mirror", "Hypnotic/Illusion", "Hypnotic/Illusion Radiate", "Hypnotic/Polar Closeup", "Hypnotic/Polar Mirror", "Hypnotic/Polar Rolling", "Hypnotic/Polar Static", "Hypnotic/Polar Warp", "Hypnotic/Radial Warp", "Particles/Blobby", "Particles/Crystal", "Particles/Grid", "Particles/Orbit", "Particles/Points", "Particles/Points Fast", "Particles/Points Trails", "Particles/Spaz", "Particles/Swarm", "Reaction/Automata", "Reaction/Cloudy", "Reaction/Contagion", "Reaction/Crystalize", "Reaction/Dunes", "Reaction/Feedback", "Reaction/Growth", "Reaction/Liquid Blobby", "Reaction/Liquid Closeup", "Reaction/Liquid Gradient", "Reaction/Liquid Ripples", "Reaction/Liquid Simmering", "Reaction/Liquid Windy", "Reaction/Maze", "Reaction/Mountains", "Reaction/Rorschach", "Reaction/Viscera", "Reaction/Whirlpools", "Reaction/Windy", "Sparkle/Explosions", "Sparkle/Glimmer", "Sparkle/Glimmer Mirror", "Sparkle/Glimmer Tunnel", "Sparkle/Jewel", "Sparkle/Mass Circles", "Sparkle/Mass Squares", "Sparkle/Mass Stars", "Sparkle/Mass Triangles", "Sparkle/Squares", "Supernova/Burst", "Supernova/Gas", "Supernova/Lasers", "Supernova/Orbits", "Supernova/Radiate", "Supernova/Shimmer", "Supernova/Stars", "Waveform/Spectrum", "Waveform/Wire Circular", "Waveform/Wire Flat", "Waveform/Wire Flat Double", "Waveform/Wire Flower", "Waveform/Wire Mirror", "Waveform/Wire Rising", "Waveform/Wire Spirograph", "Waveform/Wire Tangle", "Waveform/Wire Tunnel"];
let folderTicket = 0;
let currentFolder = '';
let packModule;

for (const path of folderNames) {
 const section = path.split('/')[0];
 let group = Array.from(groups.children).find(element => element.tagName === 'OPTGROUP' && element.label === section);
 if (!group) {
  group = document.createElement('optgroup');
  group.label = section;
  groups.append(group);
 }
 group.append(new Option(path.split('/').slice(1).join(' / ') || section, path));
}

groups.onchange = async () => {
 const ticket = ++folderTicket;
 const path = groups.value;
 try {
  let choices = builtins;
  if (path) {
   status('Opening ' + path);
   packModule ??= import('./presets.js');
   const {folders} = await packModule;
   if (ticket !== folderTicket) return;
   const bytes = Uint8Array.from(atob(folders[path]), character => character.charCodeAt(0));
   const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('gzip'));
   const entries = await new Response(stream).json();
   if (ticket !== folderTicket) return;
   choices = new Map(entries.map(([name,text]) => ['cotc:' + path + '/' + name, {name,text}]));
  }
  const oldLibrary = library, oldPreset = loadedPreset;
  library = choices;
  rebuildPresets();
  try { await loadPreset(1.5); }
  catch (error) {
   if (ticket !== folderTicket) return;
   library = oldLibrary;
   rebuildPresets();
   presetSelect.value = oldPreset;
   throw error;
  }
  if (ticket !== folderTicket) return;
  currentFolder = path;
  status(path || 'Starter and imported presets');
 } catch (error) {
  if (ticket === folderTicket) { groups.value = currentFolder; status(error.message); }
 }
};

function rebuildPresets(){
 const selected=presetSelect.value;
 presetSelect.replaceChildren();
 for(const [id,preset] of library)presetSelect.add(new Option(preset.name,id));
 if(library.has(selected))presetSelect.value=selected;
}
rebuildPresets();
let module=null,api=null,pcmPointer=0,limit=0,active=false,initializing=false,failed=false,lastPcm=0;
let generation=0,refreshGeneration=0,loadedPreset=presetSelect.value;
function status(text){engineStatus.textContent=text;report('projectM: '+text);}
async function loadPreset(blend=0){
 if(!api)return;
 const ticket=++generation,id=presetSelect.value,preset=library.get(id);
 if(!preset)throw Error('Preset is no longer available');
 let text=preset.text;
 if(text===undefined){
  try{
   const response=await fetch('./user-presets/'+id.slice(5)+'.milk',{cache:'no-store'});
   if(!response.ok)throw Error('Could not read saved preset');
   text=await response.text();
  }catch(error){if(ticket!==generation)return;throw error;}
 }
 if(ticket!==generation)return;
 const result=api.load(text,blend);
 if(result!==0){presetSelect.value=loadedPreset;throw Error(api.error()||'Preset rejected; previous visual retained');}
 loadedPreset=id;
}
async function refreshImports(){
 const ticket=++refreshGeneration;
 try{
  const response=await fetch('./user-presets.json',{cache:'no-store'});
  if(!response.ok)throw Error('Could not list saved presets');
  const presets=await response.json();
  if(ticket!==refreshGeneration)return;
  for(const [id] of builtins)if(id.startsWith('user:'))builtins.delete(id);
  presets.sort((a,b)=>String(a.name).localeCompare(String(b.name)));
  for(const preset of presets)if(/^[a-f0-9]{64}$/i.test(preset.id))builtins.set('user:'+preset.id,{name:preset.name});
  rebuildPresets();
 }catch(error){if(ticket===refreshGeneration)status('Saved presets: '+error.message);}
}
window.modulezPresetLibrary={refresh:refreshImports};
document.getElementById('importPresets').onclick=()=>report('import-milk-presets');
void refreshImports();
async function initialize(){
 const probe=document.createElement('canvas');const gl=probe.getContext('webgl2');
 if(!gl)throw Error('WebGL2 unavailable in this WebKit/GPU configuration');
 gl.getExtension('WEBGL_lose_context')?.loseContext();
 // Only one GL context on the real projectM canvas, as required by its C wrapper.
 resizeCanvas();
 module=await createProjectM({canvas:glCanvas,noInitialRun:true,
   locateFile:name=>new URL('./projectm/'+name,location.href).href,
   printErr:text=>report('projectM engine: '+text),onAbort:text=>status('Engine aborted: '+text)});
 const wrap=(name,ret,args)=>module.cwrap(name,ret,args);
 api={init:wrap('sv_init','number',['number','number','number','number']),
  resize:wrap('sv_resize',null,['number','number']),load:wrap('sv_load_preset_data','number',['string','number']),
  error:wrap('sv_last_error','string',[]),add:wrap('sv_add_pcm_float',null,['number','number','number']),
  maximum:wrap('sv_max_samples','number',[]),render:wrap('sv_render',null,[]),destroy:wrap('sv_destroy',null,[])};
 const rc=api.init(glCanvas.width,glCanvas.height,32,24);if(rc!==0)throw Error('WebGL/projectM initialization returned '+rc);
 limit=Math.max(1,Math.min(8192,api.maximum()||512));
 pcmPointer=module._malloc(limit*2*4);if(!pcmPointer)throw Error('Could not allocate PCM buffer');
 await loadPreset();status('Ready • 30 fps target • bounded resolution');
}
function resizeCanvas(){
 const rect=scope.parentElement.getBoundingClientRect(),scale=Math.min(1,960/Math.max(1,rect.width));
 const w=Math.max(1,Math.round(rect.width*scale)),h=Math.max(1,Math.min(720,Math.round(rect.height*scale)));
 if(glCanvas.width!==w||glCanvas.height!==h){glCanvas.width=w;glCanvas.height=h;if(api)api.resize(w,h);}
}
function showStandard(){active=false;glCanvas.hidden=true;scope.hidden=false;modeLabel.hidden=false;groups.parentElement.hidden=true;presetLabel.hidden=true;toneButton.disabled=false;paletteControl.disabled=false;}
engineSelect.onchange=async()=>{
 if(engineSelect.value==='standard'){showStandard();return;}
 if(initializing)return;
 initializing=true;engineSelect.disabled=true;
 try{
  if(failed)throw Error('Engine previously failed; restart this test before retrying');
  // Make GL surface visible so the initial layout is meaningful.
  glCanvas.hidden=false;scope.hidden=true;modeLabel.hidden=true;groups.parentElement.hidden=false;presetLabel.hidden=false;
  if(toneButton.textContent.endsWith('on'))toneButton.click();
  toneButton.disabled=true;paletteControl.disabled=true;
  if(!api){status('Loading projectM…');await initialize();}
  active=true;lastPcm=performance.now();
 }catch(error){failed=true;status(error.message);report('projectM failure: '+error.stack);engineSelect.value='standard';showStandard();}
 finally{initializing=false;engineSelect.disabled=false;}
};
presetSelect.onchange=async()=>{try{await loadPreset(1.5);}catch(error){presetSelect.value=loadedPreset;status(error.message);}};
async function changePreset(direction){
 if(!active||!library.size)return;
 const ids=[...library.keys()];let index=Math.max(0,ids.indexOf(presetSelect.value));
 if(direction==='random'&&ids.length>1)index=(index+1+Math.floor(Math.random()*(ids.length-1)))%ids.length;
 else if(direction==='next')index=(index+1)%ids.length;
 else if(direction==='previous')index=(index+ids.length-1)%ids.length;
 presetSelect.value=ids[index];await presetSelect.onchange();
}
function changeWavescopeMode(direction){
 const select=document.getElementById('mode');
 const count=select.options.length;
 if(!count)return;
 let index=select.selectedIndex;
 if(direction==='random'&&count>1)
  index=(index+1+Math.floor(Math.random()*(count-1)))%count;
 else if(direction==='next')index=(index+1)%count;
 else if(direction==='previous')index=(index+count-1)%count;
 select.selectedIndex=index;
 select.dispatchEvent(new Event('change',{bubbles:true}));
}
const menu=document.getElementById('presetMenu');
function menuCommand(label,command){
 const button=document.createElement('button');
 button.type='button';button.setAttribute('role','menuitem');button.textContent=label;
 button.onclick=()=>{closeMenu();report(command);};
 menu.appendChild(button);
 return button;
}
const previousSongItem=menuCommand('Previous Song    Ctrl+←','previous-song');
previousSongItem.style.borderTop='1px solid #34616a';
const nextSongItem=menuCommand('Next Song    Ctrl+→','next-song');
const fullscreenItem=menuCommand('Enter Fullscreen    F11','toggle-fullscreen');
fullscreenItem.style.borderTop='1px solid #34616a';
function closeMenu(){menu.hidden=true;}
for(const button of menu.querySelectorAll('[data-preset-action]'))button.onclick=()=>{
 closeMenu();
 if(active)void changePreset(button.dataset.presetAction);
 else changeWavescopeMode(button.dataset.presetAction);
};
document.getElementById('menuImport').onclick=()=>{closeMenu();report('import-milk-presets');};
for(const canvas of [scope,glCanvas])canvas.addEventListener('contextmenu',event=>{
 event.preventDefault();
 for(const button of menu.querySelectorAll('[data-preset-action]')){
  const action=button.dataset.presetAction;
  button.disabled=active?!library.size:!document.getElementById('mode').options.length;
  button.textContent=(action==='previous'?'Previous ':action==='next'?'Next ':'Random ')+(active?'Preset':'Mode');
 }
 document.getElementById('menuImport').hidden=!active;
 fullscreenItem.textContent=(document.body.dataset.fullscreen==='true'?'Exit Fullscreen':'Enter Fullscreen')+'    F11';
 menu.hidden=false;
 menu.style.left=Math.max(0,Math.min(event.clientX,innerWidth-menu.offsetWidth-8))+'px';
 menu.style.top=Math.max(0,Math.min(event.clientY,innerHeight-menu.offsetHeight-8))+'px';
 menu.querySelector('button:not(:disabled)').focus();
});
document.addEventListener('pointerdown',event=>{if(!menu.contains(event.target))closeMenu();});
document.addEventListener('keydown',event=>{
 if(menu.hidden)return;
 if(event.key==='Escape'){closeMenu();event.preventDefault();}
 if(event.key==='ArrowDown'||event.key==='ArrowUp'){
  const buttons=[...menu.querySelectorAll('button:not(:disabled)')],index=buttons.indexOf(document.activeElement);
  buttons[(index+(event.key==='ArrowDown'?1:buttons.length-1))%buttons.length].focus();event.preventDefault();
 }
});
window.addEventListener('blur',closeMenu);
window.modulezProjectM={
 get active(){return active;},
 clearAudio(){if(api&&module&&pcmPointer){module.HEAPF32.fill(0,pcmPointer>>2,(pcmPointer>>2)+limit*2);api.add(pcmPointer,limit,2);}lastPcm=0;},
 feed(raw){
  if(!active||!api)return;
  try{
   const total=Math.floor(raw.length/4);
   for(let offset=0;offset<total;offset+=limit){const n=Math.min(limit,total-offset),values=new Float32Array(n*2);
    for(let i=0;i<n*2;i++){const at=offset*4+i*2;let x=raw.charCodeAt(at)|(raw.charCodeAt(at+1)<<8);values[i]=(x>=32768?x-65536:x)/32768;}
    module.HEAPF32.set(values,pcmPointer>>2);api.add(pcmPointer,n,2);
   }
   lastPcm=performance.now();
  }catch(error){active=false;status('PCM feed failed: '+error.message);engineSelect.value='standard';showStandard();}
 },
 render(now){
  if(!active||!api)return;
  try{resizeCanvas();if(now-lastPcm>180){module.HEAPF32.fill(0,pcmPointer>>2,(pcmPointer>>2)+limit*2);api.add(pcmPointer,limit,2);}api.render();}
  catch(error){status('Render failed: '+error.message);failed=true;engineSelect.value='standard';showStandard();}
 }
};
window.addEventListener('pagehide',()=>{active=false;if(module&&pcmPointer)module._free(pcmPointer);if(api)api.destroy();pcmPointer=0;api=null;module=null;});
report('projectM controls ready • select projectM / MilkDrop to test');

// Use the live toolbar choices, including the user's imported presets.
window.modulezRemoteVis=async function(group,choice) {
 const mode=document.getElementById('mode');
 const colorPrefix='palette:';
 const isColor=group==='standard' && choice.startsWith(colorPrefix);
 const value=isColor?choice.slice(colorPrefix.length):choice;
 if(group) {
  if(engineSelect.disabled)throw Error('Engine is loading');
  const select=isColor?paletteControl:group==='standard'?mode:group==='projectm'?presetSelect:null;
  if(!select||!Array.from(select.options).some(o=>o.value===value))throw Error('Unknown choice');
  select.value=value;
  if(engineSelect.value!==group){engineSelect.value=group;await engineSelect.onchange();}
  if(engineSelect.value!==group)throw Error('Engine unavailable');
  await select.onchange();
  if(select.value!==value)throw Error('Preset unavailable');
 }
 const options=select=>Array.from(select.options,o=>({name:o.text,key:o.value}));
 const colors=options(paletteControl).map(({name,key})=>({
  name:'Color · '+name+(key===paletteControl.value?' (current)':''),
  key:colorPrefix+key
 }));
 return JSON.stringify({ready:true,standard:[...colors,...options(mode)],projectm:options(presetSelect),
  engine:engineSelect.value,selected:isColor?choice:engineSelect.value==='standard'?mode.value:presetSelect.value});
};
