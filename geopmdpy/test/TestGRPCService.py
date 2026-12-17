#!/usr/bin/env python3
#
#  Copyright (c) 2015 - 2026 Intel Corporation
#  SPDX-License-Identifier: BSD-3-Clause
#

import sys
import unittest
from unittest import mock
from signal import SIGTERM

# The protobuf modules are generated at build time, so mock them for import
_PB2_MODULES = {'geopmdpy.geopm_service_pb2': mock.MagicMock(),
                'geopmdpy.geopm_service_pb2_grpc': mock.MagicMock()}
_PB2_MODULES['geopmdpy.geopm_service_pb2_grpc'].GEOPMServiceServicer = object
_saved_modules = {name: sys.modules.get(name) for name in _PB2_MODULES}
sys.modules.update(_PB2_MODULES)
try:
    with mock.patch('cffi.FFI.dlopen', return_value=mock.MagicMock()):
        from geopmdpy import grpc_service
except ImportError:
    grpc_service = None
finally:
    for name, module in _saved_modules.items():
        if module is None:
            sys.modules.pop(name, None)
        else:
            sys.modules[name] = module

@unittest.skipIf(grpc_service is None, 'grpc or sdnotify not installed')
class TestGRPCService(unittest.TestCase):
    def setUp(self):
        with mock.patch('geopmdpy.service.PlatformService') as mock_platform_service, \
             mock.patch('geopmdpy.service.TopoService'):
            self._proxy = grpc_service.GEOPMServiceProxy()
        self._platform_service = mock_platform_service.return_value
        self._client_pid = 1234
        self._request = mock.MagicMock()
        self._request.session_key.name = f'geopm,{self._client_pid}'
        self._request.profile_name = 'profile_test'

    def test_get_profile_pids(self):
        self._platform_service.get_profile_pids.return_value = [5, 6]
        self._proxy.GetProfilePids(self._request, None)
        self._platform_service.get_profile_pids.assert_called_once_with(self._client_pid, 'profile_test')

    def test_pop_profile_region_names(self):
        self._platform_service.pop_profile_region_names.return_value = ['a', 'b']
        self._proxy.PopProfileRegionNames(self._request, None)
        self._platform_service.pop_profile_region_names.assert_called_once_with(self._client_pid, 'profile_test')

    def _run(self, wait_results, send_sigterm):
        events = []
        handlers = {}
        mock_server = mock.MagicMock()
        mock_server.stop.side_effect = lambda grace: events.append('server_stop') or mock.DEFAULT
        mock_proxy_proc = mock.MagicMock()
        mock_proxy_proc.__enter__.return_value = mock_proxy_proc
        mock_proxy_proc.terminate.side_effect = lambda: events.append('proxy_terminate')
        mock_geopm_proxy = mock.MagicMock()
        mock_geopm_proxy.close_all_sessions.side_effect = lambda: events.append('close_all_sessions')
        wait_iter = iter(wait_results)
        def wait_for_termination(timeout):
            if send_sigterm:
                handlers[SIGTERM](SIGTERM, None)
            return next(wait_iter)
        mock_server.wait_for_termination.side_effect = wait_for_termination
        with mock.patch('grpc.server', return_value=mock_server), \
             mock.patch('grpc.local_server_credentials'), \
             mock.patch('geopmdpy.grpc_service.GEOPMServiceProxy', return_value=mock_geopm_proxy), \
             mock.patch('geopmdpy.system_files.resolve_executable', return_value='/usr/bin/geopmd-proxy'), \
             mock.patch('subprocess.Popen', return_value=mock_proxy_proc), \
             mock.patch('os.path.exists', return_value=True), \
             mock.patch('geopmdpy.grpc_service.SystemdNotifier'), \
             mock.patch('signal.signal', side_effect=lambda signum, handler: handlers.update({signum: handler})):
            grpc_service.run()
        return events, mock_server, mock_geopm_proxy

    def test_run_sigterm(self):
        events, mock_server, mock_geopm_proxy = self._run([True, True], True)
        self.assertEqual(['proxy_terminate', 'server_stop', 'close_all_sessions'], events)
        mock_server.stop.assert_called_once_with(None)
        mock_server.stop.return_value.wait.assert_called_once_with()
        self.assertEqual(1, mock_server.wait_for_termination.call_count)
        mock_geopm_proxy.close_inactive_clients.assert_called_once_with()

    def test_run_server_terminated(self):
        events, mock_server, mock_geopm_proxy = self._run([True, False], False)
        self.assertEqual(['proxy_terminate'], events)
        mock_server.stop.assert_not_called()
        mock_geopm_proxy.close_all_sessions.assert_not_called()

if __name__ == '__main__':
    unittest.main()
