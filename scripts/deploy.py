import argparse, pathlib, struct, shutil, os, json, subprocess, hashlib
from build_heif import build as build_heif
from build_avif import build as build_avif
from build_exiv2 import build as build_exiv2
from runtime_files import runtime_files, clean_runtime
from bundle_tools import prepare as bundle_tools
from source_archive import documentation_files
from native_dependencies import install_notices
root=pathlib.Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description='Assemble a portable Windows runtime')
parser.add_argument('--build-dir', type=pathlib.Path, default=root/'build')
parser.add_argument('--stage', type=pathlib.Path, default=root/'dist/uxzView')
args=parser.parse_args()
build=args.build_dir.resolve(); dest=args.stage.absolute(); binary=dest/'bin'
sdk=root/'.deps/sdk/ucrt64'
for name in ['uxzView.exe','uxzView-launcher.exe']:
    if not (build/name).is_file():raise SystemExit(f'Build artifact is missing: {build/name}')
custom_heif = build_heif()
custom_avif = build_avif()
custom_exiv2 = build_exiv2()
# Deployment is generated output. Start clean so removed plugins cannot linger.
clean_runtime(dest, root)
binary.mkdir()
shutil.copy2(build/'uxzView-launcher.exe',dest/'uxzView.exe')
shutil.copy2(build/'uxzView.exe',binary/'uxzView.exe')
(binary/'uxzview-portable-layout').touch()
for module in ['ixrawpreview.dll','ixextensions.dll','ixpdf.dll']:
    if (build/module).exists():shutil.copy2(build/module,binary/module)
plugins=sdk/'share/qt6/plugins'
# Explicit plugin selection keeps the distribution focused on image viewing.
for kind in ['platforms','styles','imageformats','printsupport','iconengines','tls','networkinformation']:
    source=plugins/kind
    if source.exists():
        if kind == 'platforms':
            (binary/kind).mkdir(exist_ok=True)
            for name in ['qwindows.dll','qoffscreen.dll']:
                shutil.copy2(source/name,binary/kind/name)
        elif kind == 'networkinformation':
            # Native Windows reachability; the GLib/GIO backend is redundant.
            (binary/kind).mkdir(exist_ok=True)
            shutil.copy2(source/'qnetworklistmanager.dll',binary/kind/'qnetworklistmanager.dll')
        else: shutil.copytree(source,binary/kind,dirs_exist_ok=True,ignore=shutil.ignore_patterns("qpdf*", "libqpdf*"))
archive_plugin=build/'imageformats/ixarchive.dll'
if archive_plugin.exists():shutil.copy2(archive_plugin,binary/'imageformats'/archive_plugin.name)
heif=sdk/'lib/libheif'
if heif.exists():shutil.copytree(heif,binary/'libheif',dirs_exist_ok=True)
(binary/'qt.conf').write_text('[Paths]\nPrefix=.\nPlugins=.\nTranslations=translations\n',encoding='utf-8')
translations=sdk/'share/qt6/translations'
for name in ['qtbase_de.qm','qtbase_ko.qm','qtbase_ja.qm','qtbase_fr.qm']:
    if (translations/name).exists():
        (binary/'translations').mkdir(exist_ok=True);shutil.copy2(translations/name,binary/'translations'/name)
def imports(file):
    data=file.read_bytes();pe=struct.unpack_from('<I',data,0x3c)[0]
    count=struct.unpack_from('<H',data,pe+6)[0];optlen=struct.unpack_from('<H',data,pe+20)[0];opt=pe+24
    is64=struct.unpack_from('<H',data,opt)[0]==0x20b;dirbase=opt+(112 if is64 else 96)
    sections=[]
    for n in range(count):
        s=opt+optlen+n*40
        vsize,rva,size,pos=struct.unpack_from('<IIII',data,s+8);sections.append((rva,max(vsize,size),pos))
    def offset(rva):
        for start,size,pos in sections:
            if start<=rva<start+size:return pos+rva-start
        raise ValueError(f'Bad RVA {rva} in {file}')
    rva=struct.unpack_from('<I',data,dirbase+8)[0]
    if not rva:return []
    pos=offset(rva);names=[]
    while any(data[pos:pos+20]):
        name=offset(struct.unpack_from('<I',data,pos+12)[0]);end=data.index(0,name);names.append(data[name:end].decode('ascii'));pos+=20
    return names
available={f.name.lower():f for f in (sdk/'bin').glob('*.dll')}
available['libheif.dll'] = custom_heif
available['libavif-16.dll'] = custom_avif
available['libexiv2-28.dll'] = custom_exiv2
# OpenSSL is loaded dynamically by Qt's TLS plugin, not visible in PE imports.
# Keep its libraries explicit when Exiv2 no longer pulls in Curl incidentally.
for name in ['libssl-3-x64.dll','libcrypto-3-x64.dll']:
    shutil.copy2(sdk/'bin'/name,binary/name)
system32=pathlib.Path(os.environ['WINDIR'])/'System32'
def system_library(name):
    return name.lower().startswith(('api-ms-','ext-ms-')) or (system32/name).exists()
launcher_imports=imports(build/'uxzView-launcher.exe')
if any(not system_library(name) for name in launcher_imports):
    raise SystemExit(f'Launcher needs non-system libraries: {launcher_imports}')
queue=[p for p in runtime_files(binary) if p.suffix.lower()=='.dll']+[binary/'uxzView.exe'];seen=set();copied=[];missing=[]
while queue:
    file=queue.pop();key=file.name.lower()
    if key in seen:continue
    seen.add(key)
    for name in imports(file):
        if name.lower() in seen:continue
        if name.lower() in available:
            target=binary/name
            shutil.copy2(available[name.lower()],target);queue.append(target);copied.append(name)
        elif not system_library(name):missing.append((file.name,name))
shutil.copytree(sdk/'share/licenses',dest/'licenses',dirs_exist_ok=True)
for source in documentation_files(root):
    target=dest/source.relative_to(root);target.parent.mkdir(parents=True,exist_ok=True)
    shutil.copy2(source,target)
(dest/'runtime-manifest.json').write_text(json.dumps({'architecture':'x64','dlls':sorted(set(copied)),'unresolved':missing},indent=2),encoding='utf-8')
(dest/'custom-builds.json').write_text(json.dumps({
    'libheif.dll':json.loads((root/'build/heif-lite/build-origin.json').read_text()),
    'libavif-16.dll':json.loads((root/'build/avif-lite/build-origin.json').read_text()),
    'libexiv2-28.dll':json.loads((root/'build/exiv2-lite/build-origin.json').read_text())
},indent=2)+'\n',encoding='utf-8')
if missing:raise SystemExit(f'Missing runtime libraries: {missing}')
# Enumerating Qt formats loads the dependencies of every image plugin. Do this
# once in the staged runtime, without picking up SDK or user-installed plugins.
env = os.environ.copy()
env['PATH'] = str(system32) + ';' + env['WINDIR']
for key in ('QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QML2_IMPORT_PATH', 'CMAKE_PREFIX_PATH'):
    env.pop(key, None)
probe = subprocess.run([str(binary/'uxzView.exe'), '-platform', 'offscreen', '--probe-writers'],
                       cwd=binary, env=env, capture_output=True, check=True, timeout=180)
formats = json.loads(probe.stdout)
for field in ('writers', 'readers', 'pluginKeys'):
    required = {'jpeg'} if field == 'pluginKeys' else {'jpeg', 'png'}
    if not required.issubset(formats[field]):
        raise SystemExit(f'Missing standard image formats in deployed {field}')
    formats[field + 'Sha256'] = hashlib.sha256('\n'.join(formats[field]).encode('ascii')).hexdigest()
formats['plugins'] = {p.name: p.stat().st_size for p in sorted((binary/'imageformats').glob('*.dll'))}
(binary/'image-writers.json').write_text(json.dumps(formats, indent=2) + '\n', encoding='utf-8')
print(f'Portable app: {dest}; {len(seen)} PE modules, all imports resolved.')

for source in (root/'scripts/windows').glob('*'):
    if source.is_file():shutil.copy2(source,dest/source.name)
inventory = bundle_tools(root, dest)
native = install_notices(root, dest, build)
print(f"Native dependency notices: {len(native['components'])} pinned components.")
print(f"Bundled tools: {len(inventory['packages'])} packages, {sum(item['bytes'] for item in inventory['files'].values())/1e6:.2f} MB; existing installed tools preserved.")
