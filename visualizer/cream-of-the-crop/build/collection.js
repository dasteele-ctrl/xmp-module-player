const groups = document.getElementById('presetCollection');
const builtins = library;
const folderNames = PACK_FOLDERS;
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
