"""Install native dependencies on GitHub's disposable macOS runners."""
import os
import re
import subprocess
import sys


# Use Homebrew's canonical name for the pkg-config formula.
FORMULAE = ('cmake', 'ninja', 'pkgconf', 'jpeg-turbo', 'exiv2', 'libtiff', 'libraw', 'little-cms2')


def missing_formulae():
    # With HOMEBREW_NO_INSTALL_UPGRADE, requesting an outdated package that
    # already exists on the runner can make the whole install exit with 1.
    output = subprocess.check_output(['brew', 'list', '--formula', '--versions'], text=True)
    installed = {fields[0] for line in output.splitlines() if len(fields := line.split()) >= 2}
    return [name for name in FORMULAE if name not in installed]


def already_installed(line):
    match = re.fullmatch(r'Error: (\S+) \S+ is already installed', line)
    return bool(match and match[1] in FORMULAE)


def python_link_conflict(log):
    errors = [line for line in log.splitlines() if line.startswith('Error:') and not already_installed(line)]
    if errors != ['Error: The `brew link` step did not complete successfully']:
        return None
    match = re.search(r'^  brew link --overwrite (python@3\.\d+)$', log, re.MULTILINE)
    if match and 'Could not symlink ' in log and 'already exists.' in log:
        return match[1]
    return None


def main():
    missing = missing_formulae()
    if not missing:
        return 0
    # Keep lengthy Intel source builds visible in the Actions log.
    lines = []
    with subprocess.Popen(['brew', 'install', *missing], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, errors='replace') as process:
        for line in process.stdout:
            print(line, end='', flush=True)
            lines.append(line)
    if process.returncode == 0:
        return 0

    # A formula can also have been installed as another formula's dependency
    # during this invocation. Verify the inventory before accepting that case.
    log = ''.join(lines)
    errors = [line for line in log.splitlines() if line.startswith('Error:')]
    if errors and all(map(already_installed, errors)):
        return process.returncode if missing_formulae() else 0

    # The runner image can already contain python.org and older Homebrew
    # symlinks. Never overwrite links on developer or self-hosted machines.
    formula = python_link_conflict(log)
    if (not formula or os.environ.get('CI_RUNNER_KIND') != 'github-hosted'
            or os.environ.get('RUNNER_OS') != 'macOS'):
        return process.returncode
    print(f'Repairing {formula} links on the hosted runner.', flush=True)
    subprocess.run(['brew', 'link', '--overwrite', formula], check=True)
    missing = missing_formulae()
    return subprocess.run(['brew', 'install', *missing]).returncode if missing else 0


if __name__ == '__main__':
    sys.exit(main())
