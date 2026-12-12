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


class MacLibrariesTests(unittest.TestCase):
    def install(self, log, status=1, runner='github-hosted', retry=0):
        # Replacing the mapping avoids deleting empty Git config values when
        # Python restores the process environment on Windows.
        with patch.object(ci.os, 'environ', {'CI_RUNNER_KIND': runner, 'RUNNER_OS': 'macOS'}), \
                patch.object(ci.subprocess, 'Popen') as popen, \
                patch.object(ci.subprocess, 'run') as run, patch('sys.stdout', io.StringIO()):
            process = popen.return_value.__enter__.return_value
            process.stdout = io.StringIO(log)
            process.returncode = status
            run.return_value.returncode = retry
            result = ci.main()
            self.assertEqual(popen.call_args.args[0], ci.INSTALL)
            return result, run.call_args_list

    def test_repairs_only_python_and_propagates_retry_status(self):
        for retry in (0, 7):
            self.assertEqual(self.install(CONFLICT, retry=retry), (retry, [
                call(['brew', 'link', '--overwrite', 'python@3.15'], check=True),
                call(ci.INSTALL),
            ]))

    def test_no_overwrite_on_success_other_errors_or_self_hosted(self):
        self.assertEqual(self.install('Done', status=0), (0, []))
        self.assertEqual(self.install(CONFLICT, runner='self-hosted'), (1, []))
        for log in ('Error: build failed', CONFLICT + 'Error: build failed',
                    CONFLICT.replace('python@3.15', 'other')):
            self.assertEqual(self.install(log, status=2), (2, []))
