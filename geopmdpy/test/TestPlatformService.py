#!/usr/bin/env python3
#
#  Copyright (c) 2015 - 2026 Intel Corporation
#  SPDX-License-Identifier: BSD-3-Clause
#

import os
import unittest
import re
import psutil
import copy
import math
import subprocess
from unittest import mock
import tempfile
from io import StringIO
from geopmdpy.system_files import GEOPM_SERVICE_LOG_REQUEST
with mock.patch('cffi.FFI.dlopen', return_value=mock.MagicMock()):
    from geopmdpy.system_files import ActiveSessions, AccessLists, WriteLock

# Patch dlopen to allow the tests to run when there is no build
with mock.patch('cffi.FFI.dlopen', return_value=mock.MagicMock()):
    from geopmdpy.service import PlatformService
    from geopmdpy.service import TopoService

class TestPlatformService(unittest.TestCase):
    def setUp(self):
        self._test_name = 'TestPlatformService'
        self._RUN_PATH = tempfile.TemporaryDirectory('{}_run'.format(self._test_name))
        os.chmod(self._RUN_PATH.name, 0o711)
        self._mock_active_sessions = mock.create_autospec(ActiveSessions)
        self._mock_active_sessions.get_clients.return_value = []
        self._check_client_active_err_msg = "Injected error"
        self._mock_active_sessions.check_client_active.side_effect = \
            RuntimeError(self._check_client_active_err_msg) # Until open_mock_session is called
        self._mock_active_sessions.is_client_active.return_value = False
        self._mock_access_lists = mock.create_autospec(AccessLists)
        self._mock_write_lock = mock.create_autospec(WriteLock)
        self._mock_write_lock.try_lock.return_value = None
        self._mock_write_lock.unlock.return_value = None
        self._mock_write_lock.__enter__.return_value = copy.copy(self._mock_write_lock)

        with mock.patch('geopmdpy.system_files.ActiveSessions', return_value=self._mock_active_sessions), \
             mock.patch('geopmdpy.system_files.AccessLists', return_value=self._mock_access_lists), \
             mock.patch('geopmdpy.system_files.WriteLock', return_value=self._mock_write_lock):
            self._platform_service = PlatformService()

        self._platform_service._RUN_PATH = self._RUN_PATH.name
        self._platform_service._active_sessions._RUN_PATH = self._RUN_PATH.name
        self._session_file_format = os.path.join(self._RUN_PATH.name, 'session-{client_pid}.json')

    def tearDown(self):
        self._RUN_PATH.cleanup()

    def test_close_already_closed(self):
        # We already have two independent components with the session.
        client_pid = -999
        self.open_mock_session('user_name', client_pid, True, 2)  # 2
        self._mock_active_sessions.is_client_active.return_value = False
        with mock.patch('sys.stderr.write') as mock_stderr, \
             mock.patch('geopmdpy.service.PlatformService._close_session_completely') as mock_close_sess:
            self._platform_service.close_session(client_pid, client_pid) # error here
            mock_stderr.assert_called_with(f"Warning: <geopm-service>: Operation 'PlatformCloseSession' not allowed without an open session. Client PID: {client_pid}\n")
            mock_close_sess.assert_called_with(client_pid)

    def test_read_already_closed(self):
        # We already have two independent components with the session.
        client_pid = -999
        self.open_mock_session('user_name', client_pid, True, 2)  # 2
        self._platform_service.close_session(client_pid, client_pid)              # 1
        self._platform_service.close_session(client_pid, client_pid)              # 0
        self._platform_service._active_sessions.check_client_active = mock.MagicMock(side_effect=RuntimeError)
        self._platform_service._active_sessions.is_client_active = mock.MagicMock(return_value=False)
        with mock.patch('sys.stderr.write') as mock_stderr:
            value = self._platform_service.read_signal(client_pid, 'CPU_FREQUENCY', 0, 0) # error here
            mock_stderr.assert_called_with(f"Warning: <geopm-service>: Operation 'PlatformReadSignal' not allowed without an open session. Client PID: {client_pid}\n")
            self.assertTrue(math.isnan(value))

    def test_get_signal_info(self):
        signals = ['energy', 'frequency', 'power']
        descriptions = ['desc0', 'desc1', 'desc2']
        domains = [0, 1, 2]
        infos = [(0, 0, 0), (1, 1, 1), (2, 2, 2)]

        expected_result = list(zip(signals, descriptions, domains))
        for idx in range(len(expected_result)):
            expected_result[idx] = expected_result[idx] + infos[idx]

        with mock.patch('geopmdpy.pio.signal_description', side_effect=descriptions) as mock_desc, \
             mock.patch('geopmdpy.pio.signal_domain_type', side_effect=domains) as mock_dom, \
             mock.patch('geopmdpy.pio.signal_info', side_effect=infos) as mock_inf:

            signal_info = self._platform_service.get_signal_info(signals)
            self.assertEqual(expected_result, signal_info)

            calls = [mock.call(cc) for cc in signals]
            mock_desc.assert_has_calls(calls)
            mock_dom.assert_has_calls(calls)
            mock_inf.assert_has_calls(calls)

    def test_get_control_info(self):
        controls = ['fan', 'frequency', 'power']
        descriptions = ['desc0', 'desc1', 'desc2']
        domains = [0, 1, 2]
        expected_result = list(zip(controls, descriptions, domains))

        with mock.patch('geopmdpy.pio.control_description', side_effect=descriptions) as mock_desc, \
             mock.patch('geopmdpy.pio.control_domain_type', side_effect=domains) as mock_dom:

            control_info = self._platform_service.get_control_info(controls)
            self.assertEqual(expected_result, control_info)

            calls = [mock.call(cc) for cc in controls]
            mock_desc.assert_has_calls(calls)
            mock_dom.assert_has_calls(calls)

    def test_lock_control(self):
        err_msg = 'PlatformService: Implementation incomplete'
        with self.assertRaisesRegex(NotImplementedError, err_msg):
            self._platform_service.lock_control(123)

    def test_unlock_control(self):
        err_msg = 'PlatformService: Implementation incomplete'
        with self.assertRaisesRegex(NotImplementedError, err_msg):
            self._platform_service.unlock_control(123)

    def test_open_session_twice(self):
        self.open_mock_session('')

    def _gen_session_data_helper(self, client_pid, reference_count):
        signals_default = ['energy', 'frequency']
        controls_default = ['controls', 'geopm', 'named', 'power']

        watch_id = 888
        session_data = {'client_pid': client_pid,
                        'reference_count': reference_count,
                        'mode': 'r',
                        'signals': signals_default,
                        'controls': controls_default,
                        'watch_id': watch_id}
        return session_data

    def open_mock_session(self, session_user, client_pid=-999, active=True, reference_count=1):

        session_data = self._gen_session_data_helper(client_pid, reference_count)
        client_pid = session_data['client_pid']
        reference_count = session_data['reference_count']
        watch_id = session_data['watch_id']
        signals = session_data['signals']
        controls = session_data['controls']

        self._mock_active_sessions.is_client_active.return_value = active
        self._mock_active_sessions.get_controls.return_value = controls
        self._mock_active_sessions.get_signals.return_value = signals
        self._mock_active_sessions.get_reference_count.return_value = reference_count
        self._mock_active_sessions.get_watch_id.return_value = watch_id
        self._mock_active_sessions.get_batch_server.return_value = None
        self._mock_active_sessions.remove_client.return_value = session_data

        self._mock_access_lists.get_user_access.return_value = (signals, controls)

        with mock.patch('geopmdpy.system_files.AccessLists._get_user_groups', return_value=[]), \
             mock.patch('geopmdpy.service.PlatformService._watch_client', return_value=watch_id):

            self._platform_service.open_session(session_user, client_pid)

            self._mock_active_sessions.is_client_active.assert_called_with(client_pid)
            if not active:
                self._mock_active_sessions.add_client.assert_called_with(client_pid, signals, controls, watch_id)
                self._mock_access_lists.get_user_access.assert_called()
            else:
                self._mock_active_sessions.add_client.assert_not_called()


        self._mock_active_sessions.check_client_active.side_effect = None # session is now active
        self._platform_service._active_sessions.is_client_active.return_value=True

        return session_data

    def test_open_session(self):
        self.open_mock_session('')

    def test_close_session_invalid(self):
        client_pid = 999
        self._platform_service._active_sessions.is_client_active = mock.MagicMock(side_effect=psutil.NoSuchProcess(pid=client_pid, name='Mock Name', msg='Mock Message'))
        with mock.patch('sys.stderr.write') as mock_stderr, \
             mock.patch('geopmdpy.service.PlatformService._close_session_completely') as mock_close_sess:
            self._platform_service.close_session(client_pid, client_pid)
            mock_stderr.assert_called_with(f"Warning: <geopm-service>: Operation 'PlatformCloseSession' not allowed without an open session. Client PID: {client_pid}\n")
            mock_close_sess.assert_called_with(client_pid)

    def test_close_session_read(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        watch_id = session_data['watch_id']

        self._mock_active_sessions.get_clients = mock.MagicMock(return_value=[client_pid])
        with mock.patch('gi.repository.GLib.source_remove', return_value=[]) as mock_source_remove, \
             mock.patch('geopmdpy.pio.read_signal', return_value = 42.024) as mock_read_signal, \
             mock.patch('os.getsid', return_value=client_pid) as mock_getsid, \
             mock.patch('geopmdpy.pio.restore_control_dir', return_value=[]) as mock_restore_control_dir, \
             mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=True) as mock_has_admin, \
             mock.patch('shutil.rmtree', return_value=[]) as mock_rmtree:
            actual = self._platform_service.read_signal(client_pid, 'energy', 'board', 0)
            mock_read_signal.assert_called_once_with('energy', 'board', 0)
            self.assertEqual(mock_read_signal.return_value, actual)
            self.assertEqual((['energy'], []), self._platform_service.get_group_access(GEOPM_SERVICE_LOG_REQUEST, client_pid))
            self._platform_service.close_session(client_pid, client_pid)
            mock_restore_control_dir.assert_not_called()
            mock_rmtree.assert_not_called()
            mock_source_remove.assert_called_once_with(watch_id)
            mock_has_admin.assert_called_once_with(client_pid)
            self._mock_active_sessions.remove_client.assert_called_once_with(client_pid)

    def test_close_session_write(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        watch_id = session_data['watch_id']
        self._mock_write_lock.try_lock.return_value = client_pid
        self._mock_active_sessions.get_clients = mock.MagicMock(return_value=[client_pid])
        with mock.patch('geopmdpy.pio.save_control_dir') as mock_save_control_dir, \
             mock.patch('geopmdpy.pio.write_control') as mock_write_control, \
             mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=True) as mock_has_admin, \
             mock.patch('os.getsid', return_value=client_pid) as mock_getsid:
            self._platform_service.write_control(client_pid, 'geopm', 'board', 0, 42.024)
            mock_save_control_dir.assert_called_once()
            mock_write_control.assert_called_once_with('geopm', 'board', 0, 42.024)
            self.assertEqual(([], ['geopm']), self._platform_service.get_group_access(GEOPM_SERVICE_LOG_REQUEST, client_pid))
            mock_has_admin.assert_called_once_with(client_pid)

        with mock.patch('gi.repository.GLib.source_remove', return_value=[]) as mock_source_remove, \
             mock.patch('geopmdpy.pio.restore_control_dir', return_value=[]) as mock_restore_control_dir, \
             mock.patch('os.getsid', return_value=client_pid) as mock_getsid:
            self._platform_service.close_session(client_pid, client_pid)
            mock_restore_control_dir.assert_called_once()
            save_dir = os.path.join(self._platform_service._RUN_PATH,
                                    self._platform_service._SAVE_DIR)
            mock_source_remove.assert_called_once_with(watch_id)
            session_file = self._session_file_format.format(client_pid=client_pid)
            self.assertFalse(os.path.exists(session_file))

    def test_close_session_batch(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        batch_pid = 1234
        self._mock_active_sessions.get_clients.return_value = [client_pid]
        self._mock_active_sessions.get_batch_server.return_value = batch_pid
        with mock.patch('gi.repository.GLib.source_remove'), \
             mock.patch.object(self._platform_service, '_terminate_batch_server') as mock_terminate:
            self._platform_service.close_session(client_pid, client_pid)
        mock_terminate.assert_called_once_with(client_pid, batch_pid)
        # Remove the batch server files before the session record
        calls = self._mock_active_sessions.mock_calls
        self.assertLess(calls.index(mock.call.remove_batch_server(client_pid)),
                        calls.index(mock.call.remove_client(client_pid)))

    def test_close_session_batch_not_stopped(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        watch_id = session_data['watch_id']
        new_watch_id = watch_id + 1
        self._mock_active_sessions.get_clients.return_value = [client_pid]
        self._mock_active_sessions.get_batch_server.return_value = 1234
        with mock.patch('gi.repository.GLib.source_remove') as mock_source_remove, \
             mock.patch.object(self._platform_service, '_terminate_batch_server',
                               side_effect=RuntimeError('did not exit after SIGKILL')), \
             mock.patch.object(self._platform_service, '_watch_client',
                               return_value=new_watch_id) as mock_watch_client, \
             self.assertRaisesRegex(RuntimeError, 'did not exit after SIGKILL'):
            self._platform_service.close_session(client_pid, client_pid)
        # The client is watched again so that closing the session is retried
        mock_source_remove.assert_called_once_with(watch_id)
        mock_watch_client.assert_called_once_with(client_pid)
        self._mock_active_sessions.set_watch_id.assert_called_once_with(client_pid, new_watch_id)
        self._mock_active_sessions.remove_batch_server.assert_not_called()
        self._mock_active_sessions.remove_client.assert_not_called()

    def test_start_batch_invalid(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        watch_id = session_data['watch_id']

        valid_signals = session_data['signals']
        signal_config = [(0, 0, sig) for sig in valid_signals]

        valid_controls = session_data['controls']
        bogus_controls = [(0, 0, 'invalid_frequency'), (0, 0, 'invalid_energy')]
        control_config = [(0, 0, con) for con in valid_controls]
        control_config.extend(bogus_controls)

        err_msg = re.escape('Requested controls that are not in allowed list: {}' \
                            .format(sorted({bc[2] for bc in bogus_controls})))

        with self.assertRaisesRegex(RuntimeError, err_msg):
            self._platform_service.start_batch(client_pid, signal_config,
                                               control_config)

        bogus_signals = [(0, 0, 'invalid_uncore'), (0, 0, 'invalid_power')]
        signal_config.extend(bogus_signals)

        err_msg = re.escape('Requested signals that are not in allowed list: {}' \
                            .format(sorted({bs[2] for bs in bogus_signals})))
        with self.assertRaisesRegex(RuntimeError, err_msg):
            self._platform_service.start_batch(client_pid, signal_config,
                                               control_config)

    def test_start_batch_write_blocked(self):
        """Write mode batch server will not start when write lock is held

        This test calls write_control without a session leader, and then a
        different PID tries to create a write mode batch server with a session
        leader.  This request should fail.

        """
        client_pid = 999
        client_sid = 333
        other_pid = 666
        control_name = 'geopm'
        domain = 7
        domain_idx = 42
        setting = 777
        session_data = self.open_mock_session('other', other_pid)

        mock_pwuid = mock.MagicMock()
        self._mock_write_lock.try_lock.return_value = other_pid
        with mock.patch('geopmdpy.pio.write_control', return_value=[]) as mock_write_control, \
             mock.patch('geopmdpy.pio.save_control_dir'), \
             mock.patch('os.getsid', return_value=other_pid) as mock_getsid:
            self._platform_service.write_control(other_pid, control_name, domain, domain_idx, setting)
            mock_write_control.assert_called_once_with(control_name, domain, domain_idx, setting)

        session_data = self.open_mock_session('', client_pid)
        valid_signals = session_data['signals']
        valid_controls = session_data['controls']
        signal_config = [(0, 0, sig) for sig in valid_signals]
        control_config = [(0, 0, con) for con in valid_controls]
        mock_pwuid.pw_name = 'test_user'
        err_msg = f'The PID {client_pid} requested write access, but the geopm service already has write mode client with PID or SID of {abs(other_pid)}'

        with self.assertRaisesRegex(RuntimeError, err_msg), \
             mock.patch('geopmdpy.pio.start_batch_server', return_value = (2345, "2345")), \
             mock.patch('os.getsid', return_value=client_sid) as mock_getsid, \
             mock.patch('pwd.getpwuid', return_value=mock_pwuid) as mock_getpwuid, \
             mock.patch('psutil.pid_exists', return_value=True) as mock_pid_exists:
            self._platform_service.start_batch(client_pid, signal_config,
                                               control_config)

    def test_start_batch(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        watch_id = session_data['watch_id']

        valid_signals = sorted(session_data['signals'])
        valid_controls = sorted(session_data['controls'])
        signal_config = [(0, 0, sig) for sig in valid_signals]
        control_config = [(0, 0, con) for con in valid_controls]

        expected_result = (1234, "1234")

        self._mock_write_lock.try_lock.return_value = client_pid
        mock_subp = mock.MagicMock()
        mock_subp.pid = 1234
        mock_subp.stdout = StringIO("1234")
        mock_subp.returncode = 0
        mock_subp.communicate = mock.MagicMock(return_value=(None, StringIO()))
        with mock.patch('geopmdpy.system_files.resolve_executable', return_value='/usr/bin/geopmbatch') as mock_resolve, \
             mock.patch('subprocess.Popen', return_value=mock_subp) as mock_popen, \
             mock.patch('os.getsid', return_value=client_pid) as mock_getsid:
            actual_result = self._platform_service.start_batch(client_pid, signal_config,
                                                               control_config)
        mock_resolve.assert_called_once_with('geopmbatch')
        mock_popen.assert_called_once()
        self.assertEqual(['/usr/bin/geopmbatch', str(client_pid)], mock_popen.call_args[0][0])
        self.assertEqual(expected_result, actual_result,
                         msg='start_batch() did not pass back correct result')

        save_dir = os.path.join(self._platform_service._RUN_PATH,
                                self._platform_service._SAVE_DIR)
        self.assertTrue(os.path.isdir(save_dir),
                        msg = 'Directory does not exist: {}'.format(save_dir))

        self._mock_active_sessions.get_batch_server.return_value = expected_result[0]
        with mock.patch('geopmdpy.pio.stop_batch_server', return_value=[]) as mock_stop_batch_server, \
             mock.patch('psutil.pid_exists', return_value=True) as mock_pid_exists:
            self._platform_service.stop_batch(client_pid, expected_result[0])
            mock_stop_batch_server.assert_called_once_with(expected_result[0])
        self._mock_active_sessions.set_batch_server.assert_called_once_with(client_pid, expected_result[0])
        self._mock_active_sessions.remove_batch_server.assert_called_once_with(client_pid)
        mock_subp.communicate.assert_called_once_with(
            timeout=self._platform_service._BATCH_STOP_TIMEOUT_SEC)
        with mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=True) as mock_has_admin:
            self.assertEqual((valid_signals, valid_controls), self._platform_service.get_group_access(GEOPM_SERVICE_LOG_REQUEST, client_pid))
            mock_has_admin.assert_called_once_with(client_pid)

    def test_stop_batch_invalid(self):
        with mock.patch('sys.stderr.write') as mock_stderr:
            self._platform_service.stop_batch('', '')
            mock_stderr.assert_called_with("Warning: <geopm-service>: StopBatchServer called with non-integer client_pid: ''\n")

    def test_stop_batch_wrong_server(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        server_pid = 1234
        for actual_pid in (None, server_pid):
            self._mock_active_sessions.get_batch_server.return_value = actual_pid
            err_msg = f'batch server PID for the session is {actual_pid}'
            with mock.patch('geopmdpy.pio.stop_batch_server') as mock_stop_batch_server, \
                 self.assertRaisesRegex(RuntimeError, err_msg):
                self._platform_service.stop_batch(client_pid, server_pid + 1)
            mock_stop_batch_server.assert_not_called()
            self._mock_active_sessions.remove_batch_server.assert_not_called()

    def test_stop_batch_kill(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        server_pid = 1234
        timeout = self._platform_service._BATCH_STOP_TIMEOUT_SEC
        self._mock_active_sessions.get_batch_server.return_value = server_pid
        mock_subp = mock.MagicMock()
        mock_subp.returncode = -9

        # Signaling the server fails: kill it before waiting for it
        self._platform_service._batch_subp[server_pid] = mock_subp
        with mock.patch('geopmdpy.pio.stop_batch_server', side_effect=RuntimeError('EAGAIN')), \
             mock.patch('sys.stderr.write'):
            self._platform_service.stop_batch(client_pid, server_pid)
        self.assertEqual([mock.call.kill(), mock.call.communicate(timeout=timeout)],
                         mock_subp.mock_calls)
        self.assertEqual({}, self._platform_service._batch_subp)

        # The server does not exit after it is signaled: kill it
        mock_subp.reset_mock()
        mock_subp.communicate.side_effect = [
            subprocess.TimeoutExpired('geopmbatch', timeout), (None, None)]
        self._platform_service._batch_subp[server_pid] = mock_subp
        with mock.patch('geopmdpy.pio.stop_batch_server'), \
             mock.patch('sys.stderr.write'):
            self._platform_service.stop_batch(client_pid, server_pid)
        self.assertEqual([mock.call.communicate(timeout=timeout),
                          mock.call.kill(), mock.call.communicate(timeout=timeout)],
                         mock_subp.mock_calls)
        self.assertEqual({}, self._platform_service._batch_subp)

        # The server does not exit after SIGKILL: keep its records
        mock_subp.reset_mock()
        mock_subp.communicate.side_effect = subprocess.TimeoutExpired('geopmbatch', timeout)
        self._platform_service._batch_subp[server_pid] = mock_subp
        self._mock_active_sessions.remove_batch_server.reset_mock()
        with mock.patch('geopmdpy.pio.stop_batch_server'), \
             mock.patch('sys.stderr.write'), \
             self.assertRaisesRegex(RuntimeError, 'did not exit after SIGKILL'):
            self._platform_service.stop_batch(client_pid, server_pid)
        self.assertEqual({server_pid: mock_subp}, self._platform_service._batch_subp)
        self._mock_active_sessions.remove_batch_server.assert_not_called()

    def test_stop_batch_recovered(self):
        # A batch server started before the service restarted
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        server_pid = 1234
        timeout = self._platform_service._BATCH_STOP_TIMEOUT_SEC
        self._mock_active_sessions.get_batch_server.return_value = server_pid
        mock_proc = mock.MagicMock()
        mock_proc.cmdline.return_value = ['/usr/bin/geopmbatch', str(client_pid)]

        # The server exits after it is signaled
        with mock.patch('psutil.Process', return_value=mock_proc) as mock_process, \
             mock.patch('geopmdpy.pio.stop_batch_server') as mock_stop_batch_server:
            self._platform_service.stop_batch(client_pid, server_pid)
        mock_process.assert_called_once_with(server_pid)
        mock_stop_batch_server.assert_called_once_with(server_pid)
        self.assertEqual([mock.call.cmdline(), mock.call.wait(timeout)],
                         mock_proc.mock_calls)
        self._mock_active_sessions.remove_batch_server.assert_called_once_with(client_pid)

        # The server does not exit after SIGKILL: keep its record
        mock_proc.reset_mock()
        mock_proc.wait.side_effect = psutil.TimeoutExpired(timeout)
        self._mock_active_sessions.remove_batch_server.reset_mock()
        with mock.patch('psutil.Process', return_value=mock_proc), \
             mock.patch('geopmdpy.pio.stop_batch_server'), \
             mock.patch('sys.stderr.write'), \
             self.assertRaisesRegex(RuntimeError, 'did not exit after SIGKILL'):
            self._platform_service.stop_batch(client_pid, server_pid)
        self.assertEqual([mock.call.cmdline(), mock.call.wait(timeout),
                          mock.call.kill(), mock.call.wait(timeout)],
                         mock_proc.mock_calls)
        self._mock_active_sessions.remove_batch_server.assert_not_called()

        # The PID now belongs to another process: do not signal it
        mock_proc.reset_mock()
        mock_proc.wait.side_effect = None
        for cmdline in (['/usr/bin/sleep', str(client_pid)], []):
            mock_proc.cmdline.return_value = cmdline
            with mock.patch('psutil.Process', return_value=mock_proc), \
                 mock.patch('geopmdpy.pio.stop_batch_server') as mock_stop_batch_server:
                self._platform_service.stop_batch(client_pid, server_pid)
            mock_stop_batch_server.assert_not_called()
        mock_proc.kill.assert_not_called()

        # The server already exited
        with mock.patch('psutil.Process', side_effect=psutil.NoSuchProcess(server_pid)), \
             mock.patch('geopmdpy.pio.stop_batch_server') as mock_stop_batch_server:
            self._platform_service.stop_batch(client_pid, server_pid)
        mock_stop_batch_server.assert_not_called()

    def test_start_batch_server_exits(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        signal_config = [(0, 0, sig) for sig in session_data['signals']]
        mock_subp = mock.MagicMock()
        mock_subp.pid = 1234
        mock_subp.stdout = StringIO('')
        mock_subp.returncode = 255
        with mock.patch('geopmdpy.system_files.resolve_executable', return_value='/usr/bin/geopmbatch'), \
             mock.patch('subprocess.Popen', return_value=mock_subp), \
             self.assertRaisesRegex(RuntimeError, 'exited during start up with exit code: 255'):
            self._platform_service.start_batch(client_pid, signal_config, [])
        mock_subp.communicate.assert_called_once_with()
        self._mock_active_sessions.set_batch_server.assert_not_called()
        self.assertEqual({}, self._platform_service._batch_subp)

        mock_subp.stdin.write.side_effect = BrokenPipeError()
        mock_subp.communicate.reset_mock()
        with mock.patch('geopmdpy.system_files.resolve_executable', return_value='/usr/bin/geopmbatch'), \
             mock.patch('subprocess.Popen', return_value=mock_subp), \
             self.assertRaisesRegex(RuntimeError, 'exited during start up'):
            self._platform_service.start_batch(client_pid, signal_config, [])
        mock_subp.communicate.assert_called_once_with()
        self._mock_active_sessions.set_batch_server.assert_not_called()
        self.assertEqual({}, self._platform_service._batch_subp)

    def test_read_signal_invalid(self):
        with mock.patch('sys.stderr.write') as mock_stderr, \
             mock.patch('geopmdpy.service.PlatformService._close_session_completely') as mock_close_sess:
            value = self._platform_service.read_signal('', '', '', '')
            mock_stderr.assert_called_with(f"Warning: <geopm-service>: Operation 'PlatformReadSignal' not allowed without an open session. Client PID: \n")
            mock_close_sess.assert_called_with('')

        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']

        signal_name = 'geopm'
        err_msg = 'Requested signal that is not in allowed list: {}'.format(signal_name)

        with mock.patch('sys.stderr.write') as mock_stderr:
            result = self._platform_service.read_signal(client_pid, signal_name, '', '')
            mock_stderr.assert_called_with("Warning: <geopm-service>: Requested signal that is not in allowed list: 'geopm'\n")
        self.assertTrue(math.isnan(result))

    def test_read_signal(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']

        signal_name = 'energy'
        domain = 7
        domain_idx = 42
        with mock.patch('geopmdpy.pio.read_signal', return_value=[]) as rs:
            self._platform_service.read_signal(client_pid, signal_name, domain, domain_idx)
            rs.assert_called_once_with(signal_name, domain, domain_idx)

    def test_write_control_invalid(self):
        with mock.patch('sys.stderr.write') as mock_stderr:
            self._platform_service.write_control(-1, '', '', '', '')
            mock_stderr.assert_called_with(f"Warning: <geopm-service>: Operation 'PlatformWriteControl' not allowed without an open session. Client PID: -1\n")

        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']

        control_name = 'energy'
        err_msg = 'Requested control that is not in allowed list: {}'.format(control_name)
        with self.assertRaisesRegex(RuntimeError, err_msg):
            self._platform_service.write_control(client_pid, control_name, '', '', '')

    def test_write_control(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']

        self._mock_write_lock.try_lock.return_value = client_pid
        control_name = 'geopm'
        domain = 7
        domain_idx = 42
        setting = 777
        with mock.patch('geopmdpy.pio.write_control', return_value=[]) as mock_write_control, \
             mock.patch('geopmdpy.pio.save_control_dir'), \
             mock.patch('os.getsid', return_value=client_pid) as mock_getsid:
            self._platform_service.write_control(client_pid, control_name, domain, domain_idx, setting)
            mock_write_control.assert_called_once_with(control_name, domain, domain_idx, setting)

    def test_restore_already_closed(self):
        client_pid = -999
        self.open_mock_session('user_name', client_pid, True, 2)  # 2
        self._platform_service.close_session(client_pid, client_pid)  # 1
        self._platform_service.close_session(client_pid, client_pid)  # 0
        self._platform_service._active_sessions.is_client_active = mock.MagicMock(side_effect=psutil.NoSuchProcess(pid=client_pid, name='Mock Name', msg='Mock Message'))
        with mock.patch('sys.stderr.write') as mock_stderr, \
             mock.patch('geopmdpy.service.PlatformService._close_session_completely') as mock_close_sess:
            self._platform_service.restore_control(client_pid)
            mock_stderr.assert_called_with(f"Warning: <geopm-service>: Operation 'PlatformRestoreControl' not allowed without an open session. Client PID: {client_pid}\n")
            mock_close_sess.assert_called_with(client_pid)

    def test_restore_write_blocked(self):
        client_pid = 999
        client_sid = 333
        other_pid = 666
        control_name = 'geopm'
        domain = 7
        domain_idx = 42
        setting = 777

        self.open_mock_session('other', other_pid)
        with mock.patch('geopmdpy.pio.write_control', return_value=[]) as mock_write_control, \
             mock.patch('geopmdpy.pio.save_control_dir'), \
             mock.patch('os.getsid', return_value=other_pid):
            self._platform_service.write_control(other_pid, control_name, domain, domain_idx, setting)
            mock_write_control.assert_called_once_with(control_name, domain, domain_idx, setting)

        self.open_mock_session('', client_pid)
        mock_pwuid = mock.MagicMock()
        mock_pwuid.pw_name = 'test_user'
        self._mock_write_lock.try_lock.return_value = other_pid
        err_msg = f'The PID {client_pid} requested to restore controls, but it does not have a write mode session'
        with self.assertRaisesRegex(RuntimeError, err_msg), \
             mock.patch('geopmdpy.pio.restore_control_dir') as mock_restore_control_dir, \
             mock.patch('os.getsid', return_value=client_sid), \
             mock.patch('pwd.getpwuid', return_value=mock_pwuid), \
             mock.patch('psutil.pid_exists', return_value=True):
            self._platform_service.restore_control(client_pid)
        mock_restore_control_dir.assert_not_called()

    def _hold_write_lock(self, pid):
        with WriteLock(self._RUN_PATH.name) as lock:
            lock.try_lock(pid)

    def _get_write_lock(self):
        with WriteLock(self._RUN_PATH.name) as lock:
            return lock.try_lock()

    def test_restore_control_no_write_session(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        err_msg = f'The PID {client_pid} requested to restore controls, but it does not have a write mode session'
        with self.assertRaisesRegex(RuntimeError, err_msg), \
             mock.patch('geopmdpy.pio.save_control_dir') as mock_save_control_dir, \
             mock.patch('geopmdpy.pio.restore_control_dir') as mock_restore_control_dir, \
             mock.patch('os.getsid', return_value=client_pid):
            self._platform_service.restore_control(client_pid)
        mock_save_control_dir.assert_not_called()
        mock_restore_control_dir.assert_not_called()
        self.assertIsNone(self._get_write_lock())
        self.assertIsNone(self._platform_service._write_pid)

    def test_restore_control(self):
        session_data = self.open_mock_session('')
        client_pid = session_data['client_pid']
        self._hold_write_lock(client_pid)
        with mock.patch('geopmdpy.pio.save_control_dir') as mock_save_control_dir, \
             mock.patch('os.getsid', return_value=client_pid), \
             mock.patch('geopmdpy.pio.restore_control_dir') as mock_restore_control_dir:
            self._platform_service.restore_control(client_pid)
            save_dir = os.path.join(self._platform_service._RUN_PATH,
                                    self._platform_service._SAVE_DIR)
            mock_restore_control_dir.assert_called_once_with(save_dir)
            mock_save_control_dir.assert_not_called()

    def test_restore_control_session_leader(self):
        client_pid = 999
        client_sid = 333
        self.open_mock_session('', client_pid)
        self._hold_write_lock(client_sid)
        with mock.patch('geopmdpy.pio.restore_control_dir') as mock_restore_control_dir, \
             mock.patch('os.getsid', return_value=client_sid), \
             self._mock_process_uids({client_pid: 1000, client_sid: 1000}):
            self._platform_service.restore_control(client_pid)
        save_dir = os.path.join(self._platform_service._RUN_PATH,
                                self._platform_service._SAVE_DIR)
        mock_restore_control_dir.assert_called_once_with(save_dir)

    def test_write_control_session_leader_other_user(self):
        client_pid = 999
        client_sid = 333
        self.open_mock_session('', client_pid)
        with mock.patch('geopmdpy.pio.write_control') as mock_write_control, \
             mock.patch('geopmdpy.pio.save_control_dir') as mock_save_control_dir, \
             mock.patch('os.getsid', return_value=client_sid), \
             mock.patch('geopmdpy.service.PlatformService.open_session') as mock_open_session, \
             self._mock_process_uids({client_pid: 1000, client_sid: 0}):
            self._platform_service.write_control(client_pid, 'geopm', 0, 0, 1.0)
        mock_write_control.assert_called_once_with('geopm', 0, 0, 1.0)
        mock_save_control_dir.assert_called_once()
        mock_open_session.assert_not_called()
        self.assertEqual(client_pid, self._get_write_lock())
        self.assertEqual(client_pid, self._platform_service._write_pid)

    def test_write_control_session_leader_exited(self):
        client_pid = 999
        client_sid = 333
        self.open_mock_session('', client_pid)
        def mock_process(pid):
            if pid == client_sid:
                raise psutil.NoSuchProcess(pid)
            return mock.MagicMock()
        with mock.patch('geopmdpy.pio.write_control'), \
             mock.patch('geopmdpy.pio.save_control_dir'), \
             mock.patch('os.getsid', return_value=client_sid), \
             mock.patch('psutil.Process', side_effect=mock_process):
            self._platform_service.write_control(client_pid, 'geopm', 0, 0, 1.0)
        self.assertEqual(client_pid, self._get_write_lock())

    def _mock_process_uids(self, pid_uid):
        def mock_process(pid):
            result = mock.MagicMock()
            result.uids.return_value.effective = pid_uid[pid]
            return result
        return mock.patch('psutil.Process', side_effect=mock_process)

    def _get_profiler_lock(self):
        with WriteLock(self._RUN_PATH.name, 'PROFILER_LOCK') as lock:
            return lock.try_lock()

    def _mock_process_uid(self, uid):
        mock_process = mock.MagicMock()
        mock_process.uids.return_value.effective = uid
        return mock.patch('psutil.Process', return_value=mock_process)

    def test_get_profile_pids_user_scope(self):
        client_pid = 1234
        client_uid = 1000
        profile_name = 'profile_test'
        self._mock_active_sessions.get_profile_pids.return_value = {11, 12}
        with mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=False), \
             mock.patch('psutil.pid_exists', return_value=True), \
             self._mock_process_uid(client_uid):
            result = self._platform_service.get_profile_pids(client_pid, profile_name)
        self.assertEqual([11, 12], sorted(result))
        self._mock_active_sessions.get_profile_pids.assert_called_once_with(profile_name, client_uid)
        self.assertEqual(client_pid, self._get_profiler_lock())

        self._mock_active_sessions.pop_profile_region_names.return_value = {'b', 'a'}
        with mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=False), \
             self._mock_process_uid(client_uid):
            result = self._platform_service.pop_profile_region_names(client_pid, profile_name)
        self.assertEqual(['a', 'b'], result)
        self._mock_active_sessions.pop_profile_region_names.assert_called_once_with(profile_name, client_uid)
        self.assertIsNone(self._get_profiler_lock())

    def test_get_profile_pids_admin(self):
        client_pid = 1234
        profile_name = 'profile_test'
        self._mock_active_sessions.get_profile_pids.return_value = {11}
        self._mock_active_sessions.pop_profile_region_names.return_value = None
        with mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=True), \
             mock.patch('psutil.pid_exists', return_value=True):
            self.assertEqual([11], self._platform_service.get_profile_pids(client_pid, profile_name))
            self.assertEqual([], self._platform_service.pop_profile_region_names(client_pid, profile_name))
        self._mock_active_sessions.get_profile_pids.assert_called_once_with(profile_name, None)
        self._mock_active_sessions.pop_profile_region_names.assert_called_once_with(profile_name, None)

    def test_profiler_lock_held(self):
        client_pid = 1234
        holder_pid = 4321
        with WriteLock(self._RUN_PATH.name, 'PROFILER_LOCK') as lock:
            lock.try_lock(holder_pid)
        err_msg = f'already has an application profile controlling client with PID {holder_pid}'
        with mock.patch('psutil.pid_exists', return_value=True), \
             self.assertRaisesRegex(RuntimeError, err_msg):
            self._platform_service.get_profile_pids(client_pid, 'profile_test')
        self.assertEqual(holder_pid, self._get_profiler_lock())

    def test_profiler_lock_stale(self):
        client_pid = 1234
        holder_pid = 4321
        with WriteLock(self._RUN_PATH.name, 'PROFILER_LOCK') as lock:
            lock.try_lock(holder_pid)
        self._mock_active_sessions.get_profile_pids.return_value = None
        with mock.patch('psutil.pid_exists', side_effect=lambda pid: pid != holder_pid), \
             mock.patch('geopmdpy.system_files.has_cap_sys_admin', return_value=True), \
             mock.patch('sys.stderr.write') as mock_stderr:
            self.assertEqual([], self._platform_service.get_profile_pids(client_pid, 'profile_test'))
        mock_stderr.assert_called_once_with(f'Warning: <geopm-service>: Releasing application profile lock held by PID {holder_pid}, which is no longer running\n')
        self.assertEqual(client_pid, self._get_profiler_lock())

    def test_check_client(self):
        client_pid = 1234
        with mock.patch('geopmdpy.service.PlatformService._close_session_completely') as mock_close_sess, \
             mock.patch('psutil.pid_exists', return_value=True):
            self._mock_active_sessions.get_clients.return_value = []
            self.assertFalse(self._platform_service.check_client(client_pid))
            self._mock_active_sessions.get_clients.return_value = [client_pid]
            self.assertTrue(self._platform_service.check_client(client_pid))
            mock_close_sess.assert_not_called()
        with mock.patch('geopmdpy.service.PlatformService._close_session_completely') as mock_close_sess, \
             mock.patch('psutil.pid_exists', return_value=False):
            self.assertFalse(self._platform_service.check_client(client_pid))
            mock_close_sess.assert_called_once_with(client_pid)

    def test_get_cache(self):
        topo = mock.MagicMock()
        topo_service = TopoService(topo=topo)

        mock_open = mock.mock_open(read_data='data')
        cache_file = '/run/geopm/geopm-topo-cache'
        with mock.patch('builtins.open', mock_open):
            cache_data = topo_service.get_cache()
            self.assertEqual('data', cache_data)
            topo.assert_has_calls([mock.call.create_cache()])
            calls = [mock.call(cache_file),
                     mock.call().__enter__(),
                     mock.call().read(),
                     mock.call().__exit__(None, None, None)]
            mock_open.assert_has_calls(calls)

    def test_close_all_sessions_terminates_write_session_first(self):
        # Test that close_all_sessions closes the write session first and logs info.
        session_data1 = self.open_mock_session('user1', client_pid=1001)
        session_data2 = self.open_mock_session('user2', client_pid=1002)
        # Simulate write_pid is 1002
        self._platform_service._write_pid = 1002
        self._mock_active_sessions.get_clients = mock.MagicMock(return_value=[1001, 1002])
        # Track the order of closed sessions
        closed_sessions = []
        def close_session_admin_side_effect(client_pid, request_pid):
            closed_sessions.append(client_pid)
        self._platform_service.close_session_admin = mock.MagicMock(side_effect=close_session_admin_side_effect)
        with mock.patch('sys.stderr.write') as mock_stderr:
            self._platform_service.close_all_sessions()
            # Write session (1002) should be closed first
            self.assertEqual(closed_sessions[0], 1002)
            self.assertIn(1001, closed_sessions)
            self.assertIn(1002, closed_sessions)
            # Info log should mention all closed PIDs
            info_calls = [call for call in mock_stderr.call_args_list if 'Closed all sessions' in str(call)]
            self.assertTrue(info_calls)

    def test_close_all_sessions_handles_exceptions(self):
        # Test that exceptions in close_session_admin are logged and do not stop other closures
        session_data1 = self.open_mock_session('user1', client_pid=2001)
        session_data2 = self.open_mock_session('user2', client_pid=2002)
        self._platform_service._write_pid = 2001
        self._mock_active_sessions.get_clients = mock.MagicMock(return_value=[2001, 2002])
        def close_session_admin_side_effect(client_pid, request_pid):
            if client_pid == 2001:
                raise RuntimeError("Injected error for write_pid")
        self._platform_service.close_session_admin = mock.MagicMock(side_effect=close_session_admin_side_effect)
        with mock.patch('sys.stderr.write') as mock_stderr:
            self._platform_service.close_all_sessions()
            # Should log a warning for the exception
            warning_calls = [call for call in mock_stderr.call_args_list if 'Warning: <geopm-service>:' in str(call)]
            self.assertTrue(warning_calls)
            # Should still attempt to close the other session
            self.assertEqual(self._platform_service.close_session_admin.call_count, 2)

    def test_close_all_sessions_no_write_pid(self):
        # Test that close_all_sessions works if _write_pid is None
        session_data1 = self.open_mock_session('user1', client_pid=3001)
        session_data2 = self.open_mock_session('user2', client_pid=3002)
        self._platform_service._write_pid = None
        self._mock_active_sessions.get_clients = mock.MagicMock(return_value=[3001, 3002])
        closed_sessions = []
        self._platform_service.close_session_admin = mock.MagicMock(side_effect=lambda pid, req: closed_sessions.append(pid))
        with mock.patch('sys.stderr.write'):
            self._platform_service.close_all_sessions()
            self.assertCountEqual(closed_sessions, [3001, 3002])

    def test_close_all_sessions_empty(self):
        # Test that close_all_sessions does nothing if there are no clients
        self._platform_service._write_pid = None
        self._mock_active_sessions.get_clients = mock.MagicMock(return_value=[])
        self._platform_service.close_session_admin = mock.MagicMock()
        with mock.patch('sys.stderr.write') as mock_stderr:
            self._platform_service.close_all_sessions()
            self._platform_service.close_session_admin.assert_not_called()
            # Should not log info about closed sessions
            info_calls = [call for call in mock_stderr.call_args_list if 'Closed all sessions' in str(call)]
            self.assertFalse(info_calls)

    def test_close_inactive_clients_error(self):
        # A failure to close one session does not stop the others from closing
        client_pids = [1234, 5678]
        self._mock_active_sessions.get_clients.return_value = client_pids
        with mock.patch.object(self._platform_service, '_is_client_active',
                               side_effect=[RuntimeError('did not exit after SIGKILL'), False]) as mock_is_active, \
             mock.patch('sys.stderr.write') as mock_stderr:
            self._platform_service.close_inactive_clients()
        self.assertEqual([mock.call(pid) for pid in client_pids], mock_is_active.call_args_list)
        mock_stderr.assert_called_once_with('Warning: <geopm-service>: When closing session for client PID 1234: did not exit after SIGKILL\n')

if __name__ == '__main__':
    unittest.main()
