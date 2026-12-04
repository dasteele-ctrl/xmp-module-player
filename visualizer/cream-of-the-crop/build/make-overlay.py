"""Generate visualizer resources from the released player and projectM preset tree."""
import base64
import collections
import gzip
import json
import pathlib
import shutil
import subprocess
import sys

binary, pack, out = map(pathlib.Path, sys.argv[1:])
out.mkdir(parents=True, exist_ok=True)
def resource(name):
    return subprocess.check_output(['gresource','extract',binary,'/org/modulez/visualizer/'+name]).decode()
def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError('Incompatible visualizer: ' + old)
    return source.replace(old,new)

folders = collections.defaultdict(list)
for file in sorted(pack.rglob('*.milk')):
    data = file.read_bytes()
    try:
        text = data.decode('utf-8-sig')
    except UnicodeDecodeError:
        text = data.decode('cp1252',errors='replace')
    folders[file.parent.relative_to(pack).as_posix()].append([file.stem,text])
if not folders:
    raise ValueError('Empty pack')
payload = {}
for name, entries in folders.items():
    raw = json.dumps(entries, ensure_ascii=False, separators=(',',':')).encode()
    payload[name] = base64.b64encode(gzip.compress(raw,compresslevel=9,mtime=0)).decode()
(out/'presets.js').write_text('export const folders = '+json.dumps(payload,separators=(',',':'))+';\n')

html = replace(resource('index.html'), '<script src="presets.js"></script>','')
html = replace(html, '<label id="presetLabel" hidden>Preset', '<label id="collectionLabel" hidden>Collection <select id="presetCollection" title="Cream of the Crop folders"><option value="">Starter and imported presets</option></select></label><label id="presetLabel" hidden>Preset')
(out/'index.html').write_text(html)

js = resource('projectm-adapter.js')
js = replace(js,'const library =',resource('presets.js')+'\nlet library =')
control = pathlib.Path(__file__).with_name('collection.js').read_text()
control = replace(control,'PACK_FOLDERS',json.dumps(sorted(folders)))
js = replace(js,'function rebuildPresets(){',control+'\nfunction rebuildPresets(){')
js = replace(js,"for(const [id] of library)if(id.startsWith('user:'))library.delete(id);","for(const [id] of builtins)if(id.startsWith('user:'))builtins.delete(id);")
js = replace(js,"library.set('user:'+preset.id","builtins.set('user:'+preset.id")
for val in ['true','false']:
    js = replace(js,'presetLabel.hidden='+val+';', 'groups.parentElement.hidden='+val+';presetLabel.hidden='+val+';')
(out/'projectm-adapter.js').write_text(js)
for name in ['README.md','LICENSE.md']:
    shutil.copy2(pack/name,out/name)
print(f'{sum(map(len,folders.values()))} presets, {len(folders)} folders')
