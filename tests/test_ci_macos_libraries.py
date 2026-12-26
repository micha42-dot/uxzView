"""Exercise the hosted macOS dependency step without invoking Homebrew."""
import io
import unittest
from unittest.mock import call, patch

from scripts import ci_macos_libraries as ci


CONFLICT = """Error: The `brew link` step did not complete successfully
The formula built, but is not symlinked into /usr/local
Could not symlink bin/idle3.15
Target /usr/local/bin/idle3.15
already exists. You may want to remove it:
  brew link --overwrite python@3.15
  brew link --overwrite python@3.15 --dry-run
"""


INSTALLED = """Error: cmake 4.4.3 is already installed
Warning: ninja 1.13.2 is already installed and up-to-date.
Error: pkgconf 3.0.6 is already installed
Error: jpeg-turbo 3.2.0 is already installed
Error: little-cms2 2.19.1 is already installed
"""
ALL = set(ci.FORMULAE)
INITIAL = ALL - {'exiv2', 'libraw'}
REPAIR = call(['brew', 'link', '--overwrite', 'python@3.15'], check=True)


class MacLibrariesTests(unittest.TestCase):
    def install(self, log, status=1, runner='github-hosted', retry=0, before=INITIAL, after=ALL,
                system='macOS'):
        def inventory(names):
            return ''.join(f'{name} 1.0\n' for name in sorted(names))

        inventories = [inventory(before), inventory(after)]
        # Replacing the mapping avoids deleting empty Git config values when
        # Python restores the process environment on Windows.
        with patch.object(ci.os, 'environ', {'CI_RUNNER_KIND': runner, 'RUNNER_OS': system}), \
                patch.object(ci.subprocess, 'check_output', side_effect=inventories) as listing, \
                patch.object(ci.subprocess, 'Popen') as popen, \
                patch.object(ci.subprocess, 'run') as run, patch('sys.stdout', io.StringIO()):
            process = popen.return_value.__enter__.return_value
            process.stdout = io.StringIO(log)
            process.returncode = status
            run.return_value.returncode = retry
            result = ci.main()
            self.assertEqual(listing.call_args, call(['brew', 'list', '--formula', '--versions'], text=True))
            if before == ALL:
                popen.assert_not_called()
            else:
                self.assertEqual(popen.call_args.args[0], ['brew', 'install', 'exiv2', 'libraw'])
            return result, run.call_args_list

    def test_skip_installed_and_handle_mixed_intel_log(self):
        self.assertEqual(self.install('', before=ALL), (0, []))
        self.assertEqual(self.install(INSTALLED + CONFLICT), (0, [REPAIR]))
        self.assertEqual(self.install(INSTALLED + CONFLICT, runner='self-hosted'), (1, []))
        self.assertEqual(self.install(INSTALLED + CONFLICT, system='Linux'), (1, []))

    def test_already_installed_requires_complete_inventory(self):
        self.assertEqual(self.install(INSTALLED), (0, []))
        self.assertEqual(self.install(INSTALLED, after=INITIAL), (1, []))
        self.assertEqual(self.install('Error: unrelated 1.0 is already installed\n' + CONFLICT), (1, []))

    def test_repairs_only_python_and_propagates_retry_status(self):
        for retry in (0, 7):
            self.assertEqual(self.install(CONFLICT, retry=retry, after=ALL - {'libraw'}), (retry, [
                REPAIR, call(['brew', 'install', 'libraw']),
            ]))

    def test_no_overwrite_on_success_other_errors_or_self_hosted(self):
        self.assertEqual(self.install('Done', status=0), (0, []))
        self.assertEqual(self.install(CONFLICT, runner='self-hosted'), (1, []))
        for log in ('Error: build failed', CONFLICT + 'Error: build failed',
                    INSTALLED + CONFLICT + 'Error: build failed', 'no diagnostic',
                    CONFLICT.replace('python@3.15', 'other')):
            self.assertEqual(self.install(log, status=2), (2, []))
