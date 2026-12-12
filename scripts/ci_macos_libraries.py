"""Install native dependencies on GitHub's disposable macOS runners."""
import os
import re
import subprocess
import sys


INSTALL = ['brew', 'install', 'cmake', 'ninja', 'pkg-config', 'jpeg-turbo',
           'exiv2', 'libtiff', 'libraw', 'little-cms2']


def python_link_conflict(log):
    errors = [line for line in log.splitlines() if line.startswith('Error:')]
    if errors != ['Error: The `brew link` step did not complete successfully']:
        return None
    match = re.search(r'^  brew link --overwrite (python@3\.\d+)$', log, re.MULTILINE)
    if match and 'Could not symlink ' in log and 'already exists.' in log:
        return match[1]
    return None


def main():
    # Keep lengthy Intel source builds visible in the Actions log.
    lines = []
    with subprocess.Popen(INSTALL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors='replace') as process:
        for line in process.stdout:
            print(line, end='', flush=True)
            lines.append(line)
    if process.returncode == 0:
        return 0

    # The runner image can already contain python.org and older Homebrew
    # symlinks. Never overwrite links on developer or self-hosted machines.
    formula = python_link_conflict(''.join(lines))
    if (not formula or os.environ.get('CI_RUNNER_KIND') != 'github-hosted'
            or os.environ.get('RUNNER_OS') != 'macOS'):
        return process.returncode
    print(f'Retrying Homebrew after repairing {formula} links on the hosted runner.', flush=True)
    subprocess.run(['brew', 'link', '--overwrite', formula], check=True)
    return subprocess.run(INSTALL).returncode


if __name__ == '__main__':
    sys.exit(main())
