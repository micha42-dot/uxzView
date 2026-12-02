"""Select public project sources; exclude SDKs, local notes and generated output."""
from pathlib import Path
from contextlib import contextmanager
import fnmatch
import json
import os
import shutil
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
POLICY = json.loads((ROOT / '.github/github-updater.json').read_text(encoding='utf-8'))
FOLDERS = tuple(POLICY['folders'])
PUBLIC_FILES = tuple(POLICY['files'])
PRIVATE = tuple(POLICY['exclude'])
SOURCE_MANIFEST = 'public-source-files.json'


@contextmanager
def staged_packages(destination):
    """Finish archives and checksum files before replacing the published copies."""
    destination.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.package-', dir=destination) as temporary:
        stage = Path(temporary)
        yield stage
        # Only publication needs serialization. Keep one inode for all writers;
        # the operating system releases its lock when the descriptor closes.
        with (destination / '.package.lock').open('a+b') as lock:
            if os.name == 'nt':
                import msvcrt
                lock.seek(0)
                msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)
            else:
                import fcntl
                fcntl.flock(lock, fcntl.LOCK_EX)
            _publish_packages(stage, destination)


def _publish_packages(stage, destination):
    assets = list(stage.iterdir())
    previous = stage / 'previous'
    previous.mkdir()
    for asset in assets:
        target = destination / asset.name
        if target.exists():
            backup = previous / asset.name
            try:
                backup.hardlink_to(target)
            except OSError:
                shutil.copy2(target, backup)
    published = []
    try:
        for asset in assets:
            target = destination / asset.name
            asset.replace(target)
            published.append(target)
    except OSError:
        for target in reversed(published):
            backup = previous / target.name
            if backup.exists():
                backup.replace(target)
            else:
                target.unlink()
        raise


def source_files(root=ROOT):
    root = root.resolve()
    if (root / '.git').exists():
        tree = subprocess.check_output(['git', 'ls-tree', '-r', '-z', 'HEAD'], cwd=root)
        names = [entry.split(b'\t', 1)[1].decode('utf-8') for entry in tree.split(b'\0')
                 if entry.startswith((b'100644 blob ', b'100755 blob '))]
        names.extend(PUBLIC_FILES)
    else:
        names = json.loads((root / SOURCE_MANIFEST).read_text(encoding='utf-8'))
        if not isinstance(names, list) or not all(isinstance(name, str) for name in names):
            raise ValueError('Invalid public source file manifest')
    missing = set(PUBLIC_FILES).difference(names)
    if missing:
        raise FileNotFoundError(f"Required public sources missing: {', '.join(sorted(missing))}")
    for name in sorted(set(names)):
        relative = Path(name)
        if (relative.anchor or not relative.parts or '..' in relative.parts or
                relative.as_posix() != name):
            raise ValueError(f'Invalid public source path: {name!r}')
        if name not in PUBLIC_FILES and (relative.parts[0] not in FOLDERS or
                any(fnmatch.fnmatchcase(name.casefold(), pattern.casefold()) for pattern in PRIVATE)):
            continue
        path = root / relative
        if not path.is_file() or path.resolve() != path:
            raise OSError(f'Public source is missing or redirected: {name}')
        yield path


def documentation_files(root=ROOT):
    """Use the same privacy rules for shipped documentation and source archives."""
    root = root.resolve()
    for path in source_files(root):
        relative = path.relative_to(root)
        # Root image assets explicitly selected by the public policy accompany
        # README.md in both installed documentation and source archives.
        if (len(relative.parts) == 1 and (path.suffix.lower() in {
                '.md', '.png', '.jpg', '.jpeg', '.svg', '.webp', '.gif', '.bmp'} or path.name == 'LICENSE')) or (
                relative.parts[0] == 'docs' and path.suffix == '.md'):
            yield path


def create_source_archive(destination: Path, prefix="uxzView-source/"):
    files = list(source_files())
    destination.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(destination, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        names = [path.relative_to(ROOT).as_posix() for path in files]
        for path, name in zip(files, names, strict=True):
            archive.write(path, prefix + name)
        archive.writestr(prefix + SOURCE_MANIFEST, json.dumps(names, ensure_ascii=False, indent=2) + '\n')
    return destination
