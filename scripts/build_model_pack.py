"""Produce a separate Windows 3D download and pin its metadata in the manager."""
import json
from pathlib import Path
import re
import sys

from build_tool_packs import ROOT, pack


def build(output, version, viewer, opengl, widgets):
    if not re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+', version):
        raise ValueError('Expected the project release version')
    files = {'bin/uxzView3D.exe': viewer, 'bin/Qt6OpenGL.dll': opengl,
             'bin/Qt6OpenGLWidgets.dll': widgets}
    for name, path in files.items():
        if path.name != Path(name).name or not path.is_file():
            raise ValueError(f'Expected a Release build of {name}')
        with path.open('rb') as stream:
            stream.seek(60)
            stream.seek(int.from_bytes(stream.read(4), 'little'))
            if stream.read(6) != b'PE\x00\x00\x64\x86':
                raise ValueError(f'Expected a Windows x64 binary for {name}')
    files['licenses/LICENSE'] = ROOT / 'LICENSE'
    files['licenses/sdk-lock.json'] = ROOT / 'scripts/sdk-lock.json'
    licenses = ROOT / '.deps/sdk/ucrt64/share/licenses/qt6-base'
    for name in ('LGPL-3.0-only.txt', 'GPL-3.0-only.txt'):
        files['licenses/' + name] = licenses / name
    output.mkdir(parents=True, exist_ok=True)
    entry = pack(output, dict(id='uxzview-3d', name='üxzView 3D (GLB / glTF)', version=version,
                              kind='image-tool', os='windows', arch='x86_64',
                              protocol='gltf-viewer-v1', entryPoint='bin/uxzView3D.exe'), files)
    asset = 'uxzView-3D.ixtool'
    (output / entry['packageUrl']).replace(output / asset)
    entry['packageUrl'] = f'https://github.com/micha42-dot/uxzView/releases/download/v{version}/{asset}'
    entry.pop('files')
    data = json.dumps(entry, ensure_ascii=True, separators=(',', ':'))
    (output / 'entry.json').write_text(data + '\n', encoding='ascii')
    (output / 'model_catalog.h').write_text(
        'static constexpr char modelCatalog[] = R"ix(' + data + ')ix";\n', encoding='ascii')


if __name__ == '__main__':
    build(Path(sys.argv[1]), sys.argv[2], *(Path(arg) for arg in sys.argv[3:]))
