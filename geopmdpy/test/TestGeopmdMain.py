#!/usr/bin/env python3
#
#  Copyright (c) 2015 - 2026 Intel Corporation
#  SPDX-License-Identifier: BSD-3-Clause
#

import unittest
from unittest import mock
from signal import SIGTERM, SIGINT

with mock.patch('cffi.FFI.dlopen', return_value=mock.MagicMock()):
    from geopmdpy import __main__ as geopmd_main

class TestGeopmdMain(unittest.TestCase):
    def setUp(self):
        self._reset_globals()

    def tearDown(self):
        self._reset_globals()

    def _reset_globals(self):
        geopmd_main._bus = None
        geopmd_main._loop = None
        geopmd_main._service = None
        geopmd_main._signum = None

    def _run_main_dbus(self, signum):
        mock_loop = mock.MagicMock()
        mock_bus = mock.MagicMock()
        mock_service = mock.MagicMock()
        def loop_run():
            geopmd_main.term_handler(signum, None)
            # Cleanup is deferred until the loop returns
            mock_service.close_all_sessions.assert_not_called()
            mock_bus.disconnect.assert_not_called()
            mock_loop.quit.assert_called_once_with()
        mock_loop.run.side_effect = loop_run
        with mock.patch('geopmdpy.__main__.EventLoop', return_value=mock_loop), \
             mock.patch('geopmdpy.__main__.SystemMessageBus', return_value=mock_bus), \
             mock.patch('geopmdpy.__main__.RestorableFileWriter'), \
             mock.patch('geopmdpy.__main__.signal'), \
             mock.patch('geopmdpy.service.GEOPMService', return_value=mock_service), \
             mock.patch('os.path.exists', return_value=True), \
             mock.patch('os.unlink'):
            geopmd_main.main_dbus()
        mock_loop.run.assert_called_once_with()
        mock_bus.disconnect.assert_called_once_with()
        return mock_service

    def test_sigterm_closes_sessions_after_loop(self):
        mock_service = self._run_main_dbus(SIGTERM)
        mock_service.close_all_sessions.assert_called_once_with()

    def test_sigint_keeps_sessions(self):
        mock_service = self._run_main_dbus(SIGINT)
        mock_service.close_all_sessions.assert_not_called()

if __name__ == '__main__':
    unittest.main()
